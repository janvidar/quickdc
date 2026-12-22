/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_PEERADDRESS_H
#define HAVE_QUICKDC_PEERADDRESS_H

#include <chrono>
#include <deque>
#include <string>

namespace Samurai { namespace IO { namespace Net { class Socket; } } }

namespace QuickDC {

/** Where an address written out in digits is. */
enum class AddressScope {
	/** Not an address, or one nobody is at: a name, a multicast group, 0.0.0.0. */
	None,
	Loopback,
	/** Only on a network of its own: RFC 1918, shared, link-local and unique local addresses. */
	Private,
	Public
};

AddressScope addressScope(const std::string& address);

/** Whether both are the same address, however each is written; false where either is none. */
bool sameAddress(const std::string& a, const std::string& b);

/** Where the hub at the other end of 'socket' is; Public where a proxy stands between. */
AddressScope scopeOfHub(const Samurai::IO::Net::Socket* socket);

/**
 * Whether a hub may have us send something to 'address'. What only this machine or
 * its network can reach is not for a hub elsewhere to name: it is no peer's, and
 * dialling it would let the hub at what trusts a connection from here.
 */
bool mayReach(const std::string& address, AddressScope hub);

/**
 * How many connections a hub may have us start, so that it cannot have everyone on
 * it dial somebody who is no peer at all. Only those that came to nothing count:
 * one that turned out to be a peer is taken off again.
 */
class DialLimit {
	public:
		static constexpr size_t PER_ADDRESS = 10;
		static constexpr size_t IN_ALL = 100;
		static constexpr std::chrono::seconds WINDOW{60};

		using Clock = std::chrono::steady_clock;

		/** Count a dial to 'address', or false where there have been too many. */
		bool take(const std::string& address, Clock::time_point now = Clock::now());

		/** A peer was at 'address'. */
		void reached(const std::string& address);

	private:
		struct Dial { Clock::time_point when; std::string address; };
		std::deque<Dial> dials;
};

}

#endif // HAVE_QUICKDC_PEERADDRESS_H
