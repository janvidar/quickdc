/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * The onion service, against a fake of Tor's control port that answers as Tor
 * does and writes down what it was told.
 */

#include "quickdc.h"
#include "api/core.h"
#include "api/server.h"
#include "config/preferences.h"
#include "config/settings.h"
#include "network/onionservice.h"

#include "faketor.h"
#include "spareport.h"

#include <samurai/eventloop.h>
#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/serversocket.h>
#include <samurai/io/net/socket.h>
#include <samurai/io/net/socketaddress.h>
#include <samurai/io/net/socketmonitor.h>
#include <samurai/timer.h>

#include <samurai/posix.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

std::string scratch(const char* leaf)
{
	static int counter = 0;
	return "/tmp/quickdc_onion_" + std::to_string((int) getpid())
		+ "_" + std::to_string(counter++) + "_" + leaf;
}

using FakeTor::pump;
using FakeControl = FakeTor::Control;
const std::string SERVICE = FakeTor::service();

/* An onion service on a loop of its own, and how many times it said something changed. */
struct Rig {
	Samurai::EventLoop loop;
	FakeControl tor{loop};
	int changes = 0;
	QuickDC::OnionService onion{loop, [this] { changes++; }};

	void turn() { loop.monitor().wait(10); loop.timers().process(); }

	QuickDC::OnionService::Wanted wanted(const std::string& key = std::string()) const
	{
		QuickDC::OnionService::Wanted w;
		w.control = tor.address();
		w.key = key;
		w.port = 1411;
		w.target = 41411;
		return w;
	}

	bool up() { return pump([this] { turn(); }, [this] { return !onion.address().empty(); }); }
	bool failed() { return pump([this] { turn(); }, [this] { return !onion.problem().empty(); }); }
};

bool told(const std::vector<std::string>& lines, const std::string& line)
{
	for (const std::string& at : lines) if (at == line) return true;
	return false;
}

}

/* The first time, Tor makes the key, and it is handed back to be kept. */
EXO_TEST(onion_a_new_service_is_made_and_its_key_kept,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	rig.onion.start(rig.wanted());
	EXO_ASSERT(rig.up());
	EXO_ASSERT(rig.onion.address() == SERVICE + ".onion");
	EXO_ASSERT(rig.onion.key() == "ED25519-V3:MADEBYTOR");
	EXO_ASSERT(rig.onion.problem().empty());
	EXO_ASSERT(rig.changes >= 1);
	EXO_ASSERT(told(rig.tor.told, "ADD_ONION NEW:ED25519-V3 Port=1411,127.0.0.1:41411"));
	return 1;
});

/* A kept key is given back, so the address is the one users were told. */
EXO_TEST(onion_a_kept_key_is_the_same_address,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	rig.onion.start(rig.wanted("ED25519-V3:KEPT"));
	EXO_ASSERT(rig.up());
	EXO_ASSERT(told(rig.tor.told, "ADD_ONION ED25519-V3:KEPT Port=1411,127.0.0.1:41411"));
	EXO_ASSERT(rig.onion.key() == "ED25519-V3:KEPT");
	return 1;
});

/* The cookie is read and sent as hex, which is what COOKIE authentication is. */
EXO_TEST(onion_the_cookie_file_is_how_it_gets_in,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	const std::string cookie = scratch("control_auth_cookie");
	{
		FILE* fh = fopen(cookie.c_str(), "wb");
		EXO_ASSERT(fh);
		for (int n = 0; n < 32; n++) fputc(n * 7, fh);
		fclose(fh);
	}
	std::string hex = "AUTHENTICATE ";
	for (int n = 0; n < 32; n++)
	{
		char pair[3];
		snprintf(pair, sizeof(pair), "%02X", (n * 7) & 0xFF);
		hex += pair;
	}

	rig.tor.auth = "METHODS=COOKIE,SAFECOOKIE COOKIEFILE=\"" + cookie + "\"";
	rig.tor.accept = hex;
	rig.onion.start(rig.wanted());
	const bool up = rig.up();
	std::remove(cookie.c_str());
	EXO_ASSERT(up);
	return 1;
});

/* A cookie the user may not read says so, and what to do about it. */
EXO_TEST(onion_an_unreadable_cookie_says_why,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	rig.tor.auth = "METHODS=COOKIE,SAFECOOKIE COOKIEFILE=\"/nonexistent/control_auth_cookie\"";
	rig.onion.start(rig.wanted());
	EXO_ASSERT(rig.failed());
	EXO_ASSERT(rig.onion.address().empty());
	EXO_ASSERT(rig.onion.problem().find("cookie") != std::string::npos);
	return 1;
});

/* A password is sent where one is set and asked for, and where it is wrong that is what is said. */
EXO_TEST(onion_a_password_is_sent_quoted_and_a_wrong_one_reported,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	rig.tor.auth = "METHODS=HASHEDPASSWORD";
	rig.tor.accept = "AUTHENTICATE \"s3\\\"cret\"";
	QuickDC::OnionService::Wanted wanted = rig.wanted();
	wanted.password = "s3\"cret";
	rig.onion.start(wanted);
	EXO_ASSERT(rig.up());

	Rig wrong;
	if (!wrong.tor.listen()) EXO_SKIP("cannot listen");
	wrong.tor.auth = "METHODS=HASHEDPASSWORD";
	wrong.tor.accept = "AUTHENTICATE \"right\"";
	QuickDC::OnionService::Wanted guess = wrong.wanted();
	guess.password = "wrong";
	wrong.onion.start(guess);
	EXO_ASSERT(wrong.failed());
	EXO_ASSERT(wrong.onion.problem().find("did not accept") != std::string::npos);
	return 1;
});

/* No password set where one is wanted is said in as many words. */
EXO_TEST(onion_a_password_wanted_and_not_set_is_said,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	rig.tor.auth = "METHODS=HASHEDPASSWORD";
	rig.onion.start(rig.wanted());
	EXO_ASSERT(rig.failed());
	EXO_ASSERT(rig.onion.problem().find("password") != std::string::npos);
	return 1;
});

/* The service lives as long as the control connection; when Tor lets go, so does the address. */
EXO_TEST(onion_the_address_goes_with_the_control_connection,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	rig.onion.start(rig.wanted());
	EXO_ASSERT(rig.up());

	rig.tor.hangUp();
	EXO_ASSERT(rig.failed());
	EXO_ASSERT(rig.onion.address().empty());
	EXO_ASSERT(rig.onion.problem().find("closed") != std::string::npos);
	return 1;
});

/* Nothing listening is a problem to show, not an address. */
EXO_TEST(onion_no_tor_is_said,
{
	Samurai::EventLoop loop;
	const uint16_t nobody = SparePort::paired(loop);
	if (!nobody) EXO_SKIP("no spare port");

	Rig rig;
	QuickDC::OnionService::Wanted wanted;
	wanted.control = "127.0.0.1:" + std::to_string(nobody);
	wanted.port = 1411;
	wanted.target = 41411;
	rig.onion.start(wanted);
	EXO_ASSERT(rig.failed());
	EXO_ASSERT(rig.onion.address().empty());
	return 1;
});

/* Asked for the same thing twice, it does not start over. */
EXO_TEST(onion_the_same_wish_twice_is_one_service,
{
	Rig rig;
	if (!rig.tor.listen()) EXO_SKIP("cannot listen");

	rig.onion.start(rig.wanted());
	EXO_ASSERT(rig.up());
	rig.onion.start(rig.wanted(rig.onion.key()));
	pump([&] { rig.turn(); }, [] { return false; }, 200);
	EXO_ASSERT(rig.tor.accepted == 1);
	EXO_ASSERT(!rig.onion.address().empty());

	rig.onion.stop();
	EXO_ASSERT(rig.onion.address().empty() && rig.onion.problem().empty());
	return 1;
});

/* The core keeps one in Tor mode for its peer port, keeps Tor's key, and says where it is. */
EXO_TEST(onion_the_core_keeps_one_in_tor_mode,
{
	Samurai::EventLoop probe;
	const uint16_t port = SparePort::paired(probe);
	if (!port) EXO_SKIP("no spare port");

	std::string home = "/tmp/quickdc_onion_home_XXXXXX";
	EXO_ASSERT(mkdtemp(home.data()) != nullptr);

	std::string kept;
	std::string address;
	bool failedOver = false;
	{
		QuickDC::Core::Home where;
		where.directory = home;
		where.settings["Network"] = {{"Mode", "advanced"}, {"Bind", "127.0.0.1"}, {"Bind6", ""},
		                             {"Port", std::to_string(port)}, {"Reachability server", ""},
		                             {"Built-in Tor", "0"}};
		QuickDC::Core core(where);
		FakeControl tor(core.loop());
		if (!tor.listen()) { std::filesystem::remove_all(home); EXO_SKIP("cannot listen"); }
		EXO_ASSERT(core.onion && !core.onion->started());

		core.config->setString("Network", "Tor control", tor.address());
		core.config->setString("Network", "Mode", "tor");
		pump([&] { core.run(); }, [&] { return !core.onion->address().empty(); });

		address = core.onion->address();
		kept = core.config->peekString("Network", "Onion key", "");
		const bool forwarded = told(tor.told, "ADD_ONION NEW:ED25519-V3 Port=" + std::to_string(port)
			+ ",127.0.0.1:" + std::to_string(core.server->peerDoor()))
			&& core.server->peerDoor() && core.server->peerDoor() != core.server->boundPort();

		core.config->setString("Network", "Mode", "passive");
		pump([&] { core.run(); }, [&] { return !core.onion->started(); });
		failedOver = !core.onion->started() && core.onion->address().empty() && forwarded;
	}
	std::filesystem::remove_all(home);

	EXO_ASSERT(address == SERVICE + ".onion");
	EXO_ASSERT(kept == "ED25519-V3:MADEBYTOR");
	EXO_ASSERT(failedOver);
	return 1;
});
