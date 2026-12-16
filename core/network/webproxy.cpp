/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/webproxy.h"

#include "config/preferences.h"
#include "config/settings.h"
#include "network/tor.h"

std::optional<Samurai::IO::Net::ProxySettings> QuickDC::parseWebProxy(const std::string& text)
{
	using Samurai::IO::Net::ProxySettings;

	const size_t first = text.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) return ProxySettings();
	const std::string spec = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);

	/* Samurai reads a bare host:port as SOCKS5, where most people mean HTTP. */
	if (spec.find("://") == std::string::npos) return std::nullopt;

	const ProxySettings proxy = ProxySettings::fromString(spec);
	if (!proxy.isEnabled()) return std::nullopt;
	return proxy;
}

std::optional<Samurai::IO::Net::ProxySettings> QuickDC::webProxy(const Preferences& config)
{
	if (torMode(config)) return torRoute(config, "web");
	return parseWebProxy(Settings::read(config, Settings::WebProxy));
}

const char* QuickDC::webProxyUnusable(const Preferences& config)
{
	if (Settings::heldForSetup(config)) return QUICKDC_NOT_SET_UP;
	return torMode(config) ? torUnusable(config) : QUICKDC_WEBPROXY_UNUSABLE;
}

std::string QuickDC::webWaitReason(const Preferences& config)
{
	if (!webWaits(config)) return std::string();
	return Settings::heldForSetup(config) ? "QuickDC is not set up yet" : "Tor is not connected yet";
}

bool QuickDC::webWaits(const Preferences& config)
{
	if (Settings::heldForSetup(config)) return true;
	return torMode(config) && Settings::read(config, Settings::BuiltInTor) && !torRoute(config, "web");
}
