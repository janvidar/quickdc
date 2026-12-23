/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_TEST_SPAREPORT_H
#define HAVE_QUICKDC_TEST_SPAREPORT_H

/*
 * Ports for a test's DCServer, which binds TCP and UDP on one number unless told
 * otherwise. Shared so that every file asks the same question of the system.
 */

#include <samurai/eventloop.h>
#include <samurai/io/net/datagram.h>
#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/serversocket.h>
#include <samurai/io/net/socketaddress.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <memory>

namespace SparePort {

class Ignoring final : public Samurai::IO::Net::ServerSocketEventHandler,
                       public Samurai::IO::Net::DatagramEventHandler
{
	public:
		void EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char*) override { }
		void EventAcceptSocket(const Samurai::IO::Net::ServerSocket*,
			std::shared_ptr<Samurai::IO::Net::Socket>) override { }
		void EventGotDatagram(Samurai::IO::Net::DatagramSocket*, Samurai::IO::Net::DatagramPacket*) override { }
		void EventDatagramError(const Samurai::IO::Net::DatagramSocket*, const char*) override { }
};

/*
 * A port the system hands out for TCP that UDP can have as well, found by taking
 * both and letting them go. Windows reserves ranges for each protocol apart, so a
 * free TCP port can sit in a block reserved for UDP, along with every port the
 * core would fall back to.
 */
inline uint16_t paired(Samurai::EventLoop& loop)
{
	Ignoring nobody;
	for (int attempt = 0; attempt < 20; attempt++)
	{
		Samurai::IO::Net::InetSocketAddress any((uint16_t) 0);
		auto probe = Samurai::IO::Net::ServerSocket::create(loop, &nobody, any);
		if (!probe || !probe->listen()) return 0;
		const uint16_t port = probe->getLocalPort();

		Samurai::IO::Net::InetSocketAddress same(port);
		auto dgram = Samurai::IO::Net::DatagramSocket::create(loop, &nobody, same);
		if (dgram && dgram->listen()) return port;
	}
	return 0;
}

/*
 * A TCP port that refuses whoever dials it, for as long as this is kept: bound and
 * never listening. One merely let go of may be given to another test, whose own
 * connection the dial then takes the place of.
 */
class Refusing
{
	public:
		explicit Refusing(Samurai::EventLoop& loop)
		{
			Samurai::IO::Net::InetSocketAddress any((uint16_t) 0);
			held = Samurai::IO::Net::ServerSocket::create(loop, &nobody, any);
			if (held && !held->bind(&any)) held.reset();
		}

		/** 0 if none could be had. */
		uint16_t port() const { return held ? held->getLocalPort() : 0; }

		void release() { held.reset(); }

	private:
		Ignoring nobody;
		std::shared_ptr<Samurai::IO::Net::ServerSocket> held;
};

/* Whether the core's own kind of datagram socket can bind 'port' on the loopback. */
inline bool udpFree(Samurai::EventLoop& loop, uint16_t port)
{
	Ignoring nobody;
	Samurai::IO::Net::InetSocketAddress at(Samurai::IO::Net::InetAddress("127.0.0.1"), port);
	auto probe = Samurai::IO::Net::DatagramSocket::create(loop, &nobody, at);
	return probe && probe->listen();
}

#ifndef _WIN32
/* UDP on 'port' held as another program would hold it: without SO_REUSEADDR, which the core's own sockets set. */
class UdpHolder
{
	public:
		explicit UdpHolder(uint16_t port)
		{
			sd = ::socket(AF_INET, SOCK_DGRAM, 0);
			sockaddr_in at {};
			at.sin_family = AF_INET;
			at.sin_port = htons(port);
			at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			held = sd >= 0 && ::bind(sd, reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0;
		}
		~UdpHolder() { if (sd >= 0) ::close(sd); }

		UdpHolder(const UdpHolder&) = delete;
		UdpHolder& operator=(const UdpHolder&) = delete;

		bool held = false;

	private:
		int sd = -1;
};
#endif

}

#endif // HAVE_QUICKDC_TEST_SPAREPORT_H
