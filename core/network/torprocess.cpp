/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/torprocess.h"

#include "debug/dbg.h"
#include "network/torcontrol.h"

#include <samurai/eventloop.h>
#include <samurai/io/net/proxy.h>
#include <samurai/io/net/socket.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace fs = std::filesystem;

namespace {

const std::chrono::milliseconds POLL(100);
const int POLLS_TO_START = QUICKDC_TOR_START_SECONDS * 10;

#if defined(_WIN32)
const char* const EXECUTABLE = "tor.exe";
#else
const char* const EXECUTABLE = "tor";
#endif

/* A torrc value: quoted, so that a path with spaces or backslashes is read as written. */
std::string value(const fs::path& path)
{
	return QuickDC::TorControl::quoted(path.string());
}

fs::path ownExecutable()
{
#if defined(__linux__)
	std::error_code ec;
	return fs::read_symlink("/proc/self/exe", ec);
#elif defined(__APPLE__)
	char path[4096];
	uint32_t size = sizeof(path);
	if (_NSGetExecutablePath(path, &size) != 0) return fs::path();
	std::error_code ec;
	return fs::canonical(path, ec);
#elif defined(_WIN32)
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
	return (length > 0 && length < MAX_PATH) ? fs::path(path) : fs::path();
#else
	return fs::path();
#endif
}

}

QuickDC::TorProcess::TorProcess(Samurai::EventLoop& loop_, std::function<void()> changed_)
	: loop(loop_), changed(std::move(changed_))
{
}

QuickDC::TorProcess::~TorProcess()
{
	on = false;
	teardown();
}

std::string QuickDC::TorProcess::bundled()
{
	const fs::path executable = ownExecutable();
	if (executable.empty()) return std::string();

	/* Beside the program; in a macOS bundle, among its helpers. */
	const fs::path here = executable.parent_path();
	for (const fs::path& candidate : {here / "tor" / EXECUTABLE, here.parent_path() / "Helpers" / "tor" / EXECUTABLE})
	{
		std::error_code ec;
		if (fs::is_regular_file(candidate, ec)) return candidate.string();
	}
	return std::string();
}

std::string QuickDC::TorProcess::cookie() const
{
	return (fs::path(directory) / "data" / "control_auth_cookie").string();
}

void QuickDC::TorProcess::start(const std::string& program_, const std::string& directory_)
{
	if (on && program_ == program && directory_ == directory) return;

	teardown();
	program = program_;
	directory = directory_;
	on = true;
	launch();
}

void QuickDC::TorProcess::stop()
{
	if (!on) return;
	on = false;
	teardown();
	why.clear();
	now = State::Off;
	tell();
}

void QuickDC::TorProcess::tell()
{
	if (changed) changed();
}

void QuickDC::TorProcess::launch()
{
	again.reset();
	percent = 0;
	phase.clear();

	const std::string executable = program.empty() ? bundled() : program;
	if (executable.empty())
		return fail("this QuickDC was built without a Tor of its own; use the Tor already running on this computer instead");
	program = executable;

	std::error_code ec;
	const fs::path home(directory);
	fs::create_directories(home / "data", ec);
	if (ec) return fail("Tor's directory " + home.string() + " could not be made: " + ec.message());

	/* Tor refuses a data directory others can read. */
	fs::permissions(home / "data", fs::perms::owner_all, fs::perm_options::replace, ec);
	fs::remove(home / "control-port", ec);

	std::ofstream torrc(home / "torrc", std::ios::trunc);
	torrc << "# Written by QuickDC each time it starts Tor; changes are lost.\n"
	      << "DataDirectory " << value(home / "data") << "\n"
	      << "SocksPort 127.0.0.1:auto\n"
	      << "ControlPort 127.0.0.1:auto\n"
	      << "ControlPortWriteToFile " << value(home / "control-port") << "\n"
	      << "CookieAuthentication 1\n"
	      << "CookieAuthFile " << value(home / "data" / "control_auth_cookie") << "\n"
	      << "ClientOnly 1\n"
	      << "AvoidDiskWrites 1\n"
	      << "Log " << QuickDC::TorControl::quoted("notice file " + (home / "tor.log").string()) << "\n"
#if defined(_WIN32)
	      << "__OwningControllerProcess " << GetCurrentProcessId() << "\n";
#else
	      << "__OwningControllerProcess " << getpid() << "\n";
#endif
	torrc.close();
	std::ofstream(home / "torrc-defaults", std::ios::trunc).close();
	if (!torrc) return fail("Tor's settings could not be written to " + (home / "torrc").string());

	std::string failure;
	if (!spawn(failure)) return fail(failure);

	QDBG("Started Tor: %s", program.c_str());
	now = State::Starting;
	why.clear();
	waited = 0;
	poll = std::make_unique<Samurai::Timer>(loop, this, POLL, false);
	tell();
}

#if defined(_WIN32)

bool QuickDC::TorProcess::spawn(std::string& failure)
{
	const fs::path home(directory);
	const auto quote = [](const std::wstring& text) { return L"\"" + text + L"\""; };
	std::wstring command = quote(fs::path(program).wstring())
		+ L" -f " + quote((home / "torrc").wstring())
		+ L" --defaults-torrc " + quote((home / "torrc-defaults").wstring())
		+ L" --hush";

	STARTUPINFOW startup {};
	startup.cb = sizeof(startup);
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdInput = startup.hStdOutput = startup.hStdError = INVALID_HANDLE_VALUE;
	PROCESS_INFORMATION started {};

	/* Its DLLs are beside it, which is the first place Windows looks. */
	if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
	                    nullptr, fs::path(program).parent_path().wstring().c_str(), &startup, &started))
	{
		failure = "Tor could not be started (error " + std::to_string(GetLastError()) + ")";
		return false;
	}
	CloseHandle(started.hThread);
	process = started.hProcess;
	return true;
}

bool QuickDC::TorProcess::exited(std::string& how)
{
	if (!process) return false;
	DWORD code = 0;
	if (!GetExitCodeProcess(process, &code) || code == STILL_ACTIVE) return false;
	CloseHandle(process);
	process = nullptr;
	how = "with status " + std::to_string(code);
	return true;
}

void QuickDC::TorProcess::terminate()
{
	if (!process) return;
	if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT)
	{
		TerminateProcess(process, 1);
		WaitForSingleObject(process, 2000);
	}
	CloseHandle(process);
	process = nullptr;
}

#else

bool QuickDC::TorProcess::spawn(std::string& failure)
{
	const fs::path home(directory);
	const std::string torrc = (home / "torrc").string();
	const std::string defaults = (home / "torrc-defaults").string();
	const std::string out = (home / "tor.out").string();
	const char* argv[] = {program.c_str(), "-f", torrc.c_str(), "--defaults-torrc", defaults.c_str(), "--hush", nullptr};

	/*
	 * On Linux its libraries are beside it and not where the loader looks, which is
	 * how the expert bundle is meant to be run: ahead of anything already on the
	 * path, which in an AppImage is QuickDC's own OpenSSL. The macOS build finds its
	 * own through @executable_path.
	 */
	const std::string libraries = fs::path(program).parent_path().string();
	std::vector<std::string> owned;
	for (char** each = environ; *each; ++each)
	{
		const std::string entry(*each);
		if (entry.rfind("LD_LIBRARY_PATH=", 0) == 0 || entry.rfind("DYLD_LIBRARY_PATH=", 0) == 0) continue;
		owned.push_back(entry);
	}
	const char* inherited = std::getenv("LD_LIBRARY_PATH");
	owned.push_back("LD_LIBRARY_PATH=" + libraries + (inherited && *inherited ? ":" + std::string(inherited) : std::string()));
	std::vector<char*> env;
	for (std::string& entry : owned) env.push_back(entry.data());
	env.push_back(nullptr);

	/* Nothing of ours: what Tor says before its log is open goes to a file, and qdc's stdout is JSON. */
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_addopen(&actions, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	posix_spawn_file_actions_adddup2(&actions, 1, 2);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
	posix_spawn_file_actions_addclosefrom_np(&actions, 3);
#endif

	pid_t child = 0;
	const int error = posix_spawn(&child, argv[0], &actions, nullptr, const_cast<char* const*>(argv), env.data());
	posix_spawn_file_actions_destroy(&actions);
	if (error != 0)
	{
		failure = "Tor could not be started from " + program + ": " + std::generic_category().message(error);
		return false;
	}
	pid = child;
	return true;
}

bool QuickDC::TorProcess::exited(std::string& how)
{
	if (pid <= 0) return false;
	int status = 0;
	if (waitpid(pid, &status, WNOHANG) != pid) return false;
	pid = 0;
	if (WIFSIGNALED(status)) how = "on signal " + std::to_string(WTERMSIG(status));
	else how = "with status " + std::to_string(WEXITSTATUS(status));
	return true;
}

void QuickDC::TorProcess::terminate()
{
	if (pid <= 0) return;
	kill(pid, SIGTERM);

	/* A client Tor exits at once on SIGTERM; this is only ever a moment, and then never longer than two seconds. */
	for (int n = 0; n < 200; n++)
	{
		if (waitpid(pid, nullptr, WNOHANG) == pid) { pid = 0; return; }
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	kill(pid, SIGKILL);
	waitpid(pid, nullptr, 0);
	pid = 0;
}

#endif

void QuickDC::TorProcess::teardown()
{
	poll.reset();
	again.reset();
	if (socket)
	{
		socket->setEventHandler(nullptr);
		socket->disconnect();
		socket.reset();
	}
	terminate();
	asked.clear();
	buffer.clear();
	lines.clear();
	socksAt.clear();
	pending.clear();
	controlAt.clear();
	percent = 0;
}

void QuickDC::TorProcess::fail(const std::string& reason)
{
	QERR("Tor: %s", reason.c_str());
	teardown();
	now = State::Failed;
	why = reason;
	if (on) again = std::make_unique<Samurai::Timer>(loop, this, static_cast<time_t>(QUICKDC_TOR_RESTART_SECONDS), true);
	tell();
}

void QuickDC::TorProcess::EventTimeout(Samurai::Timer* timer)
{
	if (timer == again.get())
	{
		if (on) launch();
		return;
	}

	std::string how;
	if (exited(how))
		return fail("Tor exited " + how + "; what it said is in " + directory);

	if (socket) return;

	std::ifstream file(fs::path(directory) / "control-port");
	std::string line;
	if (std::getline(file, line) && line.rfind("PORT=", 0) == 0)
	{
		controlAt = line.substr(5);
		while (!controlAt.empty() && (controlAt.back() == '\r' || controlAt.back() == ' ')) controlAt.pop_back();
		return dialControl();
	}

	if (++waited >= POLLS_TO_START)
		fail("Tor did not open its control port within " + std::to_string(QUICKDC_TOR_START_SECONDS) + " seconds");
}

void QuickDC::TorProcess::dialControl()
{
	std::string host;
	uint16_t port = 0;
	if (!TorControl::splitAddress(controlAt, host, port))
		return fail("Tor wrote a control port that is not a host:port: " + controlAt);

	socket = Samurai::IO::Net::Socket::create(loop, this, host, port);
	if (!socket) return fail("Tor's control port could not be dialled");
	socket->setProxy(Samurai::IO::Net::ProxySettings());
	socket->connect();
}

void QuickDC::TorProcess::send(const std::string& line, Asked what)
{
	asked.push_back(what);
	const std::string out = line + "\r\n";
	if (socket) socket->write(out.data(), out.size());
}

void QuickDC::TorProcess::EventConnected(const Samurai::IO::Net::Socket*)
{
	std::string failure;
	const std::string authenticate = TorControl::cookieLine(cookie(), failure);
	if (authenticate.empty()) return fail(failure);

	/* All at once: Tor answers in order, and the first refusal ends it. */
	send(authenticate, Asked::Authenticate);
	send("TAKEOWNERSHIP", Asked::TakeOwnership);
	send("GETINFO net/listeners/socks", Asked::Socks);
	send("SETEVENTS STATUS_CLIENT", Asked::Events);
	send("GETINFO status/bootstrap-phase", Asked::Bootstrap);
}

void QuickDC::TorProcess::EventDisconnected(const Samurai::IO::Net::Socket*)
{
	fail("Tor closed its control connection");
}

void QuickDC::TorProcess::EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError, const char* message)
{
	fail(std::string("Tor's control port could not be reached: ") + (message ? message : "no reason given"));
}

void QuickDC::TorProcess::EventTimeout(const Samurai::IO::Net::Socket*)
{
	fail("Tor's control port did not answer");
}

void QuickDC::TorProcess::EventDataAvailable(const Samurai::IO::Net::Socket*)
{
	for (;;)
	{
		char chunk[4096];
		size_t got = 0;
		std::error_code ec;
		if (!socket || socket->read(chunk, sizeof(chunk), got, ec) != Samurai::IO::ReadResult::Ok || !got) break;
		buffer.append(chunk, got);
	}

	size_t end;
	while ((end = buffer.find("\r\n")) != std::string::npos)
	{
		const std::string line = buffer.substr(0, end);
		buffer.erase(0, end + 2);
		if (line.size() < 4) return fail("Tor's control port said something that is not a reply");

		/* Events come between replies, never within one, and STATUS_CLIENT's are one line. */
		if (line.compare(0, 4, "650 ") == 0)
		{
			bootstrap(line.substr(4));
			continue;
		}

		lines.push_back(line.substr(4));
		if (line[3] != ' ') continue;

		std::vector<std::string> whole;
		whole.swap(lines);
		reply(std::atoi(line.substr(0, 3).c_str()), whole);
		if (!socket) return;
	}
}

void QuickDC::TorProcess::reply(int code, const std::vector<std::string>& got)
{
	if (asked.empty()) return;
	const Asked what = asked.front();
	asked.pop_front();

	const std::string said = got.empty() ? std::string() : got.back();
	if (code != 250) return fail("Tor's control port refused us: " + said);

	switch (what)
	{
		case Asked::Authenticate:
		case Asked::TakeOwnership:
		case Asked::Events:
			return;

		case Asked::Socks:
		{
			/* net/listeners/socks="127.0.0.1:44793"; the first, there being one. */
			std::string address;
			for (const std::string& line : got)
				if (line.rfind("net/listeners/socks=", 0) == 0) address = line.substr(20);
			if (!address.empty() && address.front() == '"') address = address.substr(1, address.find('"', 1) - 1);
			const size_t space = address.find(' ');
			if (space != std::string::npos) address.resize(space);
			if (address.empty()) return fail("Tor did not say where its SOCKS port is");
			pending = address;
			return;
		}

		case Asked::Bootstrap:
			poll.reset();
			poll = std::make_unique<Samurai::Timer>(loop, this, std::chrono::milliseconds(1000), false);
			for (const std::string& line : got)
				if (line.rfind("status/bootstrap-phase=", 0) == 0) bootstrap(line.substr(23));
			if (now == State::Starting)
			{
				now = State::Connecting;
				tell();
			}
			return;
	}
}

void QuickDC::TorProcess::bootstrap(const std::string& line)
{
	/* [STATUS_CLIENT ]NOTICE BOOTSTRAP PROGRESS=50 TAG=... SUMMARY="..." */
	if (line.find(" BOOTSTRAP ") == std::string::npos) return;

	const std::string progress = TorControl::field(line, "PROGRESS");
	if (progress.empty()) return;
	const int was = percent;
	const State before = now;
	percent = std::atoi(progress.c_str());
	phase = TorControl::field(line, "SUMMARY");

	if (percent >= 100 && !pending.empty())
	{
		socksAt = pending;
		now = State::Ready;
		QDBG("Tor is connected; SOCKS at %s", socksAt.c_str());
	}
	else if (now != State::Ready) now = State::Connecting;

	if (percent != was || now != before) tell();
}
