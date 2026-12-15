/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/onionservice.h"

#include "debug/dbg.h"
#include "network/torcontrol.h"

#include <samurai/eventloop.h>
#include <samurai/io/net/proxy.h>
#include <samurai/io/net/socket.h>

#include <cstdlib>

using QuickDC::TorControl::field;
using QuickDC::TorControl::listed;

QuickDC::OnionService::OnionService(Samurai::EventLoop& loop_, std::function<void()> changed_)
	: loop(loop_), changed(std::move(changed_))
{
}

QuickDC::OnionService::~OnionService()
{
	if (socket) socket->setEventHandler(nullptr);
}

void QuickDC::OnionService::start(const Wanted& wanted)
{
	if (on && wanted == want) return;

	/* A key Tor made since is the one to give back, unless the caller names another. */
	const std::string kept = want.key;
	want = wanted;
	if (want.key.empty() && on) want.key = kept;
	on = true;
	connect();
}

void QuickDC::OnionService::stop()
{
	if (!on) return;
	on = false;
	retry.reset();
	if (socket)
	{
		socket->setEventHandler(nullptr);
		socket->disconnect();
		socket.reset();
	}
	step = Step::Idle;
	const bool had = !host.empty() || !why.empty();
	host.clear();
	why.clear();
	if (had && changed) changed();
}

void QuickDC::OnionService::connect()
{
	retry.reset();
	if (socket)
	{
		socket->setEventHandler(nullptr);
		socket->disconnect();
	}
	buffer.clear();
	lines.clear();

	std::string where;
	uint16_t port = 0;
	if (!TorControl::splitAddress(want.control, where, port))
	{
		fail("the Tor control port in the settings is not a host:port");
		return;
	}

	socket = Samurai::IO::Net::Socket::create(loop, this, where, port);
	if (!socket)
	{
		fail("Tor's control port could not be dialled");
		return;
	}

	/* Tor's own port, on this machine or the one named: never by way of a proxy. */
	socket->setProxy(Samurai::IO::Net::ProxySettings());
	step = Step::Asking;
	socket->connect();
}

void QuickDC::OnionService::fail(const std::string& reason)
{
	QERR("Onion service: %s", reason.c_str());
	step = Step::Idle;
	if (socket) socket->disconnect();

	const bool news = !host.empty() || why != reason;
	host.clear();
	why = reason;

	if (on) retry = std::make_unique<Samurai::Timer>(loop, this, static_cast<time_t>(QUICKDC_ONION_RETRY_SECONDS), true);
	if (news && changed) changed();
}

void QuickDC::OnionService::send(const std::string& line)
{
	const std::string out = line + "\r\n";
	if (socket) socket->write(out.data(), out.size());
}

void QuickDC::OnionService::EventConnected(const Samurai::IO::Net::Socket*)
{
	send("PROTOCOLINFO 1");
}

/* Each of these after a failure already reported would only say it again, less well. */
void QuickDC::OnionService::EventDisconnected(const Samurai::IO::Net::Socket*)
{
	if (step == Step::Idle) return;
	fail(step == Step::Up ? "Tor's control port closed the connection" : "Tor's control port hung up before the service was made");
}

void QuickDC::OnionService::EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError, const char* message)
{
	if (step == Step::Idle) return;
	fail(std::string("Tor's control port could not be reached: ") + (message ? message : "no reason given"));
}

void QuickDC::OnionService::EventTimeout(const Samurai::IO::Net::Socket*)
{
	if (step == Step::Idle) return;
	fail("Tor's control port did not answer");
}

void QuickDC::OnionService::EventTimeout(Samurai::Timer*)
{
	if (on) connect();
}

void QuickDC::OnionService::EventDataAvailable(const Samurai::IO::Net::Socket*)
{
	for (;;)
	{
		char chunk[4096];
		size_t got = 0;
		std::error_code ec;
		if (socket->read(chunk, sizeof(chunk), got, ec) != Samurai::IO::ReadResult::Ok || !got) break;
		buffer.append(chunk, got);
	}

	/* A reply is lines of "NNN-" and "NNN+" ended by one of "NNN "; data blocks are not asked for. */
	size_t end;
	while ((end = buffer.find("\r\n")) != std::string::npos)
	{
		std::string line = buffer.substr(0, end);
		buffer.erase(0, end + 2);
		if (line.size() < 4)
		{
			fail("Tor's control port said something that is not a reply");
			return;
		}

		lines.push_back(line.substr(4));
		if (line[3] != ' ') continue;

		const int code = std::atoi(line.substr(0, 3).c_str());
		std::vector<std::string> whole;
		whole.swap(lines);
		reply(code, whole);
		if (step == Step::Idle) return;
	}
}

void QuickDC::OnionService::reply(int code, const std::vector<std::string>& got)
{
	const std::string said = got.empty() ? std::string() : got.back();

	switch (step)
	{
		case Step::Asking:
			if (code != 250) return fail("Tor's control port refused PROTOCOLINFO: " + said);
			return authenticate(got);

		case Step::Authenticating:
			if (code != 250) return fail("Tor's control port did not accept us: " + said);
			return add();

		case Step::Adding:
		{
			if (code != 250) return fail("Tor did not make the onion service: " + said);

			std::string id;
			std::string key;
			for (const std::string& line : got)
			{
				if (line.compare(0, 10, "ServiceID=") == 0) id = line.substr(10);
				if (line.compare(0, 11, "PrivateKey=") == 0) key = line.substr(11);
			}
			if (id.empty()) return fail("Tor made an onion service and did not say its address");

			step = Step::Up;
			host = id + ".onion";
			why.clear();
			if (!key.empty()) want.key = key;
			QDBG("Onion service up at %s:%d", host.c_str(), static_cast<int>(want.port));
			if (changed) changed();
			return;
		}

		case Step::Up:
		case Step::Idle:
			/* Asynchronous events are not asked for, so nothing else arrives unbidden. */
			return;
	}
}

void QuickDC::OnionService::authenticate(const std::vector<std::string>& got)
{
	std::string methods;
	std::string cookie;
	for (const std::string& line : got)
	{
		if (line.compare(0, 5, "AUTH ") != 0) continue;
		methods = field(line, "METHODS");
		cookie = field(line, "COOKIEFILE");
	}

	step = Step::Authenticating;

	if (listed(methods, "NULL")) return send("AUTHENTICATE");

	if (!want.password.empty() && listed(methods, "HASHEDPASSWORD"))
		return send("AUTHENTICATE " + TorControl::quoted(want.password));

	if (listed(methods, "COOKIE") && !cookie.empty())
	{
		std::string why;
		const std::string line = TorControl::cookieLine(cookie, why);
		if (line.empty())
			return fail(why + "; the user running QuickDC has to be allowed to read it "
			            "(on Debian, be in the debian-tor group)");
		return send(line);
	}

	if (listed(methods, "HASHEDPASSWORD"))
		return fail("Tor's control port wants a password, and none is set");

	fail("Tor's control port offers no way in that QuickDC can use (" + methods + ")");
}

void QuickDC::OnionService::add()
{
	step = Step::Adding;
	const std::string key = want.key.empty() ? std::string("NEW:ED25519-V3") : want.key;
	send("ADD_ONION " + key + " Port=" + std::to_string(want.port) + ",127.0.0.1:" + std::to_string(want.target));
}
