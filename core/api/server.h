/*
 * Copyright (C) 2001-2006 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_SERVER_API_H
#define HAVE_QUICKDC_SERVER_API_H

#include <string>
#include "quickdc.h"
#include <memory>
#include <samurai/io/net/socketevent.h>

namespace {
	namespace IO {
		namespace Net {
			class ServerSocket;
			class DatagramSocket;
			class DatagramPacket;
		}
	}

}

/** How many ports from the configured one up are tried for a pair TCP and UDP both have free, or for TCP alone. */
#define QUICKDC_PORT_FALLBACK_STEPS 50

namespace QuickDC {

class Core;

class DCServer : public Samurai::IO::Net::ServerSocketEventHandler, public Samurai::IO::Net::DatagramEventHandler {
	public:
		/** Where the peer port is opened: the port, and each family's bind address. */
		struct Endpoint {
			uint16_t port = 1411;
			std::string bind = "0.0.0.0";
			/** Empty for no IPv6 peer port. */
			std::string bind6 = "::";
			/**
			 * UDP on the TCP port's number only, as a user forwarding one port by hand
			 * expects. Otherwise UDP takes that number where it is free and any other
			 * where it is not, since peers are told the UDP port apart.
			 */
			bool pairUdp = true;
			/** No UDP at all, for Tor mode: nothing can arrive there, and nothing is to leave by it. */
			bool udp = true;
			/** Tor mode's doors as well; see peerDoor(). */
			bool doors = false;

			bool operator==(const Endpoint&) const = default;
		};

		DCServer(Core& core, const Endpoint& at);

		/**
		 * Close the peer port and open it again at 'at'. Connections already
		 * accepted are not the server's and carry on. Not from inside one of
		 * the server's own socket callbacks.
		 */
		void listen(const Endpoint& at);

		const Endpoint& endpoint() const { return at; }
		virtual ~DCServer();
		
		void send(Samurai::IO::Net::DatagramPacket*);

		/**
		 * Whether a peer could reach this client on 'ipv6' at all.
		 *
		 * False where that family's socket never came up, which for IPv6 is every
		 * host that has none. Worth asking before advertising an endpoint or
		 * measuring one: both would otherwise be about a port nothing is
		 * listening on, and a measurement of it would come back blocked and be
		 * perfectly correct.
		 */
		bool listening(bool ipv6) const
		{
			return ipv6 ? socket6 != nullptr : socket != nullptr;
		}

		bool listeningUdp(bool ipv6) const
		{
			return ipv6 ? dgram6 != nullptr : dgram != nullptr;
		}

		/** The port peers are taken on, as bound - above the configured one where that was taken - or 0. */
		uint16_t boundPort() const;

		/** The same for search results and other datagrams: the TCP port's number unless that was taken for UDP and pairUdp is off. */
		uint16_t boundUdpPort(bool ipv6 = false) const;

		/**
		 * Where Tor delivers what arrives at the onion services, on the loopback,
		 * one port each, or 0 without Endpoint::doors. Connections through them
		 * are known to come from Tor rather than from this machine, and each
		 * takes one protocol: the peer door ADC peers, the hub door the local
		 * hub's users. Kept apart so that the hub's onion address does not lead
		 * to its owner's peer port, or the owner's to the hub.
		 */
		uint16_t peerDoor() const;
		uint16_t hubDoor() const;
		
	protected:
		void EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char* msg) override;
		void EventAcceptSocket(const Samurai::IO::Net::ServerSocket*, std::shared_ptr<Samurai::IO::Net::Socket> socket) override;
		void EventGotDatagram(Samurai::IO::Net::DatagramSocket*, Samurai::IO::Net::DatagramPacket*) override;
		void EventDatagramError(const Samurai::IO::Net::DatagramSocket*, const char* msg) override;

	protected:
		Core& core;
		Endpoint at;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> socket;
		std::shared_ptr<Samurai::IO::Net::DatagramSocket> dgram;

		/**
		 * The same two on IPv6, null where the host has none to bind.
		 *
		 * Sockets of their own rather than one pair carrying both families,
		 * because what carries what is a decision the system makes differently
		 * from platform to platform - see SocketBase::setV6Only(). A pair each
		 * is the arrangement that reads the same everywhere, and it is also
		 * what lets one family be listening while the other is not.
		 */
		std::shared_ptr<Samurai::IO::Net::ServerSocket> socket6;
		std::shared_ptr<Samurai::IO::Net::DatagramSocket> dgram6;

		std::shared_ptr<Samurai::IO::Net::ServerSocket> peerDoorSocket;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> hubDoorSocket;

		void openDoors();
};

}

#endif // HAVE_QUICKDC_SERVER_API_H
