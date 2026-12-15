/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/tor.h"

#include "api/networkmode.h"
#include "config/preferences.h"
#include "config/settings.h"

#include <samurai/io/net/socket.h>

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
	auto proxy = parseTorProxy(Settings::read(config, Settings::TorProxy));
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
