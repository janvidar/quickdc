/*
 * Copyright (C) 2001-2009 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "quickdc.h"

#include <string.h>
#include "api/core.h"
#include "network/reachability.h"
#include "api/server.h"
#include "config/preferences.h"
#include <samurai/io/net/socket.h>
#include <samurai/io/net/inetaddress.h>
#include <samurai/io/net/socketaddress.h>
#include <samurai/io/net/socketbase.h>
#include <samurai/io/net/serversocket.h>
#include <samurai/io/net/datagram.h>
#include <samurai/io/net/socketevent.h>
#include <samurai/io/net/socketmonitor.h>
#include "network/probe.h"
#include "network/dc/dcconnection.h"
#include "network/connectionmanager.h"


QuickDC::DCServer::DCServer(Core& core_, const Endpoint& endpoint)
	: core(core_)
{
	listen(endpoint);
}

void QuickDC::DCServer::listen(const Endpoint& endpoint)
{
	dgram6.reset();
	socket6.reset();
	dgram.reset();
	socket.reset();
	peerDoorSocket.reset();
	hubDoorSocket.reset();

	at = endpoint;
	if (at.doors) openDoors();

	const std::string& bindaddr = at.bind;
	const std::string& bindaddr6 = at.bind6;

	QDBG("Starting up server at port %d, listening on %s", at.port, bindaddr.c_str());

	Samurai::IO::Net::InetAddress localAddr(bindaddr.c_str());

	/*
	 * The configured port, or the first free one above it: one number for TCP and
	 * UDP both where it can be, so a peer told the port finds both services on it.
	 * A datagram socket binds a port another program holds (SO_REUSEADDR) and would
	 * take its datagrams, so TCP is bound first and decides.
	 */
	uint16_t port = 0;
	for (int step = 0; step < QUICKDC_PORT_FALLBACK_STEPS && at.port && at.port + step <= 65535; step++)
	{
		const uint16_t trying = static_cast<uint16_t>(at.port + step);
		socket = Samurai::IO::Net::ServerSocket::create(core.loop(), this,
			Samurai::IO::Net::InetSocketAddress(localAddr, trying));
		if (!socket->listen())
		{
			socket.reset();
			continue;
		}

		if (!at.udp)
		{
			port = trying;
			break;
		}

		dgram = Samurai::IO::Net::DatagramSocket::create(core.loop(), this,
			Samurai::IO::Net::InetSocketAddress(localAddr, trying));
		if (dgram->listen())
		{
			port = trying;
			break;
		}
		dgram.reset();

		/* Unpaired, the first port TCP has is kept, and UDP is found a port of its own below. */
		if (!at.pairUdp)
		{
			port = trying;
			break;
		}
		socket.reset();
	}

	if (!port)
	{
		QERR("No port from %d up was free for both TCP and UDP; not listening", static_cast<int>(at.port));
		return;
	}
	if (port != at.port)
		QDBG("Port %d is taken; listening on %d", static_cast<int>(at.port), static_cast<int>(port));

	/* Windows reserves port ranges for UDP apart from TCP's, so the ones above may all be taken; then the system picks. */
	for (int step = 1; at.udp && !dgram && step <= QUICKDC_PORT_FALLBACK_STEPS + 1; step++)
	{
		const uint16_t trying = step <= QUICKDC_PORT_FALLBACK_STEPS && port + step <= 65535 ? static_cast<uint16_t>(port + step) : 0;
		dgram = Samurai::IO::Net::DatagramSocket::create(core.loop(), this,
			Samurai::IO::Net::InetSocketAddress(localAddr, trying));
		if (!dgram->listen()) dgram.reset();
	}

	if (!at.udp)
		QDBG("No UDP: searches are answered through the hub");
	else if (!dgram)
		QERR("No port was free for UDP; searches are answered through the hub");
	else if (dgram->getLocalPort() != port)
		QDBG("UDP port %d is taken; search results arrive on %d", static_cast<int>(port), static_cast<int>(dgram->getLocalPort()));

	/*
	 * The same port on the other family, in sockets of its own: a wildcard bound
	 * for IPv6 answers for IPv6 alone - see SocketBase::setV6Only() - so the pair
	 * above is untouched by this one whether or not it comes up.
	 *
	 * A host with no IPv6 fails to bind here and is left as it was. That is not an
	 * error to report: a machine that has no IPv6 is not misconfigured, and the
	 * client is simply reachable on one family. Nothing is advertised for a family
	 * that has no socket, so a peer is never sent to a port nothing is listening on.
	 */
	if (bindaddr6.empty()) return;

	Samurai::IO::Net::InetAddress localAddr6(bindaddr6.c_str(),
	                                         Samurai::IO::Net::InetAddress::Version::IPv6);
	Samurai::IO::Net::InetSocketAddress bindAddr6(localAddr6, port);

	socket6 = Samurai::IO::Net::ServerSocket::create(core.loop(), this, bindAddr6);

	/* UDP on the number it has on IPv4, or where unpaired, wherever the system has room. */
	const uint16_t udp = dgram ? dgram->getLocalPort() : port;
	for (const uint16_t trying : {udp, static_cast<uint16_t>(0)})
	{
		if (!at.udp) break;
		if (trying != udp && at.pairUdp) break;
		dgram6 = Samurai::IO::Net::DatagramSocket::create(core.loop(), this,
			Samurai::IO::Net::InetSocketAddress(localAddr6, trying));
		if (dgram6 && dgram6->listen()) break;
		dgram6.reset();
	}

	if (!socket6 || !socket6->listen())
	{
		QDBG("No IPv6 peer port: could not listen on %s", bindaddr6.c_str());
		socket6.reset();
	}

	if (!dgram6)
	{
		QDBG("No IPv6 search port: could not listen on %s", bindaddr6.c_str());
		dgram6.reset();
	}
}

uint16_t QuickDC::DCServer::boundPort() const
{
	if (socket) return socket->getLocalPort();
	if (socket6) return socket6->getLocalPort();
	return 0;
}

void QuickDC::DCServer::openDoors()
{
	const Samurai::IO::Net::InetSocketAddress loopback(Samurai::IO::Net::InetAddress("127.0.0.1"), 0);
	for (auto* door : {&peerDoorSocket, &hubDoorSocket})
	{
		*door = Samurai::IO::Net::ServerSocket::create(core.loop(), this, loopback);
		if (*door && !(*door)->listen()) door->reset();
	}
	if (!peerDoorSocket || !hubDoorSocket) QERR("Could not open a port on the loopback for Tor to deliver to");
}

uint16_t QuickDC::DCServer::peerDoor() const
{
	return peerDoorSocket ? peerDoorSocket->getLocalPort() : 0;
}

uint16_t QuickDC::DCServer::hubDoor() const
{
	return hubDoorSocket ? hubDoorSocket->getLocalPort() : 0;
}

uint16_t QuickDC::DCServer::boundUdpPort(bool ipv6) const
{
	if (ipv6 && dgram6) return dgram6->getLocalPort();
	if (dgram) return dgram->getLocalPort();
	if (dgram6) return dgram6->getLocalPort();
	return 0;
}

QuickDC::DCServer::~DCServer()
{
	hubDoorSocket.reset();
	peerDoorSocket.reset();
	dgram6.reset();
	socket6.reset();
	dgram.reset();
	socket.reset();
}

void QuickDC::DCServer::EventAcceptError(const Samurai::IO::Net::ServerSocket*, const char* msg)
{
	QERR("Socket accept error: %s", msg);
}

void QuickDC::DCServer::EventAcceptSocket(const Samurai::IO::Net::ServerSocket* server, std::shared_ptr<Samurai::IO::Net::Socket> socket)
{
	if (server && (server == peerDoorSocket.get() || server == hubDoorSocket.get()))
	{
		Connection* connection = new ProtocolProbe(core, socket,
			server == peerDoorSocket.get() ? ProtocolProbe::Door::Peer : ProtocolProbe::Door::Hub);
		socket->setEventHandler(connection);
		socket->setNonBlocking(true);
		return;
	}

	/* Null for a peer that has already gone, which an accepted socket's may have
	   done before anything asks where it was. */
	const Samurai::IO::Net::InetAddress* from = socket->getAddress();

#ifdef DATADUMP
	QDBG("Socket accepted: %s", from ? from->toString().c_str() : "(unknown)");
#endif

	/*
	 * Somebody reached the peer port from outside, which is the one thing that
	 * proves it can be reached - a claim to be active rests on this and nothing
	 * else can establish it.
	 *
	 * Not the loopback: a connection from this machine proves the socket is open,
	 * which was never the question. Nor an address that cannot be read, since
	 * there is then no telling which of the two it was.
	 */
	if (from && !from->isLoopback())
	{
		/*
		 * Against the family it arrived on, which is now a distinction worth
		 * making: the two ports are two endpoints, and a peer that reached us
		 * over IPv6 has proven nothing whatever about the IPv4 one.
		 */
		const bool six =
			from->getType() == Samurai::IO::Net::InetAddress::Version::IPv6;

		if (Reachability* record = core.reachabilityFor(six))
			record->inboundConnection();
	}

	Connection* connection = new ProtocolProbe(core, socket);
	socket->setEventHandler(connection);
	socket->setNonBlocking(true);
}

void QuickDC::DCServer::EventGotDatagram(Samurai::IO::Net::DatagramSocket* sock, Samurai::IO::Net::DatagramPacket* packet)
{
	ProtocolProbe::probeDatagram(core, sock, packet);
}

void QuickDC::DCServer::EventDatagramError(const Samurai::IO::Net::DatagramSocket*, const char* msg)
{
	QERR("Datgram/UDP error: %s", msg);
}

void QuickDC::DCServer::send(Samurai::IO::Net::DatagramPacket* packet)
{
	Samurai::IO::Net::SocketAddress* to = packet ? packet->getAddress() : nullptr;
	if (!to) return;

	/*
	 * Out of the socket bound to the family being addressed. Each answers for one
	 * family and neither can reach the other's, so sending a datagram meant for an
	 * IPv6 peer down the IPv4 socket is not a slower route to it but no route at
	 * all - and the search it answers would go unanswered with nothing said.
	 */
	const bool six = to->getSockAddrFamily() == AF_INET6;

	// NOTE: Might not be initialized if socket was busy
	if (six)
	{
		if (dgram6) dgram6->send(packet);
		return;
	}

	if (dgram) dgram->send(packet);
}

