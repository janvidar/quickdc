/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "quickdc.h"
#include "network/peeraddress.h"

#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/socket.h>
#include <samurai/io/net/socketglue.h>


#include <algorithm>
#include <string.h>

namespace {

QuickDC::AddressScope scope4(const uint8_t* ip)
{
	using enum QuickDC::AddressScope;
	if (ip[0] == 0 || ip[0] >= 224) return None;
	if (ip[0] == 127) return Loopback;
	if (ip[0] == 10
		|| (ip[0] == 172 && (ip[1] & 0xf0) == 16)
		|| (ip[0] == 192 && ip[1] == 168)
		|| (ip[0] == 169 && ip[1] == 254)
		|| (ip[0] == 100 && (ip[1] & 0xc0) == 64)) return Private;
	return Public;
}

QuickDC::AddressScope scope6(const uint8_t* ip)
{
	using enum QuickDC::AddressScope;
	static const uint8_t zero[16] = {};
	static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
	static const uint8_t nat64[12] = {0, 0x64, 0xff, 0x9b};

	/* An IPv4 address in one of these is where the packets end up. */
	if (!memcmp(ip, mapped, sizeof(mapped)) || !memcmp(ip, nat64, sizeof(nat64))) return scope4(ip + 12);

	if (!memcmp(ip, zero, 15)) return ip[15] == 1 ? Loopback : None;
	if (!memcmp(ip, zero, 12)) return None;
	if (ip[0] == 0xff) return None;
	if ((ip[0] & 0xfe) == 0xfc || (ip[0] == 0xfe && (ip[1] & 0x80) == 0x80)) return Private;
	return Public;
}

}

QuickDC::AddressScope QuickDC::addressScope(const std::string& address)
{
	uint8_t ip[16];
	if (inet_pton(AF_INET, address.c_str(), ip) == 1) return scope4(ip);
	if (inet_pton(AF_INET6, address.c_str(), ip) == 1) return scope6(ip);
	return AddressScope::None;
}

bool QuickDC::sameAddress(const std::string& a, const std::string& b)
{
	/* An IPv4 address as the IPv6 one a dual-stack socket reports it as. */
	const auto parsed = [](const std::string& text, uint8_t (&ip)[16])
	{
		memset(ip, 0, sizeof(ip));
		ip[10] = ip[11] = 0xff;
		if (inet_pton(AF_INET, text.c_str(), ip + 12) == 1) return true;
		return inet_pton(AF_INET6, text.c_str(), ip) == 1;
	};

	uint8_t one[16], other[16];
	return parsed(a, one) && parsed(b, other) && !memcmp(one, other, sizeof(one));
}

QuickDC::AddressScope QuickDC::scopeOfHub(const Samurai::IO::Net::Socket* socket)
{
	if (!socket || socket->isProxied() || !socket->getAddress()) return AddressScope::Public;
	return addressScope(socket->getAddress()->toString());
}

bool QuickDC::mayReach(const std::string& address, AddressScope hub)
{
	switch (addressScope(address))
	{
		case AddressScope::None:     return false;
		case AddressScope::Loopback: return hub == AddressScope::Loopback;
		case AddressScope::Private:  return hub == AddressScope::Loopback || hub == AddressScope::Private;
		case AddressScope::Public:   return true;
	}
	return false;
}

bool QuickDC::DialLimit::take(const std::string& address, Clock::time_point now)
{
	while (!dials.empty() && now - dials.front().when >= WINDOW) dials.pop_front();

	const auto same = std::count_if(dials.begin(), dials.end(),
		[&](const Dial& dial) { return dial.address == address; });
	if (dials.size() >= IN_ALL || static_cast<size_t>(same) >= PER_ADDRESS) return false;

	dials.push_back({now, address});
	return true;
}

void QuickDC::DialLimit::reached(const std::string& address)
{
	const auto found = std::find_if(dials.begin(), dials.end(),
		[&](const Dial& dial) { return dial.address == address; });
	if (found != dials.end()) dials.erase(found);
}
