/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * A stand-in for the tor executable, for torprocess.tcc: started the way
 * network/torprocess.cpp starts Tor, it reads the torrc it is given, opens a SOCKS
 * and a control port, writes where the control port is and a cookie, and answers
 * on it as Tor does - authentication by cookie, TAKEOWNERSHIP, the GETINFOs asked,
 * bootstrap events, PROTOCOLINFO and ADD_ONION - and exits when its owner closes
 * the connection, as a Tor that was taken ownership of does.
 *
 * FAKETOR_MODE in the environment says how to misbehave: "exit" exits with
 * status 1 at once; "drop" closes the control connection once bootstrapped;
 * "stuck" gets half way and no further.
 * Its process ID is written to fake.pid beside the data directory.
 *
 * Its SOCKS port carries connections on POSIX, for the net tests' sealed Tor-mode
 * client (cli/tests/net/run.sh): to FAKETOR_UPSTREAM, a SOCKS5 host:port, where
 * that is set, and otherwise straight to where each asks. "faketor --exit
 * HOST:PORT" is that SOCKS port alone, as the exit those clients go out through,
 * printing what each connection asked for.
 *
 * With an upstream, the onion services ADD_ONION makes are reachable through the
 * exit: each is offered to it over a connection that says "SERVE <id>" and stays
 * open, the exit says "OPEN <ticket> <port>" on it for each connection asked for,
 * and one is opened back to it that says "ACCEPT <ticket>" and is spliced to the
 * service's target. Each then has a key and an address of its own per process.
 */

#include <samurai/eventloop.h>
#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/serversocket.h>
#include <samurai/io/net/socket.h>
#include <samurai/io/net/socketaddress.h>
#include <samurai/io/net/socketmonitor.h>
#include <samurai/os.h>
#include <samurai/timer.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#endif

namespace {

bool done = false;
int status = 0;

/* A torrc value, unquoted the simple way: a backslash takes the next character as it is. */
std::string unquote(std::string text)
{
	if (text.size() >= 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
	std::string out;
	for (size_t n = 0; n < text.size(); n++)
	{
		if (text[n] == '\\' && n + 1 < text.size()) n++;
		out += text[n];
	}
	return out;
}

/* A QuotedString as Tor's replies have one: on Windows, every backslash of a path escaped. */
std::string quote(const std::string& text)
{
	std::string out = "\"";
	for (const char c : text)
	{
		if (c == '\\' || c == '"') out += '\\';
		out += c;
	}
	return out + "\"";
}

std::string hex(const std::string& bytes)
{
	static const char digits[] = "0123456789ABCDEF";
	std::string out;
	for (const char c : bytes)
	{
		out += digits[static_cast<uint8_t>(c) >> 4];
		out += digits[static_cast<uint8_t>(c) & 0x0F];
	}
	return out;
}

#if !defined(_WIN32)
/* A SOCKS5 server on blocking sockets, a thread per connection: test code, kept plain. */
namespace Socks {

std::mutex printing;

bool readAll(int fd, void* to, size_t size)
{
	auto* at = static_cast<uint8_t*>(to);
	while (size)
	{
		const ssize_t got = ::read(fd, at, size);
		if (got <= 0) return false;
		at += got;
		size -= static_cast<size_t>(got);
	}
	return true;
}

bool writeAll(int fd, const void* from, size_t size)
{
	const auto* at = static_cast<const uint8_t*>(from);
	while (size)
	{
		const ssize_t put = ::send(fd, at, size, MSG_NOSIGNAL);
		if (put <= 0) return false;
		at += put;
		size -= static_cast<size_t>(put);
	}
	return true;
}

bool split(const std::string& address, std::string& host, std::string& port)
{
	const size_t colon = address.rfind(':');
	if (colon == std::string::npos) return false;
	host = address.substr(0, colon);
	port = address.substr(colon + 1);
	if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
	return true;
}

int dial(const std::string& host, const std::string& port)
{
	addrinfo hints {};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* found = nullptr;
	if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0) return -1;
	int fd = -1;
	for (addrinfo* one = found; one && fd < 0; one = one->ai_next)
	{
		fd = ::socket(one->ai_family, one->ai_socktype, one->ai_protocol);
		if (fd >= 0 && ::connect(fd, one->ai_addr, one->ai_addrlen) != 0)
		{
			::close(fd);
			fd = -1;
		}
	}
	freeaddrinfo(found);
	return fd;
}

int listenOn(const std::string& host, const std::string& port)
{
	addrinfo hints {};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_PASSIVE | AI_NUMERICHOST;
	addrinfo* found = nullptr;
	if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0) return -1;
	int fd = ::socket(found->ai_family, found->ai_socktype, found->ai_protocol);
	const int on = 1;
	if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	if (fd >= 0 && (::bind(fd, found->ai_addr, found->ai_addrlen) != 0 || ::listen(fd, 64) != 0))
	{
		::close(fd);
		fd = -1;
	}
	freeaddrinfo(found);
	return fd;
}

uint16_t portOf(int fd)
{
	sockaddr_storage at {};
	socklen_t size = sizeof(at);
	getsockname(fd, reinterpret_cast<sockaddr*>(&at), &size);
	if (at.ss_family == AF_INET6) return ntohs(reinterpret_cast<sockaddr_in6*>(&at)->sin6_port);
	return ntohs(reinterpret_cast<sockaddr_in*>(&at)->sin_port);
}

/* The greeting and CONNECT as a client sends them; any username and password is taken, as Tor takes them. */
bool request(int fd, std::string& host, uint16_t& port)
{
	uint8_t head[2];
	if (!readAll(fd, head, 2) || head[0] != 5) return false;
	std::vector<uint8_t> methods(head[1]);
	if (!readAll(fd, methods.data(), methods.size())) return false;
	uint8_t method = 0xFF;
	for (uint8_t one : methods) if (one == 2 || (one == 0 && method == 0xFF)) method = one;
	const uint8_t chosen[2] = {5, method};
	if (!writeAll(fd, chosen, 2) || method == 0xFF) return false;
	if (method == 2)
	{
		uint8_t size[2];
		std::string skip(255, '\0');
		if (!readAll(fd, size, 2) || !readAll(fd, skip.data(), size[1]) || !readAll(fd, size, 1)
			|| !readAll(fd, skip.data(), size[0]))
			return false;
		const uint8_t ok[2] = {1, 0};
		if (!writeAll(fd, ok, 2)) return false;
	}

	uint8_t ask[4];
	if (!readAll(fd, ask, 4) || ask[0] != 5 || ask[1] != 1) return false;
	char text[INET6_ADDRSTRLEN] = "";
	if (ask[3] == 1)
	{
		uint8_t ip[4];
		if (!readAll(fd, ip, 4)) return false;
		host = inet_ntop(AF_INET, ip, text, sizeof(text));
	}
	else if (ask[3] == 4)
	{
		uint8_t ip[16];
		if (!readAll(fd, ip, 16)) return false;
		host = inet_ntop(AF_INET6, ip, text, sizeof(text));
	}
	else if (ask[3] == 3)
	{
		uint8_t size;
		if (!readAll(fd, &size, 1)) return false;
		host.assign(size, '\0');
		if (!readAll(fd, host.data(), size)) return false;
	}
	else return false;
	uint8_t at[2];
	if (!readAll(fd, at, 2)) return false;
	port = static_cast<uint16_t>(at[0] << 8 | at[1]);
	return true;
}

void reply(int fd, uint8_t code)
{
	const uint8_t answer[10] = {5, code, 0, 1, 0, 0, 0, 0, 0, 0};
	writeAll(fd, answer, sizeof(answer));
}

/* As a client of the upstream's SOCKS port, for host:port. */
bool through(int fd, const std::string& host, uint16_t port)
{
	const uint8_t hello[3] = {5, 1, 0};
	uint8_t answer[4];
	if (!writeAll(fd, hello, 3) || !readAll(fd, answer, 2) || answer[1] != 0) return false;
	std::string ask = {5, 1, 0, 3, static_cast<char>(host.size())};
	ask += host;
	ask += static_cast<char>(port >> 8);
	ask += static_cast<char>(port & 0xFF);
	if (!writeAll(fd, ask.data(), ask.size()) || !readAll(fd, answer, 4) || answer[1] != 0) return false;
	size_t rest = answer[3] == 1 ? 4 : answer[3] == 4 ? 16 : 0;
	if (answer[3] == 3)
	{
		uint8_t size;
		if (!readAll(fd, &size, 1)) return false;
		rest = size;
	}
	std::string skip(rest + 2, '\0');
	return readAll(fd, skip.data(), skip.size());
}

void splice(int a, int b)
{
	pollfd both[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
	char chunk[16384];
	for (;;)
	{
		if (poll(both, 2, -1) < 0) break;
		bool more = true;
		for (int n = 0; n < 2 && more; n++)
		{
			if (!(both[n].revents & (POLLIN | POLLHUP | POLLERR))) continue;
			const ssize_t got = ::read(both[n].fd, chunk, sizeof(chunk));
			more = got > 0 && writeAll(both[1 - n].fd, chunk, static_cast<size_t>(got));
		}
		if (!more) break;
	}
	::close(a);
	::close(b);
}

bool readLine(int fd, std::string& line)
{
	line.clear();
	char c;
	while (readAll(fd, &c, 1))
	{
		if (c == '\n') return true;
		line += c;
		if (line.size() > 512) return false;
	}
	return false;
}

void log(FILE* to, const std::string& text)
{
	if (!to) return;
	std::lock_guard<std::mutex> hold(printing);
	std::fprintf(to, "%s\n", text.c_str());
	std::fflush(to);
}

/* The exit's onion services: who serves each, and the connections opened back for them. */
struct Onions {
	std::mutex lock;
	std::condition_variable arrived;
	std::map<std::string, int> serving;
	std::map<unsigned, int> accepted;
	unsigned tickets = 0;
} onions;

/* At the exit: a connection to xxxx.onion:port, which its owner is asked to open. */
int reachOnion(const std::string& host, uint16_t port)
{
	const std::string id = host.substr(0, host.size() - 6);
	std::unique_lock<std::mutex> hold(onions.lock);
	const auto found = onions.serving.find(id);
	if (found == onions.serving.end()) return -1;

	const unsigned ticket = ++onions.tickets;
	const std::string ask = "OPEN " + std::to_string(ticket) + " " + std::to_string(port) + "\n";
	if (!writeAll(found->second, ask.data(), ask.size())) return -1;
	if (!onions.arrived.wait_for(hold, std::chrono::seconds(10), [&] { return onions.accepted.count(ticket) != 0; }))
		return -1;
	const int fd = onions.accepted[ticket];
	onions.accepted.erase(ticket);
	return fd;
}

/* At the exit: what an owner of onion services says, rather than a SOCKS request. */
void owner(int fd, FILE* to)
{
	std::string line;
	if (!readLine(fd, line))
	{
		::close(fd);
		return;
	}
	if (line.compare(0, 6, "SERVE ") == 0)
	{
		const std::string id = line.substr(6);
		{
			std::lock_guard<std::mutex> hold(onions.lock);
			onions.serving[id] = fd;
		}
		log(to, "serving " + id + ".onion");
		char skip[256];
		while (::read(fd, skip, sizeof(skip)) > 0) { }
		std::lock_guard<std::mutex> hold(onions.lock);
		if (onions.serving[id] == fd) onions.serving.erase(id);
		::close(fd);
		return;
	}
	if (line.compare(0, 7, "ACCEPT ") == 0)
	{
		std::lock_guard<std::mutex> hold(onions.lock);
		onions.accepted[static_cast<unsigned>(std::strtoul(line.c_str() + 7, nullptr, 10))] = fd;
		onions.arrived.notify_all();
		return;
	}
	::close(fd);
}

/* On a client: an onion service of ours, offered to the exit; 'ports' maps its ports to their targets. */
void offer(const std::string& upstream, const std::string& id, const std::map<unsigned, unsigned>& ports)
{
	std::thread([upstream, id, ports] {
		std::string host, port;
		if (!split(upstream, host, port)) return;
		const int fd = dial(host, port);
		if (fd < 0) return;
		const std::string hello = "SERVE " + id + "\n";
		std::string line;
		if (writeAll(fd, hello.data(), hello.size()))
			while (readLine(fd, line))
			{
				unsigned ticket = 0, asked = 0;
				if (std::sscanf(line.c_str(), "OPEN %u %u", &ticket, &asked) != 2) continue;
				std::thread([host, port, ports, ticket, asked] {
					const int back = dial(host, port);
					if (back < 0) return;
					const std::string accept = "ACCEPT " + std::to_string(ticket) + "\n";
					const auto target = ports.find(asked);
					const int local = target == ports.end() ? -1 : dial("127.0.0.1", std::to_string(target->second));
					if (local < 0 || !writeAll(back, accept.data(), accept.size()))
					{
						if (local >= 0) ::close(local);
						::close(back);
						return;
					}
					splice(back, local);
				}).detach();
			}
		::close(fd);
	}).detach();
}

void carry(int fd, std::string upstream, FILE* log)
{
	uint8_t first = 0;
	if (::recv(fd, &first, 1, MSG_PEEK) == 1 && first != 5)
	{
		owner(fd, log);
		return;
	}

	std::string host;
	uint16_t port = 0;
	if (!request(fd, host, port))
	{
		::close(fd);
		return;
	}

	int out = -1;
	const bool onion = host.size() > 6 && host.compare(host.size() - 6, 6, ".onion") == 0;
	if (onion && upstream.empty()) out = reachOnion(host, port);
	else if (upstream.empty()) out = dial(host, std::to_string(port));
	else
	{
		std::string upHost, upPort;
		if (split(upstream, upHost, upPort)) out = dial(upHost, upPort);
		if (out >= 0 && !through(out, host, port))
		{
			::close(out);
			out = -1;
		}
	}

	Socks::log(log, std::string(out >= 0 ? "connected " : "failed ") + host + ":" + std::to_string(port));
	if (out < 0)
	{
		reply(fd, 4);
		::close(fd);
		return;
	}
	reply(fd, 0);
	splice(fd, out);
}

void serve(int listener, std::string upstream, FILE* log)
{
	for (;;)
	{
		const int fd = ::accept(listener, nullptr, nullptr);
		if (fd < 0) continue;
		std::thread(carry, fd, upstream, log).detach();
	}
}

}
#endif

/* The address of a key: FAKETOR's is faketor.h's FakeTor::service(), any other one made from it. */
std::string serviceFor(const std::string& key)
{
	if (key == "FAKETOR") return "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz2345";
	static const char base32[] = "abcdefghijklmnopqrstuvwxyz234567";
	std::string service;
	uint64_t hash = 14695981039346656037ull;
	for (const char c : key) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ull;
	for (int n = 0; n < 56; n++)
	{
		hash = (hash ^ static_cast<uint64_t>(n)) * 1099511628211ull;
		service += base32[(hash >> 27) % 32];
	}
	return service;
}

/* ADD_ONION's Port=VIRTUAL,127.0.0.1:TARGET, each of them. */
std::map<unsigned, unsigned> targets(const std::string& line)
{
	std::map<unsigned, unsigned> out;
	for (size_t at = line.find("Port="); at != std::string::npos; at = line.find("Port=", at + 5))
	{
		const size_t comma = line.find(',', at);
		const size_t colon = line.find(':', comma == std::string::npos ? at : comma);
		if (comma == std::string::npos || colon == std::string::npos) continue;
		out[static_cast<unsigned>(std::strtoul(line.c_str() + at + 5, nullptr, 10))]
			= static_cast<unsigned>(std::strtoul(line.c_str() + colon + 1, nullptr, 10));
	}
	return out;
}

class Listener : public Samurai::IO::Net::ServerSocketEventHandler
{
	public:
		explicit Listener(Samurai::EventLoop& loop) : loop(loop) { }

		bool listen()
		{
			Samurai::IO::Net::InetSocketAddress at(Samurai::IO::Net::InetAddress("127.0.0.1"), 0);
			server = Samurai::IO::Net::ServerSocket::create(loop, this, at);
			return server && server->listen();
		}

		uint16_t port() const { return server->getLocalPort(); }

		void EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char*) override { }
		void EventAcceptSocket(const Samurai::IO::Net::ServerSocket*,
			std::shared_ptr<Samurai::IO::Net::Socket> socket) override
		{
			accepted(socket);
		}

		virtual void accepted(std::shared_ptr<Samurai::IO::Net::Socket>) { }

	protected:
		Samurai::EventLoop& loop;

	private:
		std::shared_ptr<Samurai::IO::Net::ServerSocket> server;
};

/* What one control connection has said and been given; Tor keeps these per connection. */
class Session : public Samurai::IO::Net::SocketEventHandler, public Samurai::TimerListener
{
	public:
		struct Shared {
			std::string cookie;
			std::string cookieFile;
			uint16_t socks = 0;
			bool drop = false;
			bool stuck = false;
			/* FAKETOR_UPSTREAM: where onion services are offered, and what makes their keys our own. */
			std::string upstream;
		};

		Session(Samurai::EventLoop& loop, const Shared& shared, std::shared_ptr<Samurai::IO::Net::Socket> socket)
			: loop(loop), shared(shared), peer(std::move(socket))
		{
			peer->setEventHandler(this);
		}

		void EventDisconnected(const Samurai::IO::Net::Socket*) override
		{
			if (owned) done = true;
			closed = true;
		}

		void EventDataAvailable(const Samurai::IO::Net::Socket*) override
		{
			for (;;)
			{
				char chunk[4096];
				size_t got = 0;
				std::error_code ec;
				if (closed || peer->read(chunk, sizeof(chunk), got, ec) != Samurai::IO::ReadResult::Ok || !got) break;
				buffer.append(chunk, got);
			}
			size_t end;
			while ((end = buffer.find("\r\n")) != std::string::npos)
			{
				const std::string line = buffer.substr(0, end);
				buffer.erase(0, end + 2);
				answer(line);
			}
		}

		using Samurai::IO::Net::SocketEventHandler::EventTimeout;
		void EventTimeout(Samurai::Timer*) override
		{
			later.reset();
			peer->disconnect();
			done = true;
		}

	private:
		void send(const std::string& text) { if (!closed) peer->write(text.data(), text.size()); }

		void answer(const std::string& line)
		{
			if (line == "PROTOCOLINFO 1")
				return send("250-PROTOCOLINFO 1\r\n250-AUTH METHODS=COOKIE,SAFECOOKIE COOKIEFILE=" + quote(shared.cookieFile)
					+ "\r\n250-VERSION Tor=\"0.4.9.18\"\r\n250 OK\r\n");

			if (line.compare(0, 13, "AUTHENTICATE ") == 0)
			{
				if (line.substr(13) != hex(shared.cookie)) return send("515 Authentication cookie did not match expected value.\r\n");
				authenticated = true;
				return send("250 OK\r\n");
			}
			if (!authenticated) return send("514 Authentication required.\r\n");

			if (line == "TAKEOWNERSHIP")
			{
				owned = true;
				return send("250 OK\r\n");
			}
			if (line == "GETINFO net/listeners/socks")
				return send("250-net/listeners/socks=\"127.0.0.1:" + std::to_string(shared.socks) + "\"\r\n250 OK\r\n");
			if (line == "SETEVENTS STATUS_CLIENT")
				return send("250 OK\r\n");
			if (line == "GETINFO status/bootstrap-phase")
			{
				send("250-status/bootstrap-phase=NOTICE BOOTSTRAP PROGRESS=0 TAG=starting SUMMARY=\"Starting\"\r\n250 OK\r\n");
				send("650 STATUS_CLIENT NOTICE BOOTSTRAP PROGRESS=50 TAG=loading_descriptors SUMMARY=\"Loading relay descriptors\"\r\n");
				if (shared.stuck) return;
				send("650 STATUS_CLIENT NOTICE BOOTSTRAP PROGRESS=100 TAG=done SUMMARY=\"Done\"\r\n");
				if (shared.drop) later = std::make_unique<Samurai::Timer>(loop, this, std::chrono::milliseconds(200), true);
				return;
			}
			/*
			 * A key of its own for each service made, FAKETOR then FAKETOR2..., and an address that goes
			 * with it. Sharing an exit, one per container, each has a PID namespace of its own and may well
			 * have the same PID as another: a random part keeps two hosts' services apart.
			 */
			if (line.compare(0, 10, "ADD_ONION ") == 0)
			{
				std::string key;
				if (line.find("NEW:ED25519-V3") != std::string::npos)
				{
					static int made = 0;
					made++;
					static const std::string host = [] {
						std::random_device random;
						return std::to_string(Samurai::OS::getProcessID()) + "r" + std::to_string(random()) + std::to_string(random());
					}();
					if (!shared.upstream.empty())
						key = "FAKETOR" + host + "x" + std::to_string(made);
					else key = made == 1 ? std::string("FAKETOR") : "FAKETOR" + std::to_string(made);
				}
				else
				{
					const size_t at = line.find("ED25519-V3:");
					if (at != std::string::npos) key = line.substr(at + 11, line.find(' ', at) - at - 11);
				}
				const std::string service = serviceFor(key);
#if !defined(_WIN32)
				if (!shared.upstream.empty()) Socks::offer(shared.upstream, service, targets(line));
#endif
				std::string reply = "250-ServiceID=" + service + "\r\n";
				if (line.find("NEW:ED25519-V3") != std::string::npos) reply += "250-PrivateKey=ED25519-V3:" + key + "\r\n";
				return send(reply + "250 OK\r\n");
			}
			send("510 Unrecognized command \"" + line + "\"\r\n");
		}

		Samurai::EventLoop& loop;
		const Shared& shared;
		std::shared_ptr<Samurai::IO::Net::Socket> peer;
		std::unique_ptr<Samurai::Timer> later;
		std::string buffer;
		bool authenticated = false;
		bool owned = false;
		bool closed = false;
};

class Control : public Listener
{
	public:
		Control(Samurai::EventLoop& loop, const Session::Shared& shared) : Listener(loop), shared(shared) { }

		void accepted(std::shared_ptr<Samurai::IO::Net::Socket> socket) override
		{
			sessions.push_back(std::make_unique<Session>(loop, shared, socket));
		}

	private:
		const Session::Shared& shared;
		std::vector<std::unique_ptr<Session>> sessions;
};

}

int main(int argc, char** argv)
{
	const char* mode = std::getenv("FAKETOR_MODE");
	const std::string how = mode ? mode : "";
	if (how == "exit") return 1;

#if !defined(_WIN32)
	if (argc == 3 && std::string(argv[1]) == "--exit")
	{
		std::string host, port;
		const int listener = Socks::split(argv[2], host, port) ? Socks::listenOn(host, port) : -1;
		if (listener < 0) return 4;
		std::printf("listening %s\n", argv[2]);
		std::fflush(stdout);
		Socks::serve(listener, "", stdout);
		return 0;
	}
#endif

	std::string torrc;
	for (int n = 1; n + 1 < argc; n++)
		if (std::string(argv[n]) == "-f") torrc = argv[n + 1];
	if (torrc.empty()) return 2;

	std::string data, controlFile, cookieFile;
	std::ifstream config(torrc);
	std::string line;
	while (std::getline(config, line))
	{
		const size_t space = line.find(' ');
		if (space == std::string::npos) continue;
		const std::string key = line.substr(0, space);
		const std::string value = unquote(line.substr(space + 1));
		if (key == "DataDirectory") data = value;
		else if (key == "ControlPortWriteToFile") controlFile = value;
		else if (key == "CookieAuthFile") cookieFile = value;
	}
	if (data.empty() || controlFile.empty() || cookieFile.empty()) return 3;

	std::ofstream(data + "/../fake.pid", std::ios::trunc) << Samurai::OS::getProcessID() << "\n";

	std::string cookie;
	for (int n = 0; n < 32; n++) cookie += static_cast<char>((n * 13 + 7) & 0xFF);
	std::ofstream(cookieFile, std::ios::binary | std::ios::trunc) << cookie;

	Samurai::EventLoop loop;
	Session::Shared shared;
	shared.cookie = cookie;
	shared.cookieFile = cookieFile;
#if defined(_WIN32)
	Listener socks(loop);
	if (!socks.listen()) return 4;
	shared.socks = socks.port();
#else
	const int socks = Socks::listenOn("127.0.0.1", "0");
	if (socks < 0) return 4;
	shared.socks = Socks::portOf(socks);
	const char* upstream = std::getenv("FAKETOR_UPSTREAM");
	shared.upstream = upstream ? upstream : "";
	FILE* log = std::fopen((data + "/../socks.log").c_str(), "a");
	std::thread(Socks::serve, socks, shared.upstream, log).detach();
#endif
	shared.drop = how == "drop";
	shared.stuck = how == "stuck";
	Control control(loop, shared);
	if (!control.listen()) return 4;

	/* Written whole and then moved into place, as Tor does, so a reader never sees half of it. */
	{
		std::ofstream(controlFile + ".tmp", std::ios::trunc) << "PORT=127.0.0.1:" << control.port() << "\n";
		std::rename((controlFile + ".tmp").c_str(), controlFile.c_str());
	}

	while (!done)
	{
		loop.monitor().wait(50);
		loop.timers().process();
	}
	return status;
}
