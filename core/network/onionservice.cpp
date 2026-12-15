/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/onionservice.h"

#include "debug/dbg.h"

#include <samurai/eventloop.h>
#include <samurai/io/file.h>
#include <samurai/io/net/proxy.h>
#include <samurai/io/net/socket.h>

#include <cstdlib>

namespace {

/* host:port, [v6]:port; false where it is not one. */
bool split(const std::string& text, std::string& host, uint16_t& port)
{
	const size_t colon = text.rfind(':');
	if (colon == std::string::npos || colon == 0 || colon + 1 == text.size()) return false;
	host = text.substr(0, colon);
	if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
	char* end = nullptr;
	const long number = std::strtol(text.c_str() + colon + 1, &end, 10);
	if (*end || number < 1 || number > 65535) return false;
	port = static_cast<uint16_t>(number);
	return true;
}

/* The value of KEY=... in a reply line, a QuotedString unquoted; empty where there is none. */
std::string field(const std::string& line, const std::string& key)
{
	size_t at = 0;
	while ((at = line.find(key + "=", at)) != std::string::npos)
	{
		if (at == 0 || line[at - 1] == ' ' || line[at - 1] == '-') break;
		at += key.size();
	}
	if (at == std::string::npos) return std::string();

	size_t from = at + key.size() + 1;
	std::string out;
	if (from < line.size() && line[from] == '"')
	{
		for (size_t n = from + 1; n < line.size() && line[n] != '"'; n++)
		{
			if (line[n] == '\\' && n + 1 < line.size()) n++;
			out += line[n];
		}
		return out;
	}
	const size_t end = line.find(' ', from);
	return line.substr(from, end == std::string::npos ? std::string::npos : end - from);
}

bool listed(const std::string& methods, const char* method)
{
	size_t from = 0;
	while (from <= methods.size())
	{
		const size_t comma = methods.find(',', from);
		if (methods.substr(from, comma == std::string::npos ? std::string::npos : comma - from) == method) return true;
		if (comma == std::string::npos) break;
		from = comma + 1;
	}
	return false;
}

std::string controlString(const std::string& text)
{
	std::string out = "\"";
	for (const char c : text)
	{
		if (c == '"' || c == '\\') out += '\\';
		out += c;
	}
	return out + "\"";
}

}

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
	if (!split(want.control, where, port))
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
		return send("AUTHENTICATE " + controlString(want.password));

	if (listed(methods, "COOKIE") && !cookie.empty())
	{
		Samurai::IO::File file(cookie);
		char raw[64];
		const ssize_t read = file.open(Samurai::IO::File::Mode::Read) ? file.read(raw, sizeof(raw)) : -1;
		if (read != 32)
			return fail("Tor's cookie file " + cookie + " could not be read; the user running QuickDC "
			            "has to be allowed to read it (on Debian, be in the debian-tor group)");

		static const char hex[] = "0123456789ABCDEF";
		std::string line = "AUTHENTICATE ";
		for (ssize_t n = 0; n < read; n++)
		{
			line += hex[static_cast<uint8_t>(raw[n]) >> 4];
			line += hex[static_cast<uint8_t>(raw[n]) & 0x0F];
		}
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
