#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>
#include <cassert>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
/* The harness calls the parsers beneath the socket. */
#define private public
#define protected public
#include "quickdc.h"
#include "api/core.h"
#include "api/hub.h"
#include "config/preferences.h"
#include "network/connectionmanager.h"
#include "network/hubmanager.h"
#include "network/downloadqueue.h"
#include "network/securitymanager.h"
#include "network/user.h"
#include "network/usermanager.h"
#include <samurai/io/file.h>
#include <samurai/io/buffer.h>
#include <samurai/io/net/url.h>
#include <samurai/io/net/socket.h>
#include <samurai/io/net/socketbase.h>
#include <samurai/io/net/socketaddress.h>
#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/socketmonitor.h>
#include <samurai/timer.h>
#include <samurai/messagehandler.h>

class Quiet : public QuickDC::HubListener
{
	public:
		void EventNetStatus(enum StatusNetwork) override { }
		void EventHubStatus(enum StatusHub) override { }
		void EventSystemError(const char*) override { }
		void EventChat(const QuickDC::User*, const char*, bool, bool, uint64_t) override { }
		void EventPrivateChat(const QuickDC::User*, const QuickDC::User*, const char*, const char*, bool, bool, uint64_t) override { }
		void EventHubMessage(const char*, const char*, bool, bool, uint64_t) override { }
		void EventUserJoin(const char*) override { }
		void EventUserLeave(const QuickDC::User*, const char*, bool) override { }
		void EventUsersCleanup() override { }
		void EventUserUpdate(const QuickDC::User*) override { }
		void EventSearchResult(void*) override { }
		void EventHubName(const char*) override { }
		void EventHubRedirect(const char*, uint16_t, const char*, QuickDC::RedirectRefusal) override { }
		void EventHubAutenticate() override { }
		bool EventClientConnect(const char*, uint16_t, const QuickDC::User*) override { return false; }
		bool EventClientConnect(const QuickDC::User*) override { return false; }
};

/* A directory of this process's own; fuzz.sh points TMPDIR at one it empties. */
inline std::string scratch(const char* what)
{
	const auto dir = std::filesystem::temp_directory_path() / (std::string(what) + "." + std::to_string(getpid()));
	std::filesystem::create_directories(dir);
	return dir.string();
}

inline QuickDC::Core* theCore()
{
	static QuickDC::Core* core = [] {
		const std::string dir = scratch("home");
		return new QuickDC::Core(dir + "/config.conf", dir + "/session.conf", dir + "/queue.xml");
	}();
	return core;
}

/* A connected pair; one end becomes a samurai socket, the other is drained by hand. */
struct Pair
{
	int fds[2] = { -1, -1 };
	std::shared_ptr<Samurai::IO::Net::Socket> sock;
	Pair()
	{
		if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fds)) abort();
		Samurai::IO::Net::InetSocketAddress addr("127.0.0.1", 1234, Samurai::IO::Net::InetAddress::Version::IPv4);
		sock = Samurai::IO::Net::Socket::create(theCore()->loop(), fds[0], addr);
	}
	~Pair() { sock.reset(); ::close(fds[1]); }
	void drain()
	{
		char buf[65536];
		while (::read(fds[1], buf, sizeof buf) > 0) { }
	}
};

/* A copy of exactly that size, so that a read past the end is seen. */
struct Exact
{
	std::unique_ptr<char[]> bytes;
	size_t size;
	Exact(const uint8_t* d, size_t n) : bytes(new char[n ? n : 1]), size(n) { memcpy(bytes.get(), d, n); }
	std::string_view text() const { return { bytes.get(), size }; }
};

/* What follows the first byte, a line at a time, for as long as say() wants more. */
template <typename Say> void eachLine(const uint8_t* d, size_t n, Say say)
{
	std::string_view in(reinterpret_cast<const char*>(d) + 1, n - 1);
	while (!in.empty())
	{
		const size_t end = std::min(in.find('\n'), in.size());
		const std::string line(in.substr(0, end));
		in.remove_prefix(std::min(end + 1, in.size()));
		if (!line.empty() && !say(line)) break;
	}
}
