/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * The Tor this client runs itself, against faketorprogram.cpp in place of tor:
 * the same way of being started, the same answers on the control port. Whether
 * a real Tor gets onto the network is what docs/tor.md's manual check is for.
 */

#include "quickdc.h"
#include "api/core.h"
#include "api/networkmode.h"
#include "api/protocol.h"
#include "api/server.h"
#include "api/service.h"
#include "config/preferences.h"
#include "config/settings.h"
#include "network/onionservice.h"
#include "network/tor.h"
#include "network/torcontrol.h"
#include "network/torprocess.h"
#include "network/webproxy.h"

#include "faketor.h"
#include "spareport.h"

#include <samurai/eventloop.h>
#include <samurai/io/net/socketmonitor.h>
#include <samurai/timer.h>

#include <samurai/posix.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <signal.h>
#endif

namespace {

using FakeTor::pump;
using State = QuickDC::TorProcess::State;

std::string scratchDir()
{
	static int counter = 0;
	const std::string dir = (std::filesystem::temp_directory_path() / ("quickdc_torprocess_"
		+ std::to_string((int) getpid()) + "_" + std::to_string(counter++))).string();
	std::filesystem::create_directories(dir);
	return dir;
}

void mode(const char* how)
{
#if defined(_WIN32)
	_putenv_s("FAKETOR_MODE", how);
#else
	if (*how) setenv("FAKETOR_MODE", how, 1);
	else unsetenv("FAKETOR_MODE");
#endif
}

/* No such process any more; Windows is taken at TorProcess's word. A directive cannot sit in a test's body, a macro argument. */
bool gone(int pid)
{
#if defined(_WIN32)
	(void) pid;
	return true;
#else
	return kill(pid, 0) != 0;
#endif
}

/* A TorProcess on a loop of its own, the states it went through, and a directory removed after. */
struct Rig {
	Samurai::EventLoop loop;
	std::vector<State> seen;
	QuickDC::TorProcess tor{loop, [this] { if (seen.empty() || seen.back() != tor.state()) seen.push_back(tor.state()); }};
	std::string dir = scratchDir();

	~Rig()
	{
		tor.stop();
		std::error_code ec;
		std::filesystem::remove_all(dir, ec);
		mode("");
	}

	void turn() { loop.monitor().wait(10); loop.timers().process(); }
	bool reaches(State state, int ms = 10000) { return pump([this] { turn(); }, [&] { return tor.state() == state; }, ms); }

	bool saw(State state) const
	{
		for (State at : seen) if (at == state) return true;
		return false;
	}

	int fakePid() const
	{
		std::ifstream file(std::filesystem::path(dir) / "fake.pid");
		int pid = 0;
		file >> pid;
		return pid;
	}
};

}

/* Started, it connects, and only then says where its SOCKS port is. */
EXO_TEST(torprocess_starts_and_connects,
{
	Rig rig;
	rig.tor.start(QUICKDC_FAKETOR, rig.dir);
	EXO_ASSERT(rig.tor.started());
	EXO_ASSERT(rig.reaches(State::Ready));
	EXO_ASSERT(rig.saw(State::Starting) && rig.saw(State::Connecting));
	EXO_ASSERT(rig.tor.progress() == 100 && rig.tor.summary() == "Done");
	EXO_ASSERT(rig.tor.socks().rfind("127.0.0.1:", 0) == 0);
	EXO_ASSERT(rig.tor.control().rfind("127.0.0.1:", 0) == 0);
	EXO_ASSERT(rig.tor.problem().empty());
	return 1;
});

/* Tor is told everything it needs, the loopback alone, and who owns it. */
EXO_TEST(torprocess_writes_a_torrc_of_its_own,
{
	Rig rig;
	rig.tor.start(QUICKDC_FAKETOR, rig.dir);
	EXO_ASSERT(rig.reaches(State::Ready));

	std::ifstream file(std::filesystem::path(rig.dir) / "torrc");
	const std::string torrc((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	EXO_ASSERT(torrc.find("\nSocksPort 127.0.0.1:auto\n") != std::string::npos);
	EXO_ASSERT(torrc.find("\nControlPort 127.0.0.1:auto\n") != std::string::npos);
	EXO_ASSERT(torrc.find("\nCookieAuthentication 1\n") != std::string::npos);
	EXO_ASSERT(torrc.find("\nClientOnly 1\n") != std::string::npos);
	EXO_ASSERT(torrc.find("\n__OwningControllerProcess " + std::to_string((int) getpid()) + "\n") != std::string::npos);
	EXO_ASSERT(torrc.find("DataDirectory " + QuickDC::TorControl::quoted((std::filesystem::path(rig.dir) / "data").string())) != std::string::npos);
	return 1;
});

/* A Tor that exits says so, and where to look. */
EXO_TEST(torprocess_an_exit_is_reported,
{
	Rig rig;
	mode("exit");
	rig.tor.start(QUICKDC_FAKETOR, rig.dir);
	EXO_ASSERT(rig.reaches(State::Failed));
	EXO_ASSERT(rig.tor.problem().find("exited with status 1") != std::string::npos);
	EXO_ASSERT(rig.tor.socks().empty());
	EXO_ASSERT(rig.tor.started());
	return 1;
});

/* No program there at all is a reason, not a hang. */
EXO_TEST(torprocess_a_missing_program_is_reported,
{
	Rig rig;
	rig.tor.start((std::filesystem::path(rig.dir) / "no-such-tor").string(), rig.dir);
	EXO_ASSERT(rig.reaches(State::Failed));
	EXO_ASSERT(!rig.tor.problem().empty());
	return 1;
});

/* Losing the control connection is losing Tor. */
EXO_TEST(torprocess_a_closed_control_connection_is_a_failure,
{
	Rig rig;
	mode("drop");
	rig.tor.start(QUICKDC_FAKETOR, rig.dir);
	EXO_ASSERT(rig.reaches(State::Ready));
	EXO_ASSERT(rig.reaches(State::Failed));
	EXO_ASSERT(rig.tor.socks().empty());
	EXO_ASSERT(rig.tor.problem().find("control connection") != std::string::npos);
	return 1;
});

/* Stopped, Tor is gone, and nothing is said to be wrong. */
EXO_TEST(torprocess_stop_ends_tor,
{
	Rig rig;
	rig.tor.start(QUICKDC_FAKETOR, rig.dir);
	EXO_ASSERT(rig.reaches(State::Ready));
	const int pid = rig.fakePid();
	EXO_ASSERT(pid > 0);

	rig.tor.stop();
	EXO_ASSERT(rig.tor.state() == State::Off && !rig.tor.started());
	EXO_ASSERT(rig.tor.socks().empty() && rig.tor.problem().empty());
	EXO_ASSERT(gone(pid));
	return 1;
});

/* The core runs it in Tor mode, routes through it once connected, has its onion made by it, and lets it go after. */
EXO_TEST(torprocess_the_core_runs_its_own_tor_in_tor_mode,
{
	Samurai::EventLoop probe;
	const uint16_t port = SparePort::paired(probe);
	if (!port) EXO_SKIP("no spare port");

	const std::string home = scratchDir();
	bool routed = false, onion = false, stopped = false, unrouted = false;
	{
		QuickDC::Core::Home where;
		where.directory = home;
		where.settings["Network"] = {{"Mode", "advanced"}, {"Bind", "127.0.0.1"}, {"Bind6", ""},
		                             {"Port", std::to_string(port)}, {"Reachability server", ""},
		                             {"Tor program", QUICKDC_FAKETOR}};
		QuickDC::Core core(where);
		EXO_ASSERT(core.tor && !core.tor->started());
		EXO_ASSERT(!QuickDC::torRoute(*core.config, "hub"));

		core.config->setString("Network", "Mode", "tor");
		pump([&] { core.run(); }, [&] { return core.tor->state() == State::Ready && !core.onion->address().empty(); });

		const auto route = QuickDC::torRoute(*core.config, "hub");
		routed = route && ("127.0.0.1:" + std::to_string(route->getPort())) == core.tor->socks();
		onion = core.onion->address() == std::string(FakeTor::service()) + ".onion"
			&& core.config->peekString("Network", "Onion key", "") == "ED25519-V3:FAKETOR";

		core.config->setString("Network", "Mode", "passive");
		pump([&] { core.run(); }, [&] { return !core.tor->started(); });
		stopped = !core.tor->started() && !core.onion->started();
		unrouted = !QuickDC::torRoute(*core.config, "hub");
	}
	std::error_code ec;
	std::filesystem::remove_all(home, ec);

	EXO_ASSERT(routed);
	EXO_ASSERT(onion);
	EXO_ASSERT(stopped);
	EXO_ASSERT(unrouted);
	return 1;
});

/* The local hub is an onion service of its own: another key, another address, Tor's delivery to its own door. */
EXO_TEST(torprocess_the_local_hub_has_an_onion_of_its_own,
{
	Samurai::EventLoop probe;
	const uint16_t port = SparePort::paired(probe);
	if (!port) EXO_SKIP("no spare port");

	const std::string home = scratchDir();
	bool apart = false, doors = false, kept = false, stopped = false;
	{
		QuickDC::Core::Home where;
		where.directory = home;
		where.settings["Network"] = {{"Mode", "tor"}, {"Bind", "127.0.0.1"}, {"Bind6", ""},
		                             {"Port", std::to_string(port)}, {"Reachability server", ""},
		                             {"Tor program", QUICKDC_FAKETOR}};
		where.settings["Local hub"] = {{"Enabled", "1"}};
		QuickDC::Core core(where);
		EXO_ASSERT(core.hubOnion);
		pump([&] { core.run(); }, [&] { return !core.onion->address().empty() && !core.hubOnion->address().empty(); });

		apart = !core.onion->address().empty() && !core.hubOnion->address().empty()
			&& core.onion->address() != core.hubOnion->address();
		doors = core.server->peerDoor() && core.server->hubDoor()
			&& core.onion->wanted().target == core.server->peerDoor()
			&& core.hubOnion->wanted().target == core.server->hubDoor()
			&& core.hubOnion->wanted().port == port;
		const std::string peerKey = core.config->peekString("Network", "Onion key", "");
		const std::string hubKey = core.config->peekString("Local hub", "Onion key", "");
		kept = !peerKey.empty() && !hubKey.empty() && peerKey != hubKey;

		core.config->setBool("Local hub", "Enabled", false);
		pump([&] { core.run(); }, [&] { return !core.hubOnion->started(); });
		stopped = !core.hubOnion->started() && core.onion->started();
	}
	std::error_code ec;
	std::filesystem::remove_all(home, ec);

	EXO_ASSERT(apart);
	EXO_ASSERT(doors);
	EXO_ASSERT(kept);
	EXO_ASSERT(stopped);
	return 1;
});

/* The client proper waits for its person: no Tor until set up. An older configuration is asked once too; one a test builds never. */
EXO_TEST(torprocess_nothing_runs_before_setup,
{
	Samurai::EventLoop probe;
	const uint16_t port = SparePort::paired(probe);
	if (!port) EXO_SKIP("no spare port");

	const std::string home = scratchDir();
	bool held = false, ran = false, once = false, older = false, unasked = false;
	{
		QuickDC::Core::Home where;
		where.directory = home;
		where.askFirst = true;
		where.settings["Network"] = {{"Mode", "tor"}, {"Bind", "127.0.0.1"}, {"Bind6", ""},
		                             {"Port", std::to_string(port)}, {"Reachability server", ""},
		                             {"Tor program", QUICKDC_FAKETOR}};
		QuickDC::Core core(where);
		pump([&] { core.run(); }, [] { return false; }, 300);
		held = QuickDC::Settings::heldForSetup(*core.config) && !core.tor->started() && !core.onion->started();

		core.config->setBool("Setup", "Done", true);
		/* The onion service asks once the control port is up, so its address can
		 * come before Tor has finished bootstrapping. */
		const auto up = [&] { return core.tor->state() == State::Ready && !core.onion->address().empty(); };
		pump([&] { core.run(); }, up);
		ran = up();
		core.config->write();
	}
	{
		QuickDC::Core::Home where;
		where.directory = home;
		where.askFirst = true;
		QuickDC::Core core(where);
		once = !QuickDC::Settings::heldForSetup(*core.config);
	}
	/* Older than the setting: no [Setup] in it at all. */
	const std::string before = scratchDir();
	std::ofstream(std::filesystem::path(before) / "quickdc.conf") << "[Network]\nMode=passive\nReachability server=\n";
	{
		QuickDC::Core::Home where;
		where.directory = before;
		QuickDC::Core core(where);
		unasked = !QuickDC::Settings::heldForSetup(*core.config);
	}
	{
		QuickDC::Core::Home where;
		where.directory = before;
		where.askFirst = true;
		QuickDC::Core core(where);
		older = QuickDC::Settings::heldForSetup(*core.config);
	}
	std::error_code ec;
	std::filesystem::remove_all(home, ec);
	std::filesystem::remove_all(before, ec);

	EXO_ASSERT(held);
	EXO_ASSERT(ran);
	EXO_ASSERT(once);
	EXO_ASSERT(unasked);
	EXO_ASSERT(older);
	return 1;
});

/* Started in Tor mode over a configuration that says otherwise: Tor from the first, through the setup, until a mode is chosen. */
EXO_TEST(torprocess_a_run_started_in_tor_mode_stays_in_it,
{
	using QuickDC::NetworkMode;
	Samurai::EventLoop probe;
	const uint16_t port = SparePort::paired(probe);
	if (!port) EXO_SKIP("no spare port");

	const std::string home = scratchDir();
	bool waited = false, throughSetup = false, unstored = false, ran = false, ended = false;
	{
		QuickDC::Core::Home where;
		where.directory = home;
		where.askFirst = true;
		where.mode = NetworkMode::Tor;
		where.settings["Network"] = {{"Mode", "automatic"}, {"Bind", "127.0.0.1"}, {"Bind6", ""},
		                             {"Port", std::to_string(port)}, {"Reachability server", ""},
		                             {"Tor program", QUICKDC_FAKETOR}};
		QuickDC::Core core(where);
		waited = QuickDC::torMode(*core.config) && !QuickDC::torRoute(*core.config, "hub") && QuickDC::webWaits(*core.config);

		/* The setup's answer is stored, for the next run. */
		core.service->execute(QuickDC::Api::Commands::SetConnectionMode{NetworkMode::Passive, false, false, 1});
		pump([&] { core.run(); }, [&] { return QuickDC::storedNetworkMode(*core.config) == NetworkMode::Passive; });
		throughSetup = QuickDC::storedNetworkMode(*core.config) == NetworkMode::Passive && QuickDC::torMode(*core.config);

		core.config->setBool("Setup", "Done", true);
		pump([&] { core.run(); }, [&] { return core.tor->state() == State::Ready; });
		ran = core.tor->state() == State::Ready && QuickDC::torRoute(*core.config, "hub").has_value();
		unstored = core.config->peekString("Network", "Mode", "") == "passive";
		for (const QuickDC::Api::Event& event : core.state())
			if (const auto* told = event.as<QuickDC::Api::Events::ConnectionMode>())
				unstored = unstored && told->forRun && told->mode == NetworkMode::Tor;

		/* The mode stored already, chosen by hand: nothing in the store changes, and the run's mode ends. */
		core.service->execute(QuickDC::Api::Commands::SetConnectionMode{NetworkMode::Passive, false, false, 2});
		pump([&] { core.run(); }, [&] { return !core.tor->started(); });
		ended = !core.tor->started() && QuickDC::networkModeInForce(*core.config) == NetworkMode::Passive;
	}
	std::error_code ec;
	std::filesystem::remove_all(home, ec);

	EXO_ASSERT(waited);
	EXO_ASSERT(throughSetup);
	EXO_ASSERT(ran);
	EXO_ASSERT(unstored);
	EXO_ASSERT(ended);
	return 1;
});
