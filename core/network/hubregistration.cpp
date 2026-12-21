/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "quickdc.h"
#include "network/hubregistration.h"

#include <samurai/io/net/http/response.h>

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

namespace {

namespace HTTP = Samurai::IO::Net::HTTP;

std::string escaped(std::string_view text)
{
	std::string out;
	out.reserve(text.size());
	for (const char c : text)
	{
		if (c == '\\') out += "\\\\";
		else if (c == ' ') out += "\\s";
		else if (c == '\n') out += "\\n";
		else if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f) out += c;
	}
	return out;
}

std::string trimmed(std::string_view text)
{
	while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
	while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
	return std::string(text);
}

bool startsWith(std::string_view text, std::string_view prefix)
{
	if (text.size() < prefix.size()) return false;
	for (size_t n = 0; n < prefix.size(); n++)
		if (std::tolower(static_cast<unsigned char>(text[n])) != prefix[n]) return false;
	return true;
}

/*
 * "host", "host:port", "[v6]" or "[v6]:port" into its parts, the brackets kept on
 * an IPv6 literal - which is how it goes back into a URL. Anything after a '/' is
 * dropped: HH is an address, and a path the person typed is not part of one.
 */
bool split(std::string_view hostport, std::string& host, uint16_t& port)
{
	hostport = hostport.substr(0, hostport.find_first_of("/?#"));
	port = 0;

	std::string_view name;
	std::string_view number;
	if (!hostport.empty() && hostport.front() == '[')
	{
		const size_t close = hostport.find(']');
		if (close == std::string_view::npos) return false;
		name = hostport.substr(0, close + 1);
		std::string_view rest = hostport.substr(close + 1);
		if (!rest.empty())
		{
			if (rest.front() != ':') return false;
			number = rest.substr(1);
		}
		if (name.size() < 3) return false;
		for (const char c : name.substr(1, name.size() - 2))
			if (!std::isxdigit(static_cast<unsigned char>(c)) && c != ':' && c != '.') return false;
	}
	else
	{
		const size_t colon = hostport.rfind(':');
		name = hostport.substr(0, colon);
		if (colon != std::string_view::npos) number = hostport.substr(colon + 1);
		if (name.empty() || name.size() > 253) return false;
		for (const char c : name)
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.') return false;
		if (name.front() == '.' || name.front() == '-') return false;
	}

	if (!number.empty() || hostport.back() == ':')
	{
		if (number.empty() || number.size() > 5) return false;
		unsigned value = 0;
		for (const char c : number)
		{
			if (!std::isdigit(static_cast<unsigned char>(c))) return false;
			value = value * 10 + static_cast<unsigned>(c - '0');
		}
		if (value == 0 || value > 65535) return false;
		port = static_cast<uint16_t>(value);
	}

	host = std::string(name);
	return true;
}

bool loopback(const std::string& host)
{
	return host == "localhost" || host == "[::1]" || host.rfind("127.", 0) == 0;
}

}

QuickDC::HubListing::Address QuickDC::HubListing::address(const std::string& configured_,
                                                         const std::string& measured, bool reached,
                                                         uint16_t port, const std::string& keyprint)
{
	const std::string configured = trimmed(configured_);
	std::string host;
	uint16_t given = 0;
	bool tls = !keyprint.empty();

	if (!configured.empty())
	{
		std::string_view rest = configured;
		if (startsWith(rest, "adcs://")) rest.remove_prefix(7);
		else if (startsWith(rest, "adc://")) { rest.remove_prefix(6); tls = false; }
		else if (rest.find("://") != std::string_view::npos)
			return {std::string(), "the public address is not one a hub is reached at: give a host name or address, "
			                       "with a port if it is not the one the hub listens on"};

		if (!split(rest, host, given))
			return {std::string(), "the public address is not a host name or address"};
	}
	else if (reached && !measured.empty())
	{
		host = measured.find(':') != std::string::npos ? "[" + measured + "]" : measured;
	}
	else
	{
		return {std::string(), "the hub's public address is not known: give it, or let the reachability check "
		                       "find the port reachable from outside"};
	}

	if (!given) given = port;
	if (!given) return {std::string(), "nothing is listening for the hub"};

	std::string url = (tls ? "adcs://" : "adc://") + host + ":" + std::to_string(given);
	if (tls) url += "/?kp=" + keyprint;
	return {url, std::string()};
}

std::string QuickDC::HubListing::body(const std::string& name, const std::string& description,
                                      const std::string& address)
{
	std::string line = "IINF CT32 NI" + escaped(name);
	if (!description.empty()) line += " DE" + escaped(description);
	line += " HH" + escaped(address);
	line += " AP" + escaped(PRODUCT);
	line += " VE" + escaped(VERSION);
	return line;
}

std::string QuickDC::HubListing::server(const std::string& configured_, std::string& why)
{
	const std::string configured = trimmed(configured_);
	why.clear();

	std::string_view rest = configured;
	bool tls = true;
	if (startsWith(rest, "https://")) rest.remove_prefix(8);
	else if (startsWith(rest, "http://")) { rest.remove_prefix(7); tls = false; }
	else
	{
		why = "the hub list's address is not an https:// address";
		return std::string();
	}

	const size_t slash = rest.find('/');
	std::string host;
	uint16_t port = 0;
	if (!split(rest.substr(0, slash), host, port))
	{
		why = "the hub list's address names no host";
		return std::string();
	}

	/*
	 * The registration says where the hub is, and who runs it can be read off it:
	 * not something to send in the clear. A hub list on this machine is the one
	 * exception, since nothing between the two can read it.
	 */
	if (!tls && !loopback(host))
	{
		why = "the hub list's address is plain http://; only https:// is used, so that where the hub is "
		      "is not sent in the clear";
		return std::string();
	}

	std::string path = slash == std::string_view::npos ? std::string() : std::string(rest.substr(slash));
	if (path.empty() || path == "/") path = "/register";

	return std::string(tls ? "https://" : "http://") + host + (port ? ":" + std::to_string(port) : std::string())
		+ path;
}

const char* QuickDC::HubListing::name(State state)
{
	switch (state)
	{
		case State::Off:         return "off";
		case State::Waiting:     return "waiting";
		case State::Registering: return "registering";
		case State::Accepted:    return "accepted";
		case State::Refused:     return "refused";
		case State::Failed:      return "failed";
	}
	return "off";
}

namespace {

HTTP::Client::Options options()
{
	HTTP::Client::Options options;
	options.timeout = std::chrono::seconds(30);
	options.userAgent = PRODUCT "/" VERSION;
	options.limits.maxBody = 4096;
	return options;
}

}

QuickDC::HubListing::Client::Client(Samurai::EventLoop& loop, std::function<void()> changed_)
	: http(loop, this, options())
	, changed(std::move(changed_))
{
}

QuickDC::HubListing::Client::~Client()
{
	http.abort();
}

void QuickDC::HubListing::Client::set(State state, const std::string& address, const std::string& message)
{
	if (state == current && address == listed && message == said) return;
	current = state;
	listed = address;
	said = message;
	if (changed) changed();
}

void QuickDC::HubListing::Client::reconcile(const Wanted& wanted, uint64_t now)
{
	if (!wanted.on)
	{
		if (busy) { http.abort(); busy = false; }
		sent.clear();
		sentAt = 0;
		set(State::Off, std::string(), std::string());
		return;
	}

	if (!wanted.waiting.empty())
	{
		if (busy) { http.abort(); busy = false; }
		sent.clear();
		set(State::Waiting, wanted.address, wanted.waiting);
		return;
	}

	if (busy) return;

	const std::string what = wanted.server + "\n" + wanted.body;
	if (what == sent)
	{
		/* Refused is the list's own verdict on what was sent, and is sent again
		   only as it would be when listed: a day on, or once something changed. */
		const uint64_t again = current == State::Failed ? RETRY_SECONDS : RENEW_SECONDS;
		if (now < sentAt + again) return;
	}

	if (!wanted.proxy)
	{
		sent = what;
		sentAt = now;
		set(State::Failed, wanted.address, wanted.unusable);
		return;
	}

	HTTP::Client::Options using_ = options();
	using_.proxy = *wanted.proxy;
	http.setOptions(using_);

	sent = what;
	sentAt = now;
	busy = true;
	set(State::Registering, wanted.address, std::string());

	QDBG("Listing the hub at %s with %s", wanted.address.c_str(), wanted.server.c_str());
	http.post(Samurai::IO::Net::URL(wanted.server), "text/plain", wanted.body);
}

void QuickDC::HubListing::Client::EventHttpResponse(HTTP::Client*, const HTTP::Response& response)
{
	busy = false;

	std::string answer = trimmed(response.getBody().substr(0, 300));
	std::replace_if(answer.begin(), answer.end(), [](char c) {
		return static_cast<unsigned char>(c) < 0x20;
	}, ' ');

	const int status = response.getStatusCode();
	if (status == 202)
	{
		set(State::Accepted, listed, answer);
		return;
	}

	const std::string said_ = "the hub list answered " + std::to_string(status)
		+ (answer.empty() ? std::string() : ": " + answer);

	/* Busy or broken is not a verdict on the hub: it is asked again within the hour. */
	set(status == 429 || status >= 500 ? State::Failed : State::Refused, listed, said_);
}

void QuickDC::HubListing::Client::EventHttpError(HTTP::Client*, HTTP::Status, const char* msg)
{
	busy = false;
	set(State::Failed, listed, std::string("the hub list could not be reached: ") + (msg ? msg : "no answer"));
}
