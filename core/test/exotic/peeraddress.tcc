/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "quickdc.h"
#include "network/peeraddress.h"

using QuickDC::AddressScope;

EXO_TEST(peeraddress_where_an_address_is,
{
	for (const char* none : {"", "localhost", "example.org", "0.0.0.0", "224.0.0.1", "255.255.255.255", "::", "ff02::1", "1.2.3", "1.2.3.4 "})
		EXO_ASSERT(QuickDC::addressScope(none) == AddressScope::None);
	for (const char* here : {"127.0.0.1", "127.8.9.10", "::1", "::ffff:127.0.0.1"})
		EXO_ASSERT(QuickDC::addressScope(here) == AddressScope::Loopback);
	for (const char* near : {"10.1.2.3", "172.16.0.1", "172.31.255.1", "192.168.1.1", "169.254.169.254", "100.64.0.1", "fe80::1", "fd00::1", "::ffff:192.168.1.1"})
		EXO_ASSERT(QuickDC::addressScope(near) == AddressScope::Private);
	for (const char* open : {"198.51.100.9", "172.32.0.1", "11.0.0.1", "2001:db8::1", "::ffff:198.51.100.9"})
		EXO_ASSERT(QuickDC::addressScope(open) == AddressScope::Public);
	return 1;
});

/* A hub names what is no further in than it is itself. */
EXO_TEST(peeraddress_a_hub_elsewhere_does_not_name_this_network,
{
	EXO_ASSERT(QuickDC::mayReach("198.51.100.9", AddressScope::Public));
	EXO_ASSERT(!QuickDC::mayReach("192.168.1.1", AddressScope::Public));
	EXO_ASSERT(!QuickDC::mayReach("127.0.0.1", AddressScope::Public));
	EXO_ASSERT(QuickDC::mayReach("192.168.1.1", AddressScope::Private));
	EXO_ASSERT(!QuickDC::mayReach("127.0.0.1", AddressScope::Private));
	EXO_ASSERT(QuickDC::mayReach("127.0.0.1", AddressScope::Loopback));
	EXO_ASSERT(!QuickDC::mayReach("localhost", AddressScope::Loopback));
	return 1;
});

EXO_TEST(peeraddress_the_same_address_written_otherwise,
{
	EXO_ASSERT(QuickDC::sameAddress("198.51.100.9", "::ffff:198.51.100.9"));
	EXO_ASSERT(QuickDC::sameAddress("2001:db8::1", "2001:0db8:0:0::1"));
	EXO_ASSERT(!QuickDC::sameAddress("198.51.100.9", "198.51.100.10"));
	EXO_ASSERT(!QuickDC::sameAddress("", ""));
	return 1;
});

EXO_TEST(peeraddress_dials_that_find_nobody_are_limited,
{
	using QuickDC::DialLimit;
	const auto start = DialLimit::Clock::now();
	DialLimit limit;
	for (size_t n = 0; n < DialLimit::PER_ADDRESS; n++) EXO_ASSERT(limit.take("198.51.100.9", start));
	EXO_ASSERT(!limit.take("198.51.100.9", start));
	EXO_ASSERT(limit.take("198.51.100.10", start));

	/* A peer was there. */
	limit.reached("198.51.100.9");
	EXO_ASSERT(limit.take("198.51.100.9", start));
	EXO_ASSERT(limit.take("198.51.100.9", start + DialLimit::WINDOW));

	DialLimit all;
	for (size_t n = 0; n < DialLimit::IN_ALL; n++) EXO_ASSERT(all.take("198.51.100." + std::to_string(n), start));
	EXO_ASSERT(!all.take("203.0.113.1", start));
	return 1;
});
