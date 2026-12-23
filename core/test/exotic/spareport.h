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
#include <samurai/io/net/socketglue.h>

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
 * A TCP port that refuses whoever dials it, for as long as this is kept. One merely
 * let go of may be given to another test, whose own connection the dial then takes
 * the place of. Held by the near end of a connection, since macOS leaves a dial to a
 * port that is only bound without an answer.
 */
class Refusing
{
	public:
		Refusing()
		{
			sockaddr_in at {};
			at.sin_family = AF_INET;
			at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			sockaddr_in mine = at;
			socklen_t size = sizeof(at);

			Samurai::IO::Net::winsock_ready();
			listener = ::socket(AF_INET, SOCK_STREAM, 0);
			dialler = ::socket(AF_INET, SOCK_STREAM, 0);
			if (listener == INVALID_SOCKET || dialler == INVALID_SOCKET) return;
			if (::bind(listener, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0
				|| ::listen(listener, 1) != 0
				|| ::getsockname(listener, reinterpret_cast<sockaddr*>(&at), &size) != 0
				|| ::bind(dialler, reinterpret_cast<sockaddr*>(&mine), sizeof(mine)) != 0
				|| ::connect(dialler, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0
				|| ::getsockname(dialler, reinterpret_cast<sockaddr*>(&mine), &size) != 0) return;
			number = ntohs(mine.sin_port);
		}
		~Refusing() { release(); }

		Refusing(const Refusing&) = delete;
		Refusing& operator=(const Refusing&) = delete;

		/** 0 if none could be had. */
		uint16_t port() const { return number; }

		/** Reset rather than closed, which would keep the port taken for a while. */
		void release()
		{
			if (dialler != INVALID_SOCKET)
			{
				linger reset {};
				reset.l_onoff = 1;
				Samurai::IO::Net::set_sockopt(dialler, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
				Samurai::IO::Net::socket_close(dialler);
			}
			if (listener != INVALID_SOCKET) Samurai::IO::Net::socket_close(listener);
			dialler = listener = INVALID_SOCKET;
		}

	private:
		socket_t listener = INVALID_SOCKET;
		socket_t dialler = INVALID_SOCKET;
		uint16_t number = 0;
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
