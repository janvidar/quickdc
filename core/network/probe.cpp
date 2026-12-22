/*
 * Copyright (C) 2001-2008 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "api/core.h"
#include "network/probe.h"

#include <algorithm>
#include "network/dropcheck.h"
#include "network/searchtokens.h"
#include "network/sudp.h"

#include <drop/responder.h>
#include "network/connectionmanager.h"
#include "network/dc/dcconnection.h"
#include "network/dc/clientsession.h"
#include "network/adc/client/adcclientsession.h"
#include "network/adc/adcudp.h"
#include "network/adc/server/hub.h"
#include <samurai/io/net/socket.h>
#include <samurai/io/net/datagram.h>
#include <samurai/io/buffer.h>
#include "config/preferences.h"

#include <string.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#define FOURCC(a, b, c, d) (static_cast<uint32_t>( static_cast<uint32_t>(a) << 24 | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(c) << 8) | static_cast<uint32_t>(d)))

/* Unsigned: char is signed here, so a byte with the top bit set sign extends
   into the whole word, and shifting a negative int left is undefined besides. */
static uint32_t fourcc_of(const char* buffer)
{
	return ((static_cast<uint32_t>(static_cast<unsigned char>(buffer[0])) << 24)
	      | (static_cast<uint32_t>(static_cast<unsigned char>(buffer[1])) << 16)
	      | (static_cast<uint32_t>(static_cast<unsigned char>(buffer[2])) << 8)
	      |  static_cast<uint32_t>(static_cast<unsigned char>(buffer[3])));
}

static bool probe_tcp_tls(const char* buffer, size_t length) {
	if (length < 16) return false;

	uint8_t protocol_version_maj;
	uint8_t protocol_version_min;
	uint8_t msg_type;

	bool is_ssl = false;

	if (buffer[0] == 22) {
		/*
		 * SSLv3+/TLS handshake check: record type 22, the record version, and
		 * at offset 5 the handshake message type - 1 for a ClientHello, whose
		 * own version follows at offset 9. Everything from SSL 3.0 onwards has
		 * a version major of 3.
		 *
		 * The two versions are deliberately not required to agree with each
		 * other. A TLS 1.3 client sends a 1.0 record version carrying a 1.2
		 * client version for middlebox compatibility, and OpenSSL does the same
		 * for 1.2, so insisting on a match rejected every current client.
		 */
		protocol_version_maj = buffer[1];
		protocol_version_min = buffer[2];
		msg_type = buffer[5];
		if (msg_type == 1 &&
		    protocol_version_maj == 3 &&
		    buffer[9] == 3)
		{
			is_ssl = true;
		}
	} else if (buffer[0] & 0x80) {
		/* SSLv2 handshake check */
		msg_type = buffer[2];
		protocol_version_maj = buffer[3];
		protocol_version_min = buffer[4];
		if (msg_type == 1 && (protocol_version_maj == 3)) {
			is_ssl = true;
		}
	}

	if (is_ssl) {
		QDBG("Probed SSL/TLS version %d.%d", protocol_version_maj, protocol_version_min);
		/* The minor version decides nothing above; it is only reported. */
		(void) protocol_version_min;
		return true;
	}

	return false;
}

/*
 * Probe for ADC connection
 */
static bool probe_tcp_adc(const char* buffer, size_t length) {
	if (length < 4) return false;
	uint32_t fourcc = fourcc_of(buffer);
	if (FOURCC('C', 'S', 'U', 'P') == fourcc)
		return true;
	return false;
}

/*
 * Probe for ADC hub connection
 */
static bool probe_tcp_adchub(const char* buffer, size_t length) {
	if (length < 4) return false;
	uint32_t fourcc = fourcc_of(buffer);
	if (FOURCC('H', 'S', 'U', 'P') == fourcc) return true;
	return false;
}

/*
 * Probe for ADC datagrams targetted for the client.
 */
static bool probe_udp_adc(uint32_t fourcc) {
	switch (fourcc) {
		case FOURCC('U','S','C','H'):
		case FOURCC('U','R','E','S'):
		case FOURCC('U','S','T','A'):
		case FOURCC('U','P','S','R'):
			return true;
		default:
			return false;
	}
}


/*
 * Probe for ADC datagrams targetted for the hub.
 *
 * Nothing yet: no datagram in ADC is addressed to a hub. NAT traversal is arranged
 * over the hub connection with DNAT and DRNT rather than over UDP, so it adds
 * nothing here either.
 */
static bool probe_udp_adchub(uint32_t fourcc) {
	(void) fourcc;
	return false;
}


/*
 * Probe for NMDC datagram
 */
static bool probe_udp_dc(uint32_t fourcc) {
	switch (fourcc) {
		case FOURCC('$','S','R',' '):
		case FOURCC('$','P','i','n'):
			return true;
		default:
			return false;
	}
}


/*
 * Probe for NMDC connection
 */
static bool probe_tcp_dc(const char* buffer, size_t length) {
	if (length < 8) return false;
	return std::string_view(buffer, length).starts_with("$MyNick ");
}

/*
 * Probe for HTTP connection
 */
static bool probe_tcp_http(const char* buffer, size_t length) {
	if (length < 4) return false;
	uint32_t fourcc = fourcc_of(buffer);
	switch (fourcc) {
		case FOURCC('G', 'E', 'T', ' '): // GET
		case FOURCC('H', 'E', 'A', 'D'): // HEAD
		case FOURCC('P', 'O', 'S', 'T'): // POST
		case FOURCC('P', 'U', 'T', ' '): // PUT
		case FOURCC('T', 'R', 'A', 'C'): // TRAC(E)
		case FOURCC('D', 'E', 'L', 'E'): // DELE(TE)
		case FOURCC('O', 'P', 'T', 'I'): // OPTI(ONS)
			return true;
		default:
			return false;
	}
}


QuickDC::Protocol QuickDC::identify(const char* buffer, size_t length)
{
	if (!buffer) return Protocol::Unknown;

	if (probe_tcp_adchub(buffer, length)) return Protocol::ADCHub;
	if (probe_tcp_dc(buffer, length))     return Protocol::DC;
	if (probe_tcp_adc(buffer, length))    return Protocol::ADC;
	if (probe_tcp_http(buffer, length))   return Protocol::HTTP;
	if (probe_tcp_tls(buffer, length))    return Protocol::TLS;

	return Protocol::Unknown;
}

QuickDC::Protocol QuickDC::identifyDatagram(const char* buffer, size_t length)
{
	if (!buffer || length < 4) return Protocol::Unknown;

	const uint32_t fourcc = fourcc_of(buffer);

	if (probe_udp_adc(fourcc))    return Protocol::ADC;
	if (probe_udp_adchub(fourcc)) return Protocol::ADCHub;
	if (probe_udp_dc(fourcc))     return Protocol::DC;

	return Protocol::Unknown;
}


QuickDC::ProtocolProbe::ProtocolProbe(QuickDC::Core& core_, std::shared_ptr<Samurai::IO::Net::Socket> sock, Door door_)
	: QuickDC::Connection(core_, std::move(sock), "Probing"), secure(false), door(door_) {
	timer = new Samurai::Timer(core_.loop(), this, 30, true); /* if nothing happens in 30 seconds, close the connection */
	manager->add(this);
}

QuickDC::ProtocolProbe::~ProtocolProbe() {
	close();
}

void QuickDC::ProtocolProbe::close() {
	delete timer;
	timer = 0;

	if (socket && socket->getEventHandler() == this) {
		socket.reset();
	}
	if (manager) manager->remove(this);
}


void QuickDC::ProtocolProbe::EventDataAvailable(const Samurai::IO::Net::Socket*) {
	probe();
}


void QuickDC::ProtocolProbe::EventTimeout(Samurai::Timer*) {
	close();
}

/**
 * Hand a datagram to whoever speaks it, answering a DROP probe before anything
 * else is tried.
 *
 * A probe is recognised ahead of identifying the datagram at all: STUN has its
 * top two bits zero and a fixed magic cookie, while every ADC message starts
 * with an ASCII context letter, so the two cannot be confused - but
 * identifyDatagram() knows nothing of STUN and would drop one as junk. It is
 * answered on this socket rather than a fresh one because this is the one named
 * in U4, which is what a search result arrives on and therefore the only one
 * worth measuring.
 *
 * Answered only while a session is open, and only when the request verifies
 * against that session's credentials. Anything else gets silence: a reply to a
 * datagram whose source was never proven is a reflection an attacker aims by
 * spoofing it, and this socket would be the amplifier.
 */
void QuickDC::ProtocolProbe::probeDatagram(QuickDC::Core& core, Samurai::IO::Net::DatagramSocket* socket, Samurai::IO::Net::DatagramPacket* packet) {
	if (packet->size() < 4) return;
	Samurai::IO::Buffer* buffer = packet->getBuffer();
	const char head[4] = { buffer->at(0), buffer->at(1), buffer->at(2), buffer->at(3) };

	QuickDC::DropCheck* check = core.dropcheck;

	if (check) {
		std::vector<uint8_t> datagram(packet->size());
		for (size_t n = 0; n < datagram.size(); n++)
			datagram[n] = static_cast<uint8_t>(buffer->at(n));

		Samurai::IO::Net::InetSocketAddress* from =
			dynamic_cast<Samurai::IO::Net::InetSocketAddress*>(packet->getAddress());
		const Samurai::IO::Net::InetAddress* address = from ? from->getAddress() : nullptr;
		std::vector<uint8_t> reply;

		if (address && check->answerStunProbe(datagram,
		                                      address->toString(),
		                                      from->getPort(),
		                                      address->getType() == Samurai::IO::Net::InetAddress::Version::IPv6,
		                                      reply)) {
			Samurai::IO::Net::DatagramPacket answer(reply.data(), reply.size());
			answer.setAddress(from);
			socket->send(&answer);
			return;
		}
	}

	const Protocol protocol = QuickDC::identifyDatagram(head, sizeof(head));

	/*
	 * An answer to one of our searches sealed with the key it gave (SUDP) looks
	 * like noise from the outside, so noise of the right length is tried against
	 * those keys. Only ever handed on as ADC: a key is ours, but what it opens is
	 * still whatever the sender wrote.
	 */
	if (protocol == Protocol::Unknown && core.searchTokens && SUDP::couldBeSealed(packet->size())) {
		std::vector<uint8_t> sealed(packet->size());
		for (size_t n = 0; n < sealed.size(); n++)
			sealed[n] = static_cast<uint8_t>(buffer->at(n));

		std::optional<std::string> message = core.searchTokens->open(sealed);
		if (message && QuickDC::identifyDatagram(message->data(), message->size()) == Protocol::ADC) {
			Samurai::IO::Net::DatagramPacket opened(reinterpret_cast<const uint8_t*>(message->data()), message->size());
			opened.setAddress(packet->getAddress());
			ADC::DatagramHandler::onDatagram(core, socket, &opened);
		}
		return;
	}

	switch (protocol) {
		case Protocol::ADC:
			ADC::DatagramHandler::onDatagram(core, socket, packet);
			break;

		case Protocol::ADCHub:
		{
			ADC::LocalHub::Hub* hub = core.localHub;
			if (hub) {
				(void) socket;
				// hub->onDatagram(socket, packet);
			}
			break;
		}

		case Protocol::DC:
			/* handle NMDC packet */
			break;

		default:
			/* ignore packet */
#ifdef DATADUMP
			QDBG("UDP junk");
#endif // DATADUMP
			break;
	}
}

void QuickDC::ProtocolProbe::EventTLSConnected(const Samurai::IO::Net::Socket*) {
	QDBG("TLS handshake complete; fingerprinting the decrypted stream");
	secure = true;
	probe();
}

/**
 * Fingerprint what has arrived and hand the connection to whichever protocol
 * speaks it, answering a DROP challenge before anything else is tried.
 *
 * The challenge is recognised ahead of identifying the protocol at all: it is
 * neither ADC nor a TLS handshake, so identify() would call it unknown and drop
 * a connection this client asked for a moment ago. It has to be answered on this
 * port rather than a fresh one - the whole question is whether the port in this
 * client's own INF can be reached, and a check of some other port would be true
 * about a port nobody connects to.
 *
 * Answered only while a check is waiting to be connected back to; see
 * DropCheck::answerChallenge(). One line each way and the connection closes.
 */
QuickDC::ChallengeProgress QuickDC::challengeProgress(std::string_view data)
{
	static constexpr std::string_view PREFIX = "DROP/1 CHALLENGE ";

	const size_t shown = std::min(data.size(), PREFIX.size());
	if (data.compare(0, shown, PREFIX.substr(0, shown)) != 0) return ChallengeProgress::NotChallenge;

	if (data.size() <= PREFIX.size()) return ChallengeProgress::Incomplete;

	if (data.find('\n') != std::string_view::npos) return ChallengeProgress::Complete;

	return data.size() >= Drop::TcpResponder::MaxChallenge ? ChallengeProgress::Complete
	                                                      : ChallengeProgress::Incomplete;
}

void QuickDC::ProtocolProbe::probe() {
	/*
	 * Sized for a whole DROP challenge line rather than for identifying a
	 * protocol, which takes eight bytes at most. A challenge is recognised by its
	 * prefix but answered by echoing the nonce that follows it, so a buffer that
	 * stops short of the line cannot answer one - and a port that never answers
	 * measures as unreachable however open it is.
	 */
	char buf[Drop::TcpResponder::MaxChallenge + 1] = {0,};

	/*
	 * Not the result returning peek(): that one reads the descriptor directly
	 * and never consults the TLS layer, so on an ADCS connection it hands back
	 * the encrypted record rather than the handshake we are here to fingerprint,
	 * and every probe below fails on it. This overload does go through TLS, at
	 * the cost of answering 0 for would-block, end of stream and error alike.
	 *
	 * Nothing to look at yet is the normal state right after a TLS handshake
	 * completes - the peer's first application data has not arrived - so wait
	 * for more instead of dropping the connection. Nothing is leaked by
	 * waiting: the 30 second timer closes a connection that stays silent.
	 */
	ssize_t len = socket->peek(buf, sizeof(buf) - 1);
	if (len <= 0) return;

	/*
	 * A challenge is read off the socket rather than peeked at, once its start is
	 * recognised, and answered only when the whole line is here. Left unread, a
	 * partial line would be reported again on every turn of the level-triggered
	 * monitor until the rest arrived. Taking the bytes costs nothing: no protocol
	 * this client hands a connection to begins the way a challenge does, and one
	 * that diverges part way through is closed exactly as an unknown one is.
	 */
	/* Not through Tor: a reachability check is of the peer port, and asks this client's own address. */
	if (door == Door::Any && (!challenge.empty()
	    || challengeProgress(std::string_view(buf, static_cast<size_t>(len))) != ChallengeProgress::NotChallenge))
	{
		const size_t room = Drop::TcpResponder::MaxChallenge - challenge.size();
		size_t got = 0;
		std::error_code ec;
		if (room && socket->read(buf, std::min(room, sizeof(buf) - 1), got, ec) == Samurai::IO::ReadResult::Ok)
			challenge.append(buf, got);

		const ChallengeProgress progress = challengeProgress(challenge);
		if (progress == ChallengeProgress::Incomplete) return;

		QuickDC::DropCheck* check = getCore().dropcheck;
		std::string response;

		if (progress == ChallengeProgress::Complete && check
		    && check->answerChallenge(challenge, response))
			socket->write(response.data(), response.size());

		close();
		return;
	}

	const Protocol protocol = QuickDC::identify(buf, static_cast<size_t>(len));

	/* Each of Tor's doors takes the one protocol its onion address is for. */
	if ((door == Door::Peer && protocol != Protocol::ADC && protocol != Protocol::TLS)
	    || (door == Door::Hub && protocol != Protocol::ADCHub && protocol != Protocol::TLS))
	{
		QDBG("A connection through Tor that is not for this door -- closing it");
		close();
		return;
	}

	switch (protocol) {
		case Protocol::ADCHub:
		{
			ADC::LocalHub::Hub* hub = getCore().localHub;
			if (hub) {
#ifdef DATADUMP
				QDBG("ADC hub connection");
#endif
				hub->onConnected(socket, door == Door::Hub);
				socket->setEventHandler(hub);
				socket.reset();
			}
			break;
		}

		case Protocol::DC:
		{
#ifdef DATADUMP
			QDBG("DC connection");
#endif // DATADUMP
			DC::ClientSession* connection = new DC::ClientSession(core, socket);
			socket->setEventHandler(connection);
			socket.reset();
			break;
		}

		case Protocol::ADC:
		{
#ifdef DATADUMP
			QDBG("ADC connection");
#endif // DATADUMP
			ADC::ClientSession* connection = new ADC::ClientSession(core, socket, 0, 0, 0, secure);
			socket->setEventHandler(connection);
			socket.reset();
			break;
		}

		case Protocol::HTTP:
			/*
			 * Recognised and refused. QuickDC serves nothing over HTTP - it is a
			 * peer-to-peer client, and the only HTTP it needs is outbound, which
			 * samurai's client does. Naming the protocol is still worth doing
			 * here so that a browser pointed at the peer port gets a log line
			 * saying why nothing happened.
			 */
			QERR("An HTTP request arrived on the peer port; QuickDC serves no HTTP");
			break;

		case Protocol::TLS:
		{
			/* Nothing can be fingerprinted through TLS, so finish the handshake
			   and probe again once the decrypted stream is readable. Already
			   inside one, this is not a handshake but a stream we cannot read. */
			if (secure) break;

			QDBG("TLS connection; deferring the probe until the handshake is done");
			/* At a peer's door, the loop's: the one the hubs were told of. */
			if (Samurai::IO::Net::TlsContext* keys = door == Door::Hub ? getCore().onionHubTls()
			    : door == Door::Any ? getCore().ownTls() : nullptr)
				socket->TLSsetContext(keys);
			if (!socket->TLSInitialize(true))
			{
				QERR("Unable to accept a TLS connection");
				close();
				return;
			}

			/*
			 * One pass rarely completes a handshake. The socket resumes it as
			 * the connection becomes readable or writable again and reports the
			 * result through EventTLSConnected(), so it has to be left alone
			 * until then - closing it here is what made an inbound ADCS
			 * connection look like a reset to the peer.
			 */
			socket->TLSsendHandshake();
			return;
		}

		case Protocol::Unknown:
			QDBG("Unknown connection handshake -- closing connection");
			break;
	}

	close();
}

void QuickDC::ProtocolProbe::EventDisconnected(const Samurai::IO::Net::Socket*) {
	QDBG("Disconnected");
	close();
}

void QuickDC::ProtocolProbe::EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError error, const char* msg)
{
	(void) error;
	if (msg) QERR("Error caught: '%s'", msg);
	close();
}


void QuickDC::ProtocolProbe::EventHostFound(const Samurai::IO::Net::Socket*) { }
void QuickDC::ProtocolProbe::EventHostLookup(const Samurai::IO::Net::Socket*) { }
void QuickDC::ProtocolProbe::EventConnecting(const Samurai::IO::Net::Socket*) { }
void QuickDC::ProtocolProbe::EventConnected(const Samurai::IO::Net::Socket*) { }
void QuickDC::ProtocolProbe::EventTimeout(const Samurai::IO::Net::Socket*) { }
void QuickDC::ProtocolProbe::EventCanWrite(const Samurai::IO::Net::Socket*) { }


