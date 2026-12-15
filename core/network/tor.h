/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_TOR_H
#define HAVE_QUICKDC_TOR_H

#include <samurai/io/net/proxy.h>

#include <optional>
#include <string>

namespace Samurai { namespace IO { namespace Net { class Socket; } } }

/** What a connection that may not go out says of itself; see torUnusable(). */
#define QUICKDC_TOR_UNUSABLE "Tor mode is on and the Tor proxy in the settings is not a host:port"
#define QUICKDC_TOR_NOT_READY "Tor mode is on and Tor is not connected yet"

/** What an NMDC hub is told in Tor mode, where it is not connected to at all. */
#define QUICKDC_TOR_NO_NMDC "NMDC hubs are not connected to in Tor mode; use an ADC hub"

namespace QuickDC {

class Preferences;

/**
 * Tor mode: every connection this client makes goes through Tor's SOCKS port,
 * and one that cannot is not made. See docs/tor.md.
 *
 * What goes through it: ADC hubs, peers, the local hub's check of a claimed
 * address, and web requests (network/webproxy.h). What is not done at all: UDP,
 * the gateway, and the reachability check, which would measure this host rather
 * than Tor - none can go through a SOCKS port - and NMDC hubs, since NMDC
 * answers an active searcher by UDP alone. The peer port listens on the
 * loopback alone, for the onion service of a later phase.
 *
 * Each connection names a stream, and Tor keeps distinct streams on distinct
 * circuits (IsolateSOCKSAuth, on by default), so that no exit sees two hubs or a
 * hub and its peers together.
 */
bool torMode(const Preferences& config);

/**
 * Tor's SOCKS port as [Network] "Tor proxy" holds it: host:port, or the same
 * after socks5:// or socks5h://. Nothing where the text is not one.
 */
std::optional<Samurai::IO::Net::ProxySettings> parseTorProxy(const std::string& text);

/**
 * Where the Tor this client started (network/torprocess.h) takes SOCKS
 * connections for the core reading 'config', once it is connected; empty to say
 * it is not. With [Network] "Built-in Tor" set this is the only route there is,
 * and until it is given nothing connects.
 */
void setBuiltInTorSocks(const Preferences& config, const std::string& address);

/** Why torRoute() gave nothing, in words for a hub tab. */
const char* torUnusable(const Preferences& config);

/**
 * The proxy for a connection out in Tor mode, with 'stream' as its isolation
 * key; nothing where the setting is not usable, and the connection must then not
 * be made. Asked outside Tor mode, the same: it is only for Tor mode.
 */
std::optional<Samurai::IO::Net::ProxySettings> torRoute(const Preferences& config,
                                                        const std::string& stream);

/**
 * Whether 'host' is a loopback address written out (127.0.0.0/8 or ::1, bracketed
 * or not): a hub there is on this machine - its own, typically - and is reached
 * directly in Tor mode, since nothing leaves the machine. Never a name, which would
 * be looked up, and never a peer's address, which a peer chooses.
 */
bool loopbackLiteral(const std::string& host);

/**
 * Set 'socket' to go the way the mode says, before its connect(): through Tor in
 * Tor mode, and as it was otherwise.
 *
 * @return false where it must not connect at all.
 */
bool routeOutbound(const Preferences& config, Samurai::IO::Net::Socket& socket,
                   const std::string& stream);

}

#endif // HAVE_QUICKDC_TOR_H
