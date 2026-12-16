/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_WEBPROXY_H
#define HAVE_QUICKDC_WEBPROXY_H

#include <samurai/io/net/proxy.h>

#include <optional>
#include <string>

/** What a web request that may not go out says of itself. */
#define QUICKDC_WEBPROXY_UNUSABLE "the web proxy in the settings is not a proxy address"

namespace QuickDC {

class Preferences;

/**
 * The proxy for web requests: hub lists and updates here, crash reports in the
 * application. Hub and peer connections do not use it, and neither does the
 * reachability check, which would measure the proxy.
 *
 * http://[user:password@]host[:port] or socks5://[user:password@]host[:port],
 * the scheme always given, or nothing for no proxy (Kind::None).
 *
 * @return nothing where 'text' names something that is not a proxy. A request
 *         must then not be made at all: going direct is what the setting forbids.
 */
std::optional<Samurai::IO::Net::ProxySettings> parseWebProxy(const std::string& text);

/** The same of [Network] "Web proxy", read afresh so that a change takes effect; in Tor mode, Tor's SOCKS port instead. */
std::optional<Samurai::IO::Net::ProxySettings> webProxy(const Preferences& config);

/** Why webProxy() gave nothing, in words: the setting, or in Tor mode, Tor. */
const char* webProxyUnusable(const Preferences& config);

/**
 * Whether web requests are to wait rather than fail: until the client is set up
 * (Settings::SetupDone), and in Tor mode until QuickDC's own Tor has connected.
 * Api::Service has what waited resume once neither holds.
 */
bool webWaits(const Preferences& config);

/** What web requests wait for, in a few words to show; empty where they do not. */
std::string webWaitReason(const Preferences& config);

}

#endif // HAVE_QUICKDC_WEBPROXY_H
