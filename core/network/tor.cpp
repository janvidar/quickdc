/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/tor.h"

#include "api/networkmode.h"
#include "config/preferences.h"
#include "config/settings.h"

#include <samurai/io/net/socket.h>

#include <map>
#include <mutex>

namespace {

/* Per configuration rather than per process: qdc and the tests run several cores in one. */
std::mutex builtInLock;
std::map<const QuickDC::Preferences*, std::string> builtIn;

}

void QuickDC::setBuiltInTorSocks(const Preferences& config, const std::string& address)
{
	const std::lock_guard<std::mutex> lock(builtInLock);
	if (address.empty()) builtIn.erase(&config);
	else builtIn[&config] = address;
}

const char* QuickDC::torUnusable(const Preferences& config)
{
	return Settings::read(config, Settings::BuiltInTor) ? QUICKDC_TOR_NOT_READY : QUICKDC_TOR_UNUSABLE;
}

bool QuickDC::torMode(const Preferences& config)
{
	return networkModeInForce(config) == NetworkMode::Tor;
}

std::optional<Samurai::IO::Net::ProxySettings> QuickDC::parseTorProxy(const std::string& text)
{
	using Samurai::IO::Net::ProxySettings;

	const size_t first = text.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) return std::nullopt;
	std::string spec = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);

	/* Only SOCKS: an HTTP proxy would be handed names and ports it was never meant for. */
	const size_t scheme = spec.find("://");
	if (scheme != std::string::npos)
	{
		const std::string name = spec.substr(0, scheme);
		if (name != "socks5" && name != "socks5h") return std::nullopt;
	}
	else spec = "socks5://" + spec;

	const ProxySettings proxy = ProxySettings::fromString(spec);
	if (proxy.getKind() != ProxySettings::Kind::Socks5) return std::nullopt;
	return proxy;
}

std::optional<Samurai::IO::Net::ProxySettings> QuickDC::torRoute(const Preferences& config,
                                                                 const std::string& stream)
{
	std::string address;
	if (Settings::read(config, Settings::BuiltInTor))
	{
		const std::lock_guard<std::mutex> lock(builtInLock);
		const auto found = builtIn.find(&config);
		if (found == builtIn.end()) return std::nullopt;
		address = found->second;
	}
	else address = Settings::read(config, Settings::TorProxy);

	auto proxy = parseTorProxy(address);
	if (!proxy) return std::nullopt;

	/* SOCKS5 carries 255 bytes of username; a longer key only has to stay distinct. */
	if (!proxy->hasCredentials())
		proxy->setCredentials(stream.empty() ? std::string("quickdc") : stream.substr(0, 255), "quickdc");
	return proxy;
}

bool QuickDC::routeOutbound(const Preferences& config, Samurai::IO::Net::Socket& socket,
                            const std::string& stream)
{
	if (!torMode(config)) return true;

	const auto proxy = torRoute(config, stream);
	if (!proxy) return false;

	socket.setProxy(*proxy);
	return true;
}

bool QuickDC::loopbackLiteral(const std::string& host)
{
	if (host == "::1" || host == "[::1]") return true;
	if (host.rfind("127.", 0) != 0) return false;

	int parts = 2, digits = 0;
	for (size_t n = 4; n < host.size(); n++)
	{
		if (host[n] == '.')
		{
			if (!digits) return false;
			parts++;
			digits = 0;
		}
		else if (host[n] >= '0' && host[n] <= '9' && ++digits <= 3) continue;
		else return false;
	}
	return parts == 4 && digits;
}
