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
#include "network/tor.h"
#include "network/adc/cid.h"
#include "network/webproxy.h"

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

/* SOCKS5 with username and password (RFC 1928, 1929), CONNECT only, as Tor speaks it. */
class FakeSocks :
	public Samurai::IO::Net::ServerSocketEventHandler,
	public Samurai::IO::Net::SocketEventHandler
{
	public:
		struct Request {
			std::string host;
			uint16_t port = 0;
			std::string user;
		};

		explicit FakeSocks(Samurai::EventLoop& loop) : loop(loop) { }

		bool listen()
		{
			Samurai::IO::Net::InetSocketAddress at(Samurai::IO::Net::InetAddress("127.0.0.1"), 0);
			server = Samurai::IO::Net::ServerSocket::create(loop, this, at);
			return server && server->listen();
		}

		uint16_t port() const { return server ? server->getLocalPort() : 0; }
		std::string address() const { return "127.0.0.1:" + std::to_string(port()); }

		std::vector<Request> requests;
		/* What came through the tunnel of the latest connection, once it was up. */
		std::string tunnelled;
		size_t accepted = 0;
		size_t closed = 0;

		void send(const std::string& bytes)
		{
			if (peer) peer->write(bytes.data(), bytes.size());
		}

		void EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char*) override { }
		void EventAcceptSocket(const Samurai::IO::Net::ServerSocket*,
			std::shared_ptr<Samurai::IO::Net::Socket> socket) override
		{
			peer = socket;
			peer->setEventHandler(this);
			state = State::Greeting;
			buffer.clear();
			tunnelled.clear();
			accepted++;
		}

		void EventHostLookup(const Samurai::IO::Net::Socket*) override { }
		void EventHostFound(const Samurai::IO::Net::Socket*) override { }
		void EventConnecting(const Samurai::IO::Net::Socket*) override { }
		void EventConnected(const Samurai::IO::Net::Socket*) override { }
		void EventTimeout(const Samurai::IO::Net::Socket*) override { }
		void EventDisconnected(const Samurai::IO::Net::Socket*) override { closed++; }
		void EventCanWrite(const Samurai::IO::Net::Socket*) override { }
		void EventTLSConnected(const Samurai::IO::Net::Socket*) override { }
		void EventTLSDisconnected(const Samurai::IO::Net::Socket*) override { }
		void EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError, const char*) override { }

		void EventDataAvailable(const Samurai::IO::Net::Socket* from) override
		{
			if (from != peer.get()) return;
			for (;;)
			{
				char buf[4096];
				size_t got = 0;
				std::error_code ec;
				if (peer->read(buf, sizeof(buf), got, ec) != Samurai::IO::ReadResult::Ok || !got) break;
				buffer.append(buf, got);
			}
			while (step()) { }
		}

	private:
		enum class State { Greeting, Login, Request, Tunnel };

		bool step()
		{
			const auto byte = [this](size_t at) { return static_cast<uint8_t>(buffer[at]); };
			switch (state)
			{
				case State::Greeting:
				{
					if (buffer.size() < 2 || buffer.size() < 2u + byte(1)) return false;
					bool login = false;
					for (size_t n = 0; n < byte(1); n++) login = login || byte(2 + n) == 0x02;
					buffer.erase(0, 2 + byte(1));
					send(std::string("\x05", 1) + std::string(1, login ? '\x02' : '\x00'));
					state = login ? State::Login : State::Request;
					if (!login) requests.emplace_back();
					return true;
				}
				case State::Login:
				{
					if (buffer.size() < 2 || buffer.size() < 3u + byte(1)) return false;
					const size_t ulen = byte(1);
					const size_t plen = byte(2 + ulen);
					if (buffer.size() < 3 + ulen + plen) return false;
					Request request;
					request.user = buffer.substr(2, ulen);
					requests.push_back(request);
					buffer.erase(0, 3 + ulen + plen);
					send(std::string("\x01\x00", 2));
					state = State::Request;
					return true;
				}
				case State::Request:
				{
					if (buffer.size() < 5) return false;
					size_t length = 0;
					std::string host;
					if (byte(3) == 0x03)
					{
						length = 4 + 1 + byte(4) + 2;
						if (buffer.size() < length) return false;
						host = buffer.substr(5, byte(4));
					}
					else if (byte(3) == 0x01)
					{
						length = 4 + 4 + 2;
						if (buffer.size() < length) return false;
						host = std::to_string(byte(4)) + "." + std::to_string(byte(5)) + "."
							+ std::to_string(byte(6)) + "." + std::to_string(byte(7));
					}
					else return false;
					requests.back().host = host;
					requests.back().port = static_cast<uint16_t>(byte(length - 2) << 8 | byte(length - 1));
					buffer.erase(0, length);
					send(std::string("\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10));
					state = State::Tunnel;
					return true;
				}
				case State::Tunnel:
					tunnelled += buffer;
					buffer.clear();
					return false;
			}
			return false;
		}

		Samurai::EventLoop& loop;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> server;
		std::shared_ptr<Samurai::IO::Net::Socket> peer;
		State state = State::Greeting;
		std::string buffer;
};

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

	const auto hub = QuickDC::torRoute(config, "hub adc://a:1");
	const auto other = QuickDC::torRoute(config, "hub adc://b:1");
	EXO_ASSERT(hub && other);
	EXO_ASSERT(hub->getUsername() == "hub adc://a:1");
	EXO_ASSERT(hub->getUsername() != other->getUsername());
	return 1;
});

/* Hub lists and updates go through Tor whatever the web proxy says, and not at all where Tor is unusable. */
EXO_TEST(tor_web_requests_go_through_tor,
{
	QuickDC::Preferences config(scratch("web.conf"));
	config.setString("Network", "Web proxy", "http://proxy.example:3128");
	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Tor);
	config.setString("Network", "Tor proxy", "127.0.0.1:9150");

	const auto proxy = QuickDC::webProxy(config);
	EXO_ASSERT(proxy && proxy->getKind() == ProxySettings::Kind::Socks5 && proxy->getPort() == 9150);

	config.setString("Network", "Tor proxy", "http://127.0.0.1:8118");
	EXO_ASSERT(!QuickDC::webProxy(config));

	QuickDC::setNetworkMode(config, QuickDC::NetworkMode::Passive);
	const auto web = QuickDC::webProxy(config);
	EXO_ASSERT(web && web->getKind() == ProxySettings::Kind::Http);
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

	EXO_ASSERT(pump(f.loop(), [&] { return tor.tunnelled.find("HSUP") != std::string::npos; }));
	EXO_ASSERT(tor.requests.size() == 1);
	EXO_ASSERT(tor.requests[0].host == "hub.example.invalid");
	EXO_ASSERT(tor.requests[0].port == 4111);
	EXO_ASSERT(tor.requests[0].user.find("hub adc://hub.example.invalid:4111") == 0);
	return 1;
});

/* Where Tor cannot be used, nothing connects: no going around it. */
EXO_TEST(tor_an_unusable_tor_address_connects_nothing,
{
	Fixture f("http://127.0.0.1:8118");

	FakeSocks direct(f.loop());
	if (!direct.listen()) EXO_SKIP("cannot listen");

	Listener listener;
	Samurai::IO::Net::URL url("adc://127.0.0.1:" + std::to_string(direct.port()));
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();

	pump(f.loop(), [&] { return direct.accepted > 0; }, 500);
	EXO_ASSERT(direct.accepted == 0);
	EXO_ASSERT(!listener.errors.empty());
	EXO_ASSERT(listener.errors.back().find("Tor") != std::string::npos);
	return 1;
});

/* Into Tor mode, a hub already connected lets go of its direct connection and does not make another. */
EXO_TEST(tor_a_direct_hub_connection_is_let_go_when_the_mode_changes,
{
	Fixture f("", QuickDC::NetworkMode::Passive);
	FakeSocks tor(f.loop());
	FakeSocks hubEnd(f.loop());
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
	EXO_ASSERT(tor.requests.empty());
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
	EXO_ASSERT(tor.accepted == 0);

	QuickDC::setNetworkMode(*f.core->config, QuickDC::NetworkMode::Tor);
	f.core->run();

	EXO_ASSERT(pump(f.loop(), [&] { return tor.tunnelled.find("HSUP") != std::string::npos; }));
	EXO_ASSERT(tor.requests.back().host == "hub.example.invalid");
	return 1;
});

/* NMDC is not spoken over Tor: neither through it nor around it. */
EXO_TEST(tor_an_nmdc_hub_is_not_connected_to,
{
	Fixture f("");
	FakeSocks tor(f.loop());
	FakeSocks direct(f.loop());
	if (!tor.listen() || !direct.listen()) EXO_SKIP("cannot listen");
	f.core->config->setString("Network", "Tor proxy", tor.address());

	Listener listener;
	Samurai::IO::Net::URL url("dchub://127.0.0.1:" + std::to_string(direct.port()));
	QuickDC::Hub hub(*f.core, &listener, &url);
	hub.connect();

	pump(f.loop(), [&] { return tor.accepted + direct.accepted > 0; }, 500);
	EXO_ASSERT(tor.accepted == 0 && direct.accepted == 0);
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
