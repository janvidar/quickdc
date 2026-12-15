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
 * status 1 at once; "drop" closes the control connection once bootstrapped.
 * Its process ID is written to fake.pid beside the data directory.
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
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

bool done = false;
int status = 0;

/* A torrc value, unquoted the simple way: the paths torprocess.cpp writes have no escapes on POSIX. */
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
				return send("250-PROTOCOLINFO 1\r\n250-AUTH METHODS=COOKIE,SAFECOOKIE COOKIEFILE=\"" + shared.cookieFile
					+ "\"\r\n250-VERSION Tor=\"0.4.9.18\"\r\n250 OK\r\n");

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
				send("650 STATUS_CLIENT NOTICE BOOTSTRAP PROGRESS=100 TAG=done SUMMARY=\"Done\"\r\n");
				if (shared.drop) later = std::make_unique<Samurai::Timer>(loop, this, std::chrono::milliseconds(200), true);
				return;
			}
			if (line.compare(0, 10, "ADD_ONION ") == 0)
			{
				std::string reply = "250-ServiceID=abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz2345\r\n";
				if (line.find("NEW:ED25519-V3") != std::string::npos) reply += "250-PrivateKey=ED25519-V3:FAKETOR\r\n";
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
	Listener socks(loop);
	if (!socks.listen()) return 4;
	Session::Shared shared;
	shared.cookie = cookie;
	shared.cookieFile = cookieFile;
	shared.socks = socks.port();
	shared.drop = how == "drop";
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
