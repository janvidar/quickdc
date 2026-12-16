/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_TEST_FAKETOR_H
#define HAVE_QUICKDC_TEST_FAKETOR_H

/*
 * Tor, as far as a test needs it: a SOCKS5 port that writes down what it was
 * asked for and then plays the far end of each connection, and a control port
 * that makes onion services. Shared by tor.tcc and onionservice.tcc.
 */

#include <samurai/eventloop.h>
#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/serversocket.h>
#include <samurai/io/net/socket.h>
#include <samurai/io/net/socketaddress.h>
#include <samurai/io/net/socketmonitor.h>
#include <samurai/timer.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace FakeTor {

template<typename Turn, typename Fn>
bool pump(Turn turn, Fn done, int timeout_ms = 5000)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (!done())
	{
		if (std::chrono::steady_clock::now() > deadline) return done();
		turn();
	}
	return true;
}

inline std::string drain(Samurai::IO::Net::Socket& socket)
{
	std::string out;
	for (;;)
	{
		char chunk[4096];
		size_t got = 0;
		std::error_code ec;
		if (socket.read(chunk, sizeof(chunk), got, ec) != Samurai::IO::ReadResult::Ok || !got) break;
		out.append(chunk, got);
	}
	return out;
}

/* SOCKS5 with username and password (RFC 1928, 1929), CONNECT only, as Tor speaks it. */
class Socks : public Samurai::IO::Net::ServerSocketEventHandler
{
	public:
		/* One connection: what it asked for, and what came through once the tunnel was up. */
		class Stream : public Samurai::IO::Net::SocketEventHandler
		{
			public:
				std::string host;
				uint16_t port = 0;
				std::string user;
				std::string tunnelled;
				bool up = false;
				bool closed = false;

				void send(const std::string& bytes) { if (socket) socket->write(bytes.data(), bytes.size()); }

				/* Lines the far end was sent, taken off the front; false where none is whole yet. */
				bool nextLine(std::string& line)
				{
					const size_t end = tunnelled.find('\n');
					if (end == std::string::npos) return false;
					line = tunnelled.substr(0, end);
					tunnelled.erase(0, end + 1);
					return true;
				}

				void EventDisconnected(const Samurai::IO::Net::Socket*) override { closed = true; }
				void EventDataAvailable(const Samurai::IO::Net::Socket*) override
				{
					buffer += drain(*socket);
					while (step()) { }
				}

				std::shared_ptr<Samurai::IO::Net::Socket> socket;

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
							return true;
						}
						case State::Login:
						{
							if (buffer.size() < 2 || buffer.size() < 3u + byte(1)) return false;
							const size_t ulen = byte(1);
							const size_t plen = byte(2 + ulen);
							if (buffer.size() < 3 + ulen + plen) return false;
							user = buffer.substr(2, ulen);
							buffer.erase(0, 3 + ulen + plen);
							send(std::string("\x01\x00", 2));
							state = State::Request;
							return true;
						}
						case State::Request:
						{
							if (buffer.size() < 5) return false;
							size_t length = 0;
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
							port = static_cast<uint16_t>(byte(length - 2) << 8 | byte(length - 1));
							buffer.erase(0, length);
							send(std::string("\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10));
							state = State::Tunnel;
							up = true;
							return true;
						}
						case State::Tunnel:
							tunnelled += buffer;
							buffer.clear();
							return false;
					}
					return false;
				}

				State state = State::Greeting;
				std::string buffer;
		};

		explicit Socks(Samurai::EventLoop& loop) : loop(loop) { }

		bool listen()
		{
			Samurai::IO::Net::InetSocketAddress at(Samurai::IO::Net::InetAddress("127.0.0.1"), 0);
			server = Samurai::IO::Net::ServerSocket::create(loop, this, at);
			return server && server->listen();
		}

		uint16_t port() const { return server ? server->getLocalPort() : 0; }
		std::string address() const { return "127.0.0.1:" + std::to_string(port()); }

		std::vector<std::unique_ptr<Stream>> streams;
		size_t accepted() const { return streams.size(); }

		/* The first stream that asked for 'host', once its tunnel is up; null before. */
		Stream* to(const std::string& host)
		{
			for (auto& stream : streams) if (stream->up && stream->host == host) return stream.get();
			return nullptr;
		}

		void EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char*) override { }
		void EventAcceptSocket(const Samurai::IO::Net::ServerSocket*,
			std::shared_ptr<Samurai::IO::Net::Socket> socket) override
		{
			auto stream = std::make_unique<Stream>();
			stream->socket = socket;
			socket->setEventHandler(stream.get());
			streams.push_back(std::move(stream));
		}

	private:
		Samurai::EventLoop& loop;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> server;
};

/* A listening socket that only counts who connected, for what must not be dialled directly. */
class Counter : public Samurai::IO::Net::ServerSocketEventHandler, public Samurai::IO::Net::SocketEventHandler
{
	public:
		explicit Counter(Samurai::EventLoop& loop) : loop(loop) { }

		/* On ::1 too where there is one, at the same port: "localhost" is either, by the machine. */
		bool listen()
		{
			Samurai::IO::Net::InetSocketAddress at(Samurai::IO::Net::InetAddress("127.0.0.1"), 0);
			server = Samurai::IO::Net::ServerSocket::create(loop, this, at);
			if (!server || !server->listen()) return false;
			Samurai::IO::Net::InetSocketAddress at6(Samurai::IO::Net::InetAddress("::1"), server->getLocalPort());
			server6 = Samurai::IO::Net::ServerSocket::create(loop, this, at6);
			if (server6 && !server6->listen()) server6.reset();
			return true;
		}

		uint16_t port() const { return server ? server->getLocalPort() : 0; }

		size_t accepted = 0;
		size_t closed = 0;

		void EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char*) override { }
		void EventAcceptSocket(const Samurai::IO::Net::ServerSocket*,
			std::shared_ptr<Samurai::IO::Net::Socket> socket) override
		{
			peers.push_back(socket);
			socket->setEventHandler(this);
			accepted++;
		}
		void EventDisconnected(const Samurai::IO::Net::Socket*) override { closed++; }
		void EventDataAvailable(const Samurai::IO::Net::Socket* from) override
		{
			for (auto& peer : peers) if (peer.get() == from) drain(*peer);
		}

	private:
		Samurai::EventLoop& loop;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> server;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> server6;
		std::vector<std::shared_ptr<Samurai::IO::Net::Socket>> peers;
};

/* A v3 onion address's 56 characters, the same in every test. */
inline const char* service() { return "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz2345"; }

/* Tor's control port, as far as PROTOCOLINFO, AUTHENTICATE and ADD_ONION go. */
class Control :
	public Samurai::IO::Net::ServerSocketEventHandler,
	public Samurai::IO::Net::SocketEventHandler
{
	public:
		explicit Control(Samurai::EventLoop& loop) : loop(loop) { }

		bool listen()
		{
			Samurai::IO::Net::InetSocketAddress at(Samurai::IO::Net::InetAddress("127.0.0.1"), 0);
			server = Samurai::IO::Net::ServerSocket::create(loop, this, at);
			return server && server->listen();
		}

		std::string address() const { return "127.0.0.1:" + std::to_string(server->getLocalPort()); }

		/* What AUTH says, as PROTOCOLINFO's reply has it. */
		std::string auth = "METHODS=NULL";
		/* The AUTHENTICATE line taken; anything else is refused. Empty takes any. */
		std::string accept;
		std::vector<std::string> told;
		size_t accepted = 0;

		void hangUp() { if (peer) peer->disconnect(); peer.reset(); }

		void EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char*) override { }
		void EventAcceptSocket(const Samurai::IO::Net::ServerSocket*,
			std::shared_ptr<Samurai::IO::Net::Socket> socket) override
		{
			peer = socket;
			peer->setEventHandler(this);
			buffer.clear();
			accepted++;
		}

		void EventDataAvailable(const Samurai::IO::Net::Socket* from) override
		{
			if (!peer || from != peer.get()) return;
			buffer += drain(*peer);

			size_t end;
			while ((end = buffer.find("\r\n")) != std::string::npos)
			{
				const std::string line = buffer.substr(0, end);
				buffer.erase(0, end + 2);
				told.push_back(line);
				answer(line);
			}
		}

	private:
		void send(const std::string& text) { if (peer) peer->write(text.data(), text.size()); }

		void answer(const std::string& line)
		{
			if (line == "PROTOCOLINFO 1")
				return send("250-PROTOCOLINFO 1\r\n250-AUTH " + auth + "\r\n250-VERSION Tor=\"0.4.8.13\"\r\n250 OK\r\n");

			if (line.compare(0, 12, "AUTHENTICATE") == 0)
			{
				if (!accept.empty() && line != accept) return send("515 Authentication failed: Password did not match\r\n");
				return send("250 OK\r\n");
			}

			if (line.compare(0, 10, "ADD_ONION ") == 0)
			{
				std::string reply = std::string("250-ServiceID=") + service() + "\r\n";
				if (line.find("NEW:ED25519-V3") != std::string::npos) reply += "250-PrivateKey=ED25519-V3:MADEBYTOR\r\n";
				return send(reply + "250 OK\r\n");
			}

			send("510 Unrecognized command\r\n");
		}

		Samurai::EventLoop& loop;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> server;
		std::shared_ptr<Samurai::IO::Net::Socket> peer;
		std::string buffer;
};

}

#endif // HAVE_QUICKDC_TEST_FAKETOR_H
