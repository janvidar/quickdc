/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * Tor mode: everything out goes through Tor's SOCKS port, and nothing goes
 * around it. A fake SOCKS5 server stands in for Tor; it writes down what it was
 * asked for and then plays the far end.
 */

#include "quickdc.h"
#include "api/core.h"
#include "api/dropverdict.h"
#include "api/hub.h"
#include "api/networkmode.h"
#include "api/server.h"
#include "config/preferences.h"
#include "config/settings.h"
#include "network/dropcheck.h"
#include "network/tor.h"
#include "network/onionservice.h"
#include "network/adc/adccommon.h"
#include "network/adc/cid.h"
#include "network/webproxy.h"
#include "network/adc/server/hub.h"
#include "network/adc/server/user.h"
#include "network/hubdirectory.h"
#include "update/updater.h"

#include "faketor.h"
#include "spareport.h"

#include <samurai/io/file.h>
#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/serversocket.h>
#include <samurai/io/net/socket.h>
#include <samurai/io/net/socketaddress.h>
#include <samurai/io/net/socketmonitor.h>
#include <samurai/io/net/url.h>
#include <samurai/timer.h>

#include <samurai/posix.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using Samurai::IO::Net::ProxySettings;

namespace {

std::string scratch(const char* leaf)
{
	static int counter = 0;
	return "/tmp/quickdc_tor_" + std::to_string((int) getpid())
		+ "_" + std::to_string(counter++) + "_" + leaf;
}

template<typename Fn>
bool pump(Samurai::EventLoop& loop, Fn done, int timeout_ms = 5000)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (!done())
	{
		if (std::chrono::steady_clock::now() > deadline) return done();
		loop.monitor().wait(10);
		loop.timers().process();
	}
	return true;
}

using FakeSocks = FakeTor::Socks;
using Direct = FakeTor::Counter;

/* What came through the tunnel of the latest connection, once it was up. */
std::string tunnelled(const FakeSocks& tor)
{
	return tor.streams.empty() ? std::string() : tor.streams.back()->tunnelled;
}

class Listener : public QuickDC::HubListener
{
	public:
		std::vector<std::string> errors;
		void EventNetStatus(enum StatusNetwork) override { }
		void EventHubStatus(enum StatusHub) override { }
		void EventSystemError(const char* msg) override { errors.push_back(msg ? msg : ""); }
		void EventChat(const QuickDC::User*, const char*, bool, bool, uint64_t) override { }
		void EventPrivateChat(const QuickDC::User*, const QuickDC::User*, const char*, const char*,
		                      bool, bool, uint64_t) override { }
		void EventHubMessage(const char*, const char*, bool, bool, uint64_t) override { }
		void EventUserJoin(const char*) override { }
		void EventUserLeave(const QuickDC::User*, const char*, bool) override { }
		void EventUsersCleanup() override { }
		void EventUserUpdate(const QuickDC::User*) override { }
		void EventSearchResult(void*) override { }
		void EventHubName(const char*) override { }
		void EventHubDescription(const char*) override { }
		void EventHubRedirect(const char*, uint16_t, const char*, QuickDC::RedirectRefusal) override { }
		void EventHubAutenticate() override { }
		bool EventClientConnect(const char*, uint16_t, const QuickDC::User*) override { return false; }
		bool EventClientConnect(const QuickDC::User*) override { return false; }
};

/* A core over scratch files, in Tor mode unless told otherwise, with Tor at 'tor'. */
struct Fixture {
	std::string cfg = scratch("config.conf");
	std::string ses = scratch("session.conf");
	std::unique_ptr<QuickDC::Core> core;

	explicit Fixture(const std::string& tor, QuickDC::NetworkMode mode = QuickDC::NetworkMode::Tor)
	{
		{
			QuickDC::Preferences written(cfg);
			QuickDC::setNetworkMode(written, mode);
			written.setString("Network", "Bind", "127.0.0.1");
			written.setString("Network", "Bind6", "");
			written.setString("Network", "Tor proxy", tor);
			written.setBool("Network", "Built-in Tor", false);
			written.setString("Network", "Reachability server", "drop.invalid");
			written.write();
		}
		core = std::make_unique<QuickDC::Core>(cfg, ses);
	}

	~Fixture()
	{
		delete core->server;
		core->server = nullptr;
		core.reset();
		Samurai::IO::File(cfg).remove();
		Samurai::IO::File(ses).remove();
	}

	Samurai::EventLoop& loop() { return core->loop(); }
};

}

EXO_TEST(tor_the_socks_port_is_read_with_or_without_a_scheme,
{
	for (const char* text : {"127.0.0.1:9050", " socks5://127.0.0.1:9050 ", "socks5h://127.0.0.1:9050"})
	{
		const auto proxy = QuickDC::parseTorProxy(text);
		EXO_ASSERT(proxy && proxy->getKind() == ProxySettings::Kind::Socks5);
		EXO_ASSERT(proxy->getHost() == "127.0.0.1" && proxy->getPort() == 9050);
	}
	return 1;
});

/* An HTTP proxy is not Tor, and nothing at all is not a way round it. */
EXO_TEST(tor_what_is_not_a_socks_port_is_refused,
{
	for (const char* text : {"", "  ", "http://127.0.0.1:8118", "https://127.0.0.1:9050", "ftp://x"})
		EXO_ASSERT(!QuickDC::parseTorProxy(text));
	return 1;
});

/* Distinct keys, so that Tor puts them on distinct circuits. */
EXO_TEST(tor_each_stream_is_kept_apart,
{
	QuickDC::Preferences config(scratch("route.conf"));
	config.setString("Network", "Tor proxy", "127.0.0.1:9050");
	config.setBool("Network", "Built-in Tor", false);

	const auto hub = QuickDC::torRoute(config, "hub adc://a:1");
	const auto other = QuickDC::torRoute(config, "hub adc://b:1");
	EXO_ASSERT(hub && other);
	EXO_ASSERT(hub->getUsername() == "hub adc://a:1");
	EXO_ASSERT(hub->getUsername() != other->getUsername());
	return 1;
});

/* Our own Tor is the only route while it is chosen: none before it is connected, and never the setting's. */
EXO_TEST(tor_the_built_in_tor_is_the_route_once_it_is_connected,
{
	QuickDC::Preferences config(scratch("builtin.conf"));
	QuickDC::Preferences other(scratch("other.conf"));
	config.setString("Network", "Tor proxy", "127.0.0.1:9050");
	config.setBool("Network", "Built-in Tor", true);
	other.setBool("Network", "Built-in Tor", true);

	EXO_ASSERT(!QuickDC::torRoute(config, "hub"));
	EXO_ASSERT(std::string(QuickDC::torUnusable(config)) == QUICKDC_TOR_NOT_READY);

	QuickDC::setBuiltInTorSocks(config, "127.0.0.1:44793");
	const auto route = QuickDC::torRoute(config, "hub");
	const bool apart = !QuickDC::torRoute(other, "hub");
	QuickDC::setBuiltInTorSocks(config, "");
	EXO_ASSERT(route && route->getPort() == 44793 && route->getUsername() == "hub");
	EXO_ASSERT(apart);
	EXO_ASSERT(!QuickDC::torRoute(config, "hub"));
	return 1;
});

/* Hub lists and updates go through Tor whatever the web proxy says, and not at all where Tor is unusable. */
EXO_TEST(tor_web_requests_go_through_tor,
{
	QuickDC::Preferences config(scratch("web.conf"));
	config.setString("Network", "Web proxy", "http://proxy.example:3128");
	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Tor);
	config.setString("Network", "Tor proxy", "127.0.0.1:9150");
	config.setBool("Network", "Built-in Tor", false);

	const auto proxy = QuickDC::webProxy(config);
	EXO_ASSERT(proxy && proxy->getKind() == ProxySettings::Kind::Socks5 && proxy->getPort() == 9150);

	config.setString("Network", "Tor proxy", "http://127.0.0.1:8118");
	EXO_ASSERT(!QuickDC::webProxy(config));

	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Passive);
	const auto web = QuickDC::webProxy(config);
	EXO_ASSERT(web && web->getKind() == ProxySettings::Kind::Http);
	return 1;
});

/* A hub list asked for before our own Tor has connected waits for it, rather than failing until the next retry. */
EXO_TEST(tor_a_hub_list_waits_for_our_own_tor,
{
	Samurai::EventLoop loop;
	FakeSocks tor(loop);
	if (!tor.listen()) EXO_SKIP("cannot listen");

	QuickDC::Preferences config(scratch("waits.conf"));
	config.setNumber("Hublists", "Total", 1);
	config.setString("Hublists", "List 0", "http://hublist.example.invalid/hubs.xml");
	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Tor);
	config.setBool("Network", "Built-in Tor", true);
	QuickDC::HubDirectory directory(loop, config, "", [] { }, [] { });

	directory.resume(1769000000);
	directory.refresh(true, 1769000000);
	const bool waited = !directory.sources()[0].fetching && directory.sources()[0].error.empty()
		&& directory.sources()[0].waiting == "Tor is not connected yet";

	QuickDC::setBuiltInTorSocks(config, tor.address());
	directory.resume(1769000000);
	const bool fetching = directory.sources()[0].fetching && directory.sources()[0].waiting.empty();
	const bool asked = pump(loop, [&] { return tor.to("hublist.example.invalid") != nullptr; });
	QuickDC::setBuiltInTorSocks(config, "");

	EXO_ASSERT(waited);
	EXO_ASSERT(fetching && asked);
	return 1;
});

/* So does the update check: a person asking is told why, and it is made once Tor has connected, not a day later. */
EXO_TEST(tor_an_update_check_waits_for_our_own_tor,
{
	Samurai::EventLoop loop;
	FakeSocks tor(loop);
	if (!tor.listen()) EXO_SKIP("cannot listen");

	const std::string home = scratch("updates");
	std::filesystem::create_directories(home);
	QuickDC::Preferences config(home + "/quickdc.conf");
	config.setString("Updates", "Channel", "test");
	config.setString("Updates", "Feed", "http://127.0.0.1:1");
	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Tor);
	config.setBool("Network", "Built-in Tor", true);

	std::vector<std::string> failures;
	QuickDC::Update::Updater updater(loop, config, home, "0.1.0", [&](const QuickDC::Api::Event& event) {
		if (const auto* failed = event.as<QuickDC::Api::Events::UpdateFailed>()) failures.push_back(failed->reason);
	});

	updater.check();
	const bool told = failures.size() == 1 && failures[0] == QUICKDC_TOR_NOT_READY;

	/* The test channel's feed is on the loopback, which no proxy is asked for: refused there, past the wait. */
	QuickDC::setBuiltInTorSocks(config, tor.address());
	updater.resume();
	const bool asked = pump(loop, [&] { return failures.size() == 2; }) && failures[1] != QUICKDC_TOR_NOT_READY;
	QuickDC::setBuiltInTorSocks(config, "");
	std::error_code ec;
	std::filesystem::remove_all(home, ec);

	EXO_ASSERT(told);
	EXO_ASSERT(asked);
	return 1;
});

/* A plain connection that says one line and keeps what it is told. */
struct Raw : Samurai::IO::Net::SocketEventHandler {
	std::shared_ptr<Samurai::IO::Net::Socket> socket;
	std::string heard;
	bool closed = false;

	Raw(Samurai::EventLoop& loop, uint16_t port, const std::string& line)
	{
		socket = Samurai::IO::Net::Socket::create(loop, this, std::string("127.0.0.1"), port);
		socket->connect();
		said = line + "\n";
	}
	~Raw() override { if (socket) socket->setEventHandler(nullptr); }

	void EventConnected(const Samurai::IO::Net::Socket*) override { socket->write(said.data(), said.size()); }
	void EventDisconnected(const Samurai::IO::Net::Socket*) override { closed = true; }
	void EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError, const char*) override { closed = true; }
	void EventDataAvailable(const Samurai::IO::Net::Socket*) override { heard += FakeTor::drain(*socket); }

	std::string said;
};

/* Each of Tor's doors takes the one protocol its onion is for, and the hub's says who came through it. */
EXO_TEST(tor_each_door_takes_its_own_protocol,
{
	Samurai::EventLoop scratchLoop;
	const uint16_t port = SparePort::paired(scratchLoop);
	if (!port) EXO_SKIP("no spare port");

	Fixture f("127.0.0.1:9050");
	QuickDC::DCServer::Endpoint at;
	at.port = port;
	at.bind = "127.0.0.1";
	at.bind6.clear();
	at.udp = false;
	at.doors = true;
	f.core->server = new QuickDC::DCServer(*f.core, at);
	EXO_ASSERT(f.core->server->peerDoor() && f.core->server->hubDoor());
	EXO_ASSERT(f.core->server->peerDoor() != f.core->server->hubDoor());
	const std::string hubDir = scratch("hub");
	std::filesystem::create_directories(hubDir);
	f.core->localHub = new ADC::LocalHub::Hub(f.loop(), *f.core->config, hubDir);
	f.core->localHub->enabled = true;
	struct Gone { std::string dir; ~Gone() { std::error_code ec; std::filesystem::remove_all(dir, ec); } } gone{hubDir};

	const auto turn = [&] { f.core->run(); };
	Raw hub(f.loop(), f.core->server->hubDoor(), "HSUP ADBASE ADTIGR");
	Raw hubAtPeerDoor(f.loop(), f.core->server->peerDoor(), "HSUP ADBASE ADTIGR");
	Raw peerAtHubDoor(f.loop(), f.core->server->hubDoor(), "CSUP ADBASE ADTIGR");
	EXO_ASSERT(FakeTor::pump(turn, [&] { return hub.heard.find("ISID") != std::string::npos; }));
	EXO_ASSERT(FakeTor::pump(turn, [&] { return hubAtPeerDoor.closed && peerAtHubDoor.closed; }));
	EXO_ASSERT(hubAtPeerDoor.heard.empty() && peerAtHubDoor.heard.empty());

	bool viaTor = false;
	for (ADC::LocalHub::User* user : f.core->localHub->users) viaTor = viaTor || user->viaTor;
	EXO_ASSERT(viaTor);

	/* The peer port itself is the hub's as ever, for this machine. */
	Raw local(f.loop(), port, "HSUP ADBASE ADTIGR");
	EXO_ASSERT(FakeTor::pump(turn, [&] { return local.heard.find("ISID") != std::string::npos; }));
	return 1;
});

namespace {

/* Takes any certificate, and says whose it was. */
struct Caller : Samurai::IO::Net::SocketEventHandler {
	std::shared_ptr<Samurai::IO::Net::Socket> socket;
	std::string fingerprint;
	bool closed = false;

	Caller(Samurai::EventLoop& loop, uint16_t port)
	{
		socket = Samurai::IO::Net::Socket::create(loop, this, std::string("127.0.0.1"), port);
		socket->TLSsetAllowUntrusted(true);
		socket->connect();
	}
	~Caller() override { if (socket) socket->setEventHandler(nullptr); }

	void EventConnected(const Samurai::IO::Net::Socket*) override
	{
		if (socket->TLSInitialize(false)) socket->TLSsendHandshake();
	}
	void EventTLSConnected(const Samurai::IO::Net::Socket*) override
	{
		if (const auto digest = socket->TLSgetPeerCertificateSHA256()) fingerprint.assign(digest->begin(), digest->end());
	}
	void EventDisconnected(const Samurai::IO::Net::Socket*) override { closed = true; }
	void EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError, const char*) override { closed = true; }
};

}

/*
 * One certificate in two places says they are the same person's: the peer port and
 * its onion, or the onion of the hub and that of who keeps it.
 */
EXO_TEST(tor_each_address_has_a_certificate_of_its_own,
{
	Samurai::EventLoop scratchLoop;
	const uint16_t port = SparePort::paired(scratchLoop);
	if (!port) EXO_SKIP("no spare port");

	const std::string home = scratch("certificates");
	struct Gone { std::string dir; ~Gone() { std::error_code ec; std::filesystem::remove_all(dir, ec); } } gone{home};
	{
		std::filesystem::create_directories(home);
		QuickDC::Preferences written(home + "/quickdc.conf");
		QuickDC::setNetworkMode(written, QuickDC::NetworkMode::Passive);
		written.setString("Network", "Bind", "127.0.0.1");
		written.setString("Network", "Bind6", "");
		written.setString("Network", "Port", std::to_string(port));
		written.setString("Network", "Tor proxy", "127.0.0.1:9");
		written.setString("Network", "Tor control", "127.0.0.1:9");
		written.setBool("Network", "Built-in Tor", false);
		written.setString("Network", "Reachability server", "");
		written.write();
	}

	QuickDC::Core own(QuickDC::Core::Home{home, {}, {}});
	const auto turn = [&] { own.run(); };
	const auto at = [&](uint16_t where) {
		Caller caller(own.loop(), where);
		FakeTor::pump(turn, [&] { return !caller.fingerprint.empty() || caller.closed; });
		return caller.fingerprint;
	};
	const auto announced = [&] {
		const auto digest = own.loop().tls().getOwnCertificateSHA256();
		return digest ? std::string(digest->begin(), digest->end()) : std::string();
	};

	const std::string clear = at(port);
	EXO_ASSERT(!clear.empty());
	EXO_ASSERT(announced() == clear);
	EXO_ASSERT(!std::filesystem::exists(home + "/ssl/tor-peer.key"));

	QuickDC::setNetworkMode(*own.config, QuickDC::NetworkMode::Tor);
	EXO_ASSERT(FakeTor::pump(turn, [&] { return own.server->peerDoor() && own.server->hubDoor(); }));
	const std::string peer = at(own.server->peerDoor());
	const std::string hub = at(own.server->hubDoor());
	EXO_ASSERT(!peer.empty() && !hub.empty());
	EXO_ASSERT(peer != clear && hub != clear && peer != hub);
	EXO_ASSERT(announced() == peer);
	EXO_ASSERT(at(port) == clear);

	QuickDC::setNetworkMode(*own.config, QuickDC::NetworkMode::Passive);
	EXO_ASSERT(FakeTor::pump(turn, [&] { return !own.server->peerDoor(); }));
	EXO_ASSERT(announced() == clear);
	return 1;
});

/* No reachability check: it would measure this host, and tell the server where it is. */
EXO_TEST(tor_nothing_is_measured,
{
	Fixture f("127.0.0.1:9050");
	EXO_ASSERT(!QuickDC::startDropCheck(*f.core, false));
	EXO_ASSERT(!QuickDC::startAddressLookup(*f.core, false));
	return 1;
});

/* The peer port is for the onion service to come: the loopback alone, and no UDP. */
EXO_TEST(tor_the_peer_port_is_on_the_loopback_without_udp,
{
	Samurai::EventLoop scratchLoop;
	const uint16_t port = SparePort::paired(scratchLoop);
	if (!port) EXO_SKIP("no spare port");

	Fixture f("127.0.0.1:9050", QuickDC::NetworkMode::Passive);
	f.core->config->setString("Network", "Bind", "0.0.0.0");
	f.core->config->setString("Network", "Bind6", "::");
	f.core->config->setNumber("Network", "Port", port);
	QuickDC::DCServer::Endpoint at;
	at.port = port;
	at.bind = "0.0.0.0";
	f.core->server = new QuickDC::DCServer(*f.core, at);
	EXO_ASSERT(f.core->server->listeningUdp(false));

	QuickDC::setNetworkMode(*f.core->config, QuickDC::NetworkMode::Tor);
	f.core->run();

	const QuickDC::DCServer::Endpoint& now = f.core->server->endpoint();
	EXO_ASSERT(now.bind == "127.0.0.1" && now.bind6.empty() && !now.udp);
	EXO_ASSERT(f.core->server->listening(false));
	EXO_ASSERT(!f.core->server->listeningUdp(false) && !f.core->server->listeningUdp(true));
	EXO_ASSERT(!f.core->server->listening(true));
	return 1;
});

/* The hub is asked for by name, from Tor, on a circuit of its own; the name never reaches a resolver here. */
EXO_TEST(tor_a_hub_is_reached_through_tor,
{
	Fixture f("");
	FakeSocks tor(f.loop());
	if (!tor.listen()) EXO_SKIP("cannot listen");
	f.core->config->setString("Network", "Tor proxy", tor.address());

	Listener listener;
	Samurai::IO::Net::URL url("adc://hub.example.invalid:4111");
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();

	EXO_ASSERT(pump(f.loop(), [&] { return tunnelled(tor).find("HSUP") != std::string::npos; }));
	EXO_ASSERT(tor.accepted() == 1);
	EXO_ASSERT(tor.streams[0]->host == "hub.example.invalid");
	EXO_ASSERT(tor.streams[0]->port == 4111);
	EXO_ASSERT(tor.streams[0]->user.find("hub adc://hub.example.invalid:4111") == 0);
	return 1;
});

/* Where Tor cannot be used, nothing connects: no going around it. */
EXO_TEST(tor_an_unusable_tor_address_connects_nothing,
{
	Fixture f("http://127.0.0.1:8118");

	Direct direct(f.loop());
	if (!direct.listen()) EXO_SKIP("cannot listen");

	Listener listener;
	Samurai::IO::Net::URL url("adc://localhost:" + std::to_string(direct.port()));
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();

	pump(f.loop(), [&] { return direct.accepted > 0; }, 500);
	EXO_ASSERT(direct.accepted == 0);
	EXO_ASSERT(!listener.errors.empty());
	EXO_ASSERT(listener.errors.back().find("Tor") != std::string::npos);
	return 1;
});

/* A hub at a loopback address is on this machine - its own hub, joined - and is reached directly. */
EXO_TEST(tor_a_hub_on_this_machine_is_reached_directly,
{
	Fixture f("http://127.0.0.1:8118");

	Direct direct(f.loop());
	if (!direct.listen()) EXO_SKIP("cannot listen");

	Listener listener;
	Samurai::IO::Net::URL url("adc://127.0.0.1:" + std::to_string(direct.port()));
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();

	EXO_ASSERT(pump(f.loop(), [&] { return direct.accepted == 1; }));
	return 1;
});

/* Written out, and nothing that would be looked up or could be read another way. */
EXO_TEST(tor_a_loopback_literal_is_only_that,
{
	for (const char* here : {"127.0.0.1", "127.1.2.3", "::1", "[::1]"})
		EXO_ASSERT(QuickDC::loopbackLiteral(here));
	for (const char* not_here : {"localhost", "127.0.0.1.example.org", "127.1", "127.0.0.1234", "127..0.1",
	                             "127.0.0.", "128.0.0.1", "", "::2", "hub.example.org"})
		EXO_ASSERT(!QuickDC::loopbackLiteral(not_here));
	return 1;
});

/* Into Tor mode, a hub already connected lets go of its direct connection and does not make another. */
EXO_TEST(tor_a_direct_hub_connection_is_let_go_when_the_mode_changes,
{
	Fixture f("", QuickDC::NetworkMode::Passive);
	FakeSocks tor(f.loop());
	Direct hubEnd(f.loop());
	if (!tor.listen() || !hubEnd.listen()) EXO_SKIP("cannot listen");
	f.core->config->setString("Network", "Tor proxy", tor.address());

	/*
	 * Directly to begin with. A hub on this machine is not one Tor can reach - no
	 * exit routes to the loopback - so after the change the connection goes, and
	 * the one in its place is refused before it is asked for: never direct again.
	 */
	Listener listener;
	Samurai::IO::Net::URL url("adc://localhost:" + std::to_string(hubEnd.port()));
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();
	EXO_ASSERT(pump(f.loop(), [&] { return hubEnd.accepted == 1; }));

	QuickDC::setNetworkMode(*f.core->config, QuickDC::NetworkMode::Tor);
	f.core->run();

	EXO_ASSERT(pump(f.loop(), [&] { return hubEnd.closed == 1; }));
	pump(f.loop(), [&] { return hubEnd.accepted > 1; }, 500);
	EXO_ASSERT(hubEnd.accepted == 1);
	EXO_ASSERT(tor.accepted() == 0);
	return 1;
});

/* And a hub it can reach is asked for again, by name, through Tor. */
EXO_TEST(tor_an_open_hub_is_asked_for_through_tor_when_the_mode_changes,
{
	Fixture f("", QuickDC::NetworkMode::Passive);
	FakeSocks tor(f.loop());
	if (!tor.listen()) EXO_SKIP("cannot listen");
	f.core->config->setString("Network", "Tor proxy", tor.address());

	Listener listener;
	Samurai::IO::Net::URL url("adc://hub.example.invalid:4111");
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();
	pump(f.loop(), [] { return false; }, 200);
	EXO_ASSERT(tor.accepted() == 0);

	QuickDC::setNetworkMode(*f.core->config, QuickDC::NetworkMode::Tor);
	f.core->run();

	EXO_ASSERT(pump(f.loop(), [&] { return tunnelled(tor).find("HSUP") != std::string::npos; }));
	EXO_ASSERT(tor.streams.back()->host == "hub.example.invalid");
	return 1;
});

/* NMDC is not spoken over Tor: neither through it nor around it. */
EXO_TEST(tor_an_nmdc_hub_is_not_connected_to,
{
	Fixture f("");
	FakeSocks tor(f.loop());
	Direct direct(f.loop());
	if (!tor.listen() || !direct.listen()) EXO_SKIP("cannot listen");
	f.core->config->setString("Network", "Tor proxy", tor.address());

	Listener listener;
	Samurai::IO::Net::URL url("dchub://127.0.0.1:" + std::to_string(direct.port()));
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();

	pump(f.loop(), [&] { return tor.accepted() + direct.accepted > 0; }, 500);
	EXO_ASSERT(tor.accepted() == 0 && direct.accepted == 0);
	EXO_ASSERT(!listener.errors.empty());
	EXO_ASSERT(listener.errors.back().find("NMDC") != std::string::npos);
	return 1;
});

/* Tor mode is somebody else: an identity of its own, kept, and never the other one. */
EXO_TEST(tor_has_an_identity_of_its_own,
{
	Fixture f("127.0.0.1:9050", QuickDC::NetworkMode::Passive);
	QuickDC::Preferences& config = *f.core->config;
	const std::string clear = f.core->identity->getCID();
	EXO_ASSERT(QuickDC::Settings::read(config, QuickDC::Settings::ClientId) == clear);

	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Tor);
	f.core->run();
	const std::string onion = f.core->identity->getCID();
	EXO_ASSERT(f.core->identity->usingTor());
	EXO_ASSERT(onion != clear);
	EXO_ASSERT(ADC::CID::verifyCIDandPID(onion.c_str(), f.core->identity->getPID()));
	EXO_ASSERT(QuickDC::Settings::read(config, QuickDC::Settings::ClientId) == onion);
	EXO_ASSERT(QuickDC::Settings::read(config, QuickDC::Settings::TorPrivateId)
		!= QuickDC::Settings::read(config, QuickDC::Settings::PrivateId));

	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Passive);
	f.core->run();
	EXO_ASSERT(f.core->identity->getCID() == clear);
	EXO_ASSERT(QuickDC::Settings::read(config, QuickDC::Settings::ClientId) == clear);

	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Tor);
	f.core->run();
	EXO_ASSERT(f.core->identity->getCID() == onion);
	return 1;
});

/* A core that starts in Tor mode starts as Tor's identity, and the next start is the same one. */
EXO_TEST(tor_a_start_in_tor_mode_takes_the_tor_identity,
{
	std::string onion;
	std::string cfg;
	{
		Fixture f("127.0.0.1:9050");
		EXO_ASSERT(f.core->identity->usingTor());
		onion = f.core->identity->getCID();
		cfg = f.cfg;
		f.cfg = scratch("unused.conf");
	}

	QuickDC::Preferences config(cfg);
	ADC::CID again(config);
	const bool same = again.usingTor() && onion == again.getCID();
	Samurai::IO::File(cfg).remove();
	EXO_ASSERT(same);
	return 1;
});

namespace {

/*
 * A Tor-mode core whose onion service is up at FakeTor::service(), logged in to a
 * hub played through the fake SOCKS port. 'peer' is a second user on that hub, with
 * the fields of its INF given.
 */
struct OnionHub {
	Fixture f{""};
	FakeSocks tor{f.loop()};
	FakeTor::Control control{f.loop()};
	Listener listener;
	std::unique_ptr<QuickDC::Hub> hub;
	FakeSocks::Stream* end = nullptr;
	std::string binf;

	bool ready()
	{
		if (!tor.listen() || !control.listen()) return false;
		f.core->config->setString("Network", "Tor proxy", tor.address());

		f.core->onion = new QuickDC::OnionService(f.loop(), [] { });
		QuickDC::OnionService::Wanted wanted;
		wanted.control = control.address();
		wanted.port = 1411;
		wanted.target = 41411;
		f.core->onion->start(wanted);
		if (!pump(f.loop(), [&] { return !f.core->onion->address().empty(); })) return false;

		Samurai::IO::Net::URL url("adc://hub.example.invalid:4111");
		hub = std::make_unique<QuickDC::Hub>(*f.core, &listener, &url);
		hub->connect();
		if (!pump(f.loop(), [&] { return (end = tor.to("hub.example.invalid")) != nullptr; })) return false;

		std::string line;
		if (!pump(f.loop(), [&] { return end->nextLine(line); }) || line.compare(0, 4, "HSUP") != 0) return false;
		say("ISUP ADBASE ADTIGR");
		say("ISID AAAA");
		say("IINF NITestHub");
		if (!pump(f.loop(), [&] { return end->nextLine(line); }) || line.compare(0, 4, "BINF") != 0) return false;
		binf = line;
		say(line);
		return true;
	}

	void say(const std::string& line) { end->send(line + "\n"); pump(f.loop(), [] { return false; }, 60); }

	/* The next line the client sends the hub that starts with 'prefix'. */
	bool sent(const std::string& prefix, std::string& line)
	{
		return pump(f.loop(), [&] {
			std::string next;
			while (end->nextLine(next)) if (next.compare(0, prefix.size(), prefix) == 0) { line = next; return true; }
			return false;
		});
	}
};

const std::string PEER_ONION = "zyxwvutsrqponmlkjihgfedcbazyxwvutsrqponmlkjihgfedcba7654.onion";

}

/* Our onion address, and that we dial them, is what the INF says. */
EXO_TEST(tor_the_inf_names_our_onion,
{
	OnionHub h;
	if (!h.ready()) EXO_SKIP("cannot listen");
	EXO_ASSERT(h.binf.find(" OA" + std::string(FakeTor::service()) + ".onion") != std::string::npos);
	EXO_ASSERT(h.binf.find(ADC_EXT_ONIO) != std::string::npos);
	EXO_ASSERT(h.binf.find(" I40.0.0.0") != std::string::npos);
	return 1;
});

/* An IPv6 address found before Tor mode came on says where this computer is just as an IPv4 one does. */
EXO_TEST(tor_an_ipv6_address_found_earlier_is_not_told,
{
	OnionHub h;
	h.f.core->dropcheck = new QuickDC::DropCheck(h.f.loop(), nullptr);
	QuickDC::DropVerdict found;
	found.ran = found.ipv6 = true;
	found.publicAddress = "2001:db8::17";
	h.f.core->dropcheck->hold(found);
	if (!h.ready()) EXO_SKIP("cannot listen");
	EXO_ASSERT(h.binf.find("2001:db8::17") == std::string::npos);
	return 1;
});

/* What was measured on one route is not known on the other. */
EXO_TEST(tor_what_was_measured_is_forgotten_when_the_mode_changes,
{
	for (const bool into : { true, false })
	{
		using QuickDC::NetworkMode;
		Fixture f("127.0.0.1:9050", into ? NetworkMode::Passive : NetworkMode::Tor);
		f.core->dropcheck = new QuickDC::DropCheck(f.loop(), nullptr);
		for (const bool ipv6 : { false, true })
		{
			QuickDC::DropVerdict found;
			found.ran = true;
			found.ipv6 = ipv6;
			found.publicAddress = ipv6 ? "2001:db8::17" : "198.51.100.17";
			f.core->dropcheck->hold(found);
		}

		f.core->config->setString("Network", "Reachability server", "");
		QuickDC::setNetworkMode(*f.core->config, into ? NetworkMode::Tor : NetworkMode::Passive);
		f.core->config->setString("Network", "Reachability server", "");
		f.core->run();
		EXO_ASSERT(!QuickDC::lastDropVerdict(*f.core, false).ran);
		EXO_ASSERT(!QuickDC::lastDropVerdict(*f.core, true).ran);
	}
	return 1;
});

/* Asked to connect by a peer with an onion, the onion is dialled through Tor, never the address the hub saw. */
EXO_TEST(tor_a_peer_with_an_onion_is_dialled_there,
{
	OnionHub h;
	if (!h.ready()) EXO_SKIP("cannot listen");

	h.say("BINF BBBB IDTODAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA NIpeer I4203.0.113.7 SUTCP4,ADC0," ADC_EXT_ONIO " OA" + PEER_ONION);
	h.say("DCTM BBBB AAAA ADC/1.0 1411 tok1");

	FakeSocks::Stream* dialled = nullptr;
	EXO_ASSERT(pump(h.f.loop(), [&] { return (dialled = h.tor.to(PEER_ONION)) != nullptr; }));
	EXO_ASSERT(dialled->port == 1411);
	EXO_ASSERT(dialled->user.find("peer ") == 0);
	EXO_ASSERT(!h.tor.to("203.0.113.7"));
	return 1;
});

/* An OA that is not a v3 onion is no address at all: the exit route is taken, not a host the peer chose. */
EXO_TEST(tor_an_oa_that_is_not_an_onion_is_ignored,
{
	OnionHub h;
	if (!h.ready()) EXO_SKIP("cannot listen");

	h.say("BINF BBBB IDTODAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA NIpeer I4203.0.113.7 SUTCP4,ADC0," ADC_EXT_ONIO " OAevil.example.com");
	h.say("DCTM BBBB AAAA ADC/1.0 1411 tok1");

	EXO_ASSERT(pump(h.f.loop(), [&] { return h.tor.to("203.0.113.7") != nullptr; }));
	EXO_ASSERT(!h.tor.to("evil.example.com"));
	return 1;
});

/* A peer that dials onions is told to come to ours, on the onion's port; one that does not is answered as a passive user would be. */
EXO_TEST(tor_a_peer_that_dials_onions_is_sent_to_ours,
{
	OnionHub h;
	if (!h.ready()) EXO_SKIP("cannot listen");

	h.say("BINF BBBB IDTODAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA NIpeer I4203.0.113.7 SUTCP4,ADC0," ADC_EXT_ONIO " OA" + PEER_ONION);
	h.say("DRCM BBBB AAAA ADC/1.0 tok2");
	std::string line;
	EXO_ASSERT(h.sent("DCTM", line));
	EXO_ASSERT(line == "DCTM AAAA BBBB ADC/1.0 1411 tok2");

	h.say("BINF CCCC IDTODBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB NIplain I4203.0.113.8 SUTCP4,ADC0");
	h.say("DRCM CCCC AAAA ADC/1.0 tok3");
	EXO_ASSERT(!h.sent("DCTM AAAA CCCC", line) || line.empty());
	return 1;
});
