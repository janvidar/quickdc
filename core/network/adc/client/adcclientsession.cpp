/*
 * Copyright (C) 2001-2010 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "quickdc.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "network/adc/client/adcclientsession.h"
#include "network/adc/client/adchubsession.h"

#include "network/usermanager.h"
#include "config/preferences.h"
#include "api/hub.h"
#include "api/core.h"
#include "share/sharemanager.h"
#include "hash/hashmanager.h"
#include "hash/hashcache.h"
#include "network/connectionmanager.h"
#include "network/hubmanager.h"
#include "network/securitymanager.h"
#include "network/transfer.h"
#include "network/transfermanager.h"
#include "network/downloadqueue.h"
#include "network/filesource.h"
#include "network/keyprint.h"
#include "network/leafhashes.h"
#include "network/adc/adccommandproxy.h"
#include "network/adc/adccommands.h"
#include "network/adc/parser.h"
#include "network/adc/cid.h"
#include "config/settings.h"
#include "network/tor.h"
#include <samurai/io/file.h>
#include <samurai/io/buffer.h>
#include <samurai/io/net/socket.h>
#include <samurai/util/random.h>
#include <string>
#include <string_view>

ADC::ClientSession::ClientSession(QuickDC::Core& core_, Samurai::IO::Net::URL* url, ADC::HubSession* hubsession_) :
	QuickDC::Connection(core_, url, "ADC client"),
	hubsession(hubsession_),
	isClient(true),
	dial(ADC::PeerDial::Out),
	connected(false),
	traversalPort(0),
	traversalFrom(0),
	secure(false)
{
	initialize();
	proxy = new ADC::CommandProxy(socket, this);
	QDBG("ADC::ClientSession()");
}

ADC::ClientSession::ClientSession(QuickDC::Core& core_, std::shared_ptr<Samurai::IO::Net::Socket> sock, ADC::HubSession* hubsession_, const char* token_, const char* sid_, bool secure_, const char* keyprint_) :
	QuickDC::Connection(core_, std::move(sock), secure_ ? "ADCS client" : "ADC client"),
	hubsession(hubsession_),
	isClient(false),
	dial(ADC::PeerDial::Out),
	connected(false),
	traversalPort(0),
	traversalFrom(0),
	secure(secure_)
{
	if (token_) token = token_;
	if (sid_) remote_sid = sid_;
	if (keyprint_) expected_keyprint = keyprint_;

	initialize();
	proxy = new ADC::CommandProxy(socket, this);
	QDBG("ADC::ClientSession() - token=%s", token.c_str());
	manager->add(this);
	setHandshakeDeadline(std::chrono::seconds(QUICKDC_PEER_HANDSHAKE_SECONDS));
}


ADC::ClientSession::~ClientSession()
{
	handshakeDeadline.reset();
	redial.reset();
	stallCheck.reset();
	releaseTransfer();
	discardLeafPart();
	delete proxy;
	QDBG("~ADC::ClientSession()");
}

void ADC::ClientSession::discardLeafPart()
{
	if (leafPart.empty()) return;
	Samurai::IO::File(leafPart).remove();
	leafPart.clear();
}

void ADC::ClientSession::initialize()
{
	proxy             = 0;
	transfer          = 0;
	file              = 0;
	ownsFile          = false;
	chunk_offset      = 0;
	chunk_length      = 0;
	upload_approved   = false;
	download_approved = false;
	fetchingLeaves    = false;
	leavesAsked       = false;
	inf_sent          = false;
	state             = StateNone;
}

const char* ADC::ClientSession::hubUrl() const
{
	if (!hubsession) return 0;
	QuickDC::Hub* hub = hubsession->getHub();
	return (hub) ? hub->getUrl() : 0;
}

void ADC::ClientSession::releaseTransfer()
{
	delete transfer; transfer = 0;

	/*
	 * An upload's file belongs to the share manager and must be left alone;
	 * a download's was made here, so it is ours to clean up.
	 */
	if (ownsFile) delete file;
	file = 0;
	ownsFile = false;

	chunk_offset = 0;
	chunk_length = 0;

	/* A download had the socket to itself; commands are read from it again. */
	if (state == StateData) state = StateNormal;
}

void ADC::ClientSession::send(ADC::Command* cmd, bool more)
{
	proxy->send(cmd);
	if (!more)
		proxy->write();
}

void ADC::ClientSession::sendINF()
{
	if (inf_sent) return;
	inf_sent = true;

	ADC::Command* cmd = new ADC::Command(FOURCC('C','I','N','F'));
	cmd->addArgument("ID", getCore().identity->getCID());
	cmd->addArgument("VE", PRODUCT " " VERSION);
	if (!token.empty()) cmd->addArgument("TO", token);
	send(cmd);
}

void ADC::ClientSession::sendFileError()
{
	ADC::Command* cmd = new ADC::Command(FOURCC('C','S','T','A'));
	cmd->addArgument(adc_status_code(ADC_STATUS_SEVERITY_ERROR, ADC_CODE_TRANSFER_FILE_ERROR).c_str());
	cmd->addArgument(ADC_STR_TRANSFER_FILE_ERROR);
	send(cmd);
}

/*
 * Whether the handshake is behind us, and a command that presumes it may be
 * acted on. Both sides have named themselves by then, which is what decides
 * whether anything on this connection is allowed at all.
 */
bool ADC::ClientSession::isEstablished() const
{
	return state == StateNormal || state == StateData;
}

/*
 * The support exchange is over, so both sides say who they are: the side that was
 * dialled answers the CSUP first, and each then sends its CINF without waiting for
 * the other's - neither can, since both are waiting for the same thing.
 */
void ADC::ClientSession::onSUP()
{
	/* Once, and only while it is still due. */
	if (state != StateNone && state != StateProtocol)
	{
		QDBG("Ignoring a CSUP that arrives after the support exchange");
		return;
	}

	if (!isClient)
	{
		ADC::Command* cmd = new ADC::Command(FOURCC('C','S','U','P'));
		ADC::addSupportFlags(*cmd, true);
		send(cmd, true);
	}

	sendINF();
	state = StateIdentify;
}

void ADC::ClientSession::onINF(const char* cid, const char* remote_token)
{
	QDBG("ADC::ClientSession::onINF(): client=%d. got cid='%s', token='%s'", static_cast<int>(isClient), cid, remote_token);

	/*
	 * Only where one is due: this is what spends a clearance and decides what
	 * the connection may do, and neither is a thing to hand a peer that has not
	 * been through the support exchange - or to hand it twice.
	 */
	if (state != StateIdentify)
	{
		QDBG("Ignoring a CINF that arrives outside the identify phase");
		return;
	}

	state = StateNormal;
	if (hubsession && !dialled.empty()) hubsession->peerDials().reached(dialled);

	/* Remember who this is; a FileSource is keyed on the CID, not the SID. */
	if (cid) remote_cid = cid;

	QuickDC::SecurityManager* security = getCore().securityManager;

	/*
	 * Whichever side dialled, the token has to be one we issued and granted a
	 * clearance for. The peer quotes it back in their CINF when they dialled us.
	 */
	const char* job = (!token.empty()) ? token.c_str() : remote_token;

	/* The socket's own word: where encryption is required, what was agreed through the hub is no proof of it. */
	const bool encrypted = socket && socket->isSecure();

	if (job) {
		/* No socket in Tor mode, where the loopback is where everyone through Tor comes from. */
		const bool tor = getCore().config && QuickDC::torMode(*getCore().config);
		upload_approved = security->isAuthorized(QuickDC::Clearance::ADC, hubsession, tor ? nullptr : socket.get(), cid, job, encrypted);
		QDBG("Authorized for upload: %s", upload_approved ? "yes" : "no");
	} else {
		QDBG("Neither side named a token; nothing to do on this connection");
	}

	/*
	 * The clearance covered setting this connection up, and it is now here - so
	 * it is spent, and one connection is all it authorises.
	 *
	 * Spent only when it authorised this connection. revoke() matches the token
	 * as well as the CID, so a peer quoting the wrong one already matched no
	 * clearance and took nothing with it; this says so at the call rather than
	 * leaving it resting on how revoke() happens to match.
	 */
	if (upload_approved && cid && job)
		security->revoke(QuickDC::Clearance::ADC, hubsession, cid, job);

	/* The token is also what ties this connection to a queued download. */
	QuickDC::QueueManager* queue = getCore().queue;

	const QuickDC::PendingRequest* wanted = queue && job ? queue->lookupRequest(job) : 0;
	if (wanted && !wanted->admits(cid, encrypted))
	{
		QERR("The connection for a queued download is %s", encrypted ? "from somebody else" : "from somebody else, or not encrypted");
		upload_approved = false;
	}
	else if (wanted)
	{
		if (token.empty()) token = job;
		download_approved = true;
		QDBG("This connection is for a queued download (token=%s)", token.c_str());
		queue->onPeerArrived(job);
	}

	if (download_approved)
		requestNextChunk();
	else if (!upload_approved)
		refuseUnexpected(job);
}

/*
 * A token we never issued, or one whose request has already been given up on: a
 * peer quoting it has nothing coming from us and is owed nothing, so the
 * connection is not left open for it to sit on.
 */
void ADC::ClientSession::refuseUnexpected(const char* quoted)
{
	QDBG("Nothing here is waiting for this connection (token '%s'); closing", quoted ? quoted : "");

	ADC::Command* cmd = new ADC::Command(FOURCC('C','S','T','A'));
	cmd->addArgument(adc_status_code(ADC_STATUS_SEVERITY_FATAL, ADC_CODE_PROTOCOL_ERROR).c_str());
	cmd->addArgument(ADC_STR_CONNECTION_UNEXPECTED);
	if (quoted && *quoted) cmd->addArgument("TO", quoted);
	send(cmd);

	socket->disconnect();
}

void ADC::ClientSession::setHandshakeDeadline(std::chrono::milliseconds within)
{
	handshakeDeadline = std::make_unique<Samurai::Timer>(getCore().loop(), this, within, true);
}

void ADC::ClientSession::watchForStall()
{
	receivedSinceCheck = false;
	if (!stallCheck)
		stallCheck = std::make_unique<Samurai::Timer>(getCore().loop(), this,
			std::chrono::seconds(QUICKDC_DOWNLOAD_STALL_SECONDS), false);
}

void ADC::ClientSession::EventTimeout(Samurai::Timer* timer)
{
	if (timer == redial.get())
	{
		redialTraversal();
		return;
	}

	if (timer == stallCheck.get())
	{
		if (!transfer || !transfer->isDownload() || receivedSinceCheck)
		{
			receivedSinceCheck = false;
			return;
		}

		QERR("Nothing received for %d seconds; giving the download up to be tried again",
			QUICKDC_DOWNLOAD_STALL_SECONDS);
		socket->disconnect();
		return;
	}

	if (isEstablished()) return;

	/* Between two refused dials there is no socket up to report its closing. */
	const bool dialling = dial != ADC::PeerDial::Out && !connected;
	traversalFailed(connected ? "the peer did not complete the handshake in time"
	                          : "no connection got through the NATs");

	QDBG("The peer did not say who it is in time; closing");
	socket->disconnect();
	if (dialling) manager->remove(this);
}

void ADC::ClientSession::traverse(ADC::PeerDial dial_, const std::string& host,
                                  uint16_t port, uint16_t from)
{
	dial = dial_;
	traversalHost = host;
	traversalPort = port;
	traversalFrom = from;
	setHandshakeDeadline(std::chrono::seconds(QUICKDC_TRAVERSAL_SECONDS));
}

void ADC::ClientSession::redialTraversal()
{
	auto next = Samurai::IO::Net::Socket::create(getCore().loop(), nullptr,
		traversalHost.c_str(), traversalPort);
	if (!next)
	{
		traversalFailed("the dial could not be repeated");
		manager->remove(this);
		return;
	}

	next->setReuseLocalPort(traversalFrom);
	delete proxy;
	socket = std::move(next);
	proxy = new ADC::CommandProxy(socket, this);
	socket->setEventHandler(this);
	socket->connect();
}

void ADC::ClientSession::traversalFailed(const char* why)
{
	if (dial == ADC::PeerDial::Out || isEstablished()) return;
	dial = ADC::PeerDial::Out;

	if (auto* hub = dynamic_cast<ADC::HubSession*>(hubsession.get()))
		hub->onTraversalFailed(remote_sid.c_str(), why);

	/* Nothing will arrive for this request now; the queue may try the source again. */
	QuickDC::QueueManager* queue = getCore().queue;
	if (queue && !token.empty() && queue->lookupRequest(token.c_str()))
		queue->onRequestFailed(token.c_str());
}

void ADC::ClientSession::requestNextChunk()
{
	QuickDC::Core* core = &getCore();
	QuickDC::QueueManager* queue = (core) ? core->queue : 0;

	if (!queue || token.empty())
	{
		QERR("requestNextChunk() with nothing to go on");
		return;
	}

	QuickDC::PendingRequest* request = queue->lookupRequest(token.c_str());
	if (!request)
	{
		QDBG("Nothing left in the queue for token '%s'; closing", token.c_str());
		socket->disconnect();
		return;
	}

	if (request->getKind() == QuickDC::PendingRequest::KindFilelist)
	{
		QuickDC::FilelistRequest* list = request->getFilelist();
		if (!list)
		{
			queue->onRequestFailed(token.c_str());
			socket->disconnect();
			return;
		}

		if (list->isActive())
		{
			/* We already asked; one list per connection is enough. */
			QDBG("The file list has already been requested; closing");
			socket->disconnect();
			return;
		}

		QDBG("Requesting the file list of '%s'", list->getClientID());
		list->setActive(true);

		/*
		 * The whole share, named as the rootless "files.xml.bz2" in the file
		 * namespace, rather than asked for as a list.
		 *
		 * A list request names one directory and gets one directory: a peer
		 * that answers it to the letter sends that directory's immediate
		 * subdirectories, each marked Incomplete="1" and holding nothing, and
		 * browsing further means asking again for every folder opened. Our own
		 * upload side answers a list with the entire file list whatever was
		 * asked for, which is not something to expect of anyone else.
		 *
		 * Deliberately no ZL1: that is stream compression, and there is no
		 * decompressing counterpart to ZUpload on the receiving side yet. A
		 * bzip2 encoded list is a different matter - that is a file format,
		 * and QueueManager::onFilelistDownloaded() detects and unpacks it.
		 */
		ADC::Command* cmd = new ADC::Command(FOURCC('C','G','E','T'));
		cmd->addArgument("file");
		cmd->addArgument(ADC_INDEX_FILE_BZ2);
		cmd->addArgument("0");
		cmd->addArgument("-1");
		send(cmd);
		return;
	}

	QuickDC::QueueFile* qfile = request->getFile();
	if (!qfile || !qfile->getTTH())
	{
		QERR("A queued file without a TTH cannot be requested over ADC");
		queue->onRequestFailed(token.c_str());
		socket->disconnect();
		return;
	}

	/*
	 * Leaves first: they are what makes each chunk verifiable on its own, and
	 * they are only a few hundred bytes. Going without is not fatal, so a peer
	 * that refuses is not held against the download.
	 */
	if (!leavesAsked && !qfile->getLeaves() && !qfile->loadLeavesFromDisk())
	{
		QDBG("Asking for the leaf hashes of '%s'", qfile->getTTH());
		fetchingLeaves = true;
		leavesAsked = true;

		ADC::Command* cmd = new ADC::Command(FOURCC('C','G','E','T'));
		cmd->addArgument("tthl");
		std::string name("TTH/");
		name += qfile->getTTH();
		cmd->addArgument(name.c_str());
		cmd->addArgument("0");
		cmd->addArgument("-1");
		send(cmd);
		return;
	}

	uint64_t offset = 0;
	uint64_t length = 0;
	if (!queue->reserveChunk(qfile, request->getSource(), offset, length))
	{
		QDBG("Nothing left to fetch of '%s' from this peer", qfile->getLocalFilename());
		queue->onRequestFinished(token.c_str());
		socket->disconnect();
		return;
	}

	request->setReservation(offset, length);
	chunk_offset = offset;
	chunk_length = static_cast<int64_t>(length);

	const std::string tthpath = "TTH/" + std::string(qfile->getTTH());

	QDBG("Requesting %d bytes at offset %d of '%s'",
		static_cast<int>(length), static_cast<int>(offset), qfile->getLocalFilename());

	ADC::Command* cmd = new ADC::Command(FOURCC('C','G','E','T'));
	cmd->addArgument("file");
	cmd->addArgument(tthpath.c_str());
	cmd->addArgument(std::to_string(offset).c_str());
	cmd->addArgument(std::to_string(length).c_str());
	send(cmd);
}

void ADC::ClientSession::onGFI(const char*, uint32_t)
{
	if (upload_approved)
	{
		
	}
}

void ADC::ClientSession::onSTA(const char* code, const char* message)
{
	QDBG("The peer says '%s' (%s)", message ? message : "", code ? code : "");
	(void) message;

	if (!code || strlen(code) != 3 || strspn(code, "0123456789") != 3)
	{
		QDBG("Ignoring a status whose code is not three digits");
		return;
	}

	/* Severity 0 is informational and says nothing about our request. */
	if (code[0] == '0') return;

	/* A refused tthl costs the download only its leaves; the root still checks the whole file. */
	if (code[0] == '1' && fetchingLeaves && download_approved && !transfer)
	{
		QDBG("Going on without leaf hashes");
		fetchingLeaves = false;
		requestNextChunk();
		return;
	}

	/*
	 * Anything else means we are not getting what we asked for. Hand the chunk
	 * back and blame the source, which also makes the scheduler wait before
	 * trying it again - it may simply be out of upload slots.
	 */
	/* Also before approval: a peer refusing the token we dialled with ends that request now. */
	/* Not busy but without the file, which another minute will not change. */
	const bool unavailable = !strcmp(code + 1, "51");

	QuickDC::QueueManager* queue = getCore().queue;
	if (queue && !token.empty() && (download_approved || queue->lookupRequest(token.c_str())))
		queue->onRequestFailed(token.c_str(), unavailable);

	socket->disconnect();
}

void ADC::ClientSession::onRES()
{

}


/**
 * Client session started, we speak first
 */
void ADC::ClientSession::onStartClient()
{
	QDBG("onStartClient()");
	ADC::Command* cmd = new ADC::Command(FOURCC('C','S','U','P'));
	ADC::addSupportFlags(*cmd, true);

	send(cmd);
	state = StateProtocol;
}

/**
 * Server session started, we wait for our turn
 */
void ADC::ClientSession::onStartServer()
{
	QDBG("onStartServer()");
}


/*
 * A peer names its features once, in the CSUP the support exchange is made of,
 * and the set is kept for the life of the connection - so anything arriving
 * outside that exchange has nowhere to go but a table that only grows. A four
 * letter word costs seven bytes to send and a good deal more to hold, and ADC
 * has nothing like this many extensions to name.
 */
static constexpr size_t MAX_SUPPORT_FLAGS = 64;

void ADC::ClientSession::addSupport(const char* feature)
{
	if (!feature) return;

	if (state != StateNone && state != StateProtocol) return;
	if (extensions.size() >= MAX_SUPPORT_FLAGS) return;

	QDBG("Adding support for '%s'", feature);
	extensions.insert(feature);
}

bool ADC::ClientSession::supports(const char* feature)
{
	return feature && extensions.count(feature) != 0;
}

// connection cancelled/closed
void ADC::ClientSession::onTransferStopped(QuickDC::Transfer* which)
{
	QDBG("ADC::ClientSession::onTransferStopped()");

	/*
	 * Only ever the transfer that stopped. A connection can hold more than one over
	 * its life - a peer asking us for a file while we are downloading from it is
	 * enough - and releasing whatever we happen to be holding would delete an object
	 * the socket is still feeding. One that is not ours to hold any more is still
	 * ours to free.
	 */
	if (which && which != transfer)
	{
		QDBG("A transfer stopped that this connection has already moved on from");
		delete which;
		return;
	}

	if (!download_approved)
	{
		/* An upload finished; do nothing, just await a new request. */
		releaseTransfer();
		return;
	}

	QuickDC::Core* core = &getCore();
	QuickDC::QueueManager* queue = (core) ? core->queue : 0;

	/* Work out how it went before the transfer object goes away. */
	bool complete = (transfer && transfer->isFinished());
	bool wasFetchingLeaves = fetchingLeaves;
	fetchingLeaves = false;
	uint64_t offset = chunk_offset;
	uint64_t length = (chunk_length > 0) ? static_cast<uint64_t>(chunk_length) : 0;

	QuickDC::PendingRequest* request = (queue && !token.empty()) ? queue->lookupRequest(token.c_str()) : 0;

	/* A file list is not chunked, so it either arrived whole or not at all. */
	QuickDC::FilelistRequest* list = 0;
	if (request && request->getKind() == QuickDC::PendingRequest::KindFilelist)
		list = request->getFilelist();

	releaseTransfer();

	if (!queue || token.empty())
		return;

	if (list)
	{
		if (complete)
		{
			/* Shared with NMDC: unpack, read, and mine it for sources. */
			queue->onFilelistDownloaded(list, hubUrl(), remote_cid.empty() ? 0 : remote_cid.c_str());
			queue->onRequestFinished(token.c_str());
			queue->removeFilelistRequest(list);
		}
		else
		{
			QDBG("The file list did not arrive in full");
			queue->onRequestFailed(token.c_str());
		}

		socket->disconnect();
		return;
	}

	if (!request)
		return;

	QuickDC::QueueFile* qfile = request->getFile();

	if (wasFetchingLeaves)
	{
		if (complete && qfile && !qfile->getLeaves())
		{
			char* name = qfile->makeLeafFilename();
			if (name && Samurai::IO::File(leafPart).rename(std::string(name)))
				leafPart.clear();
			free(name);

			if (!qfile->loadLeavesFromDisk())
			{
				QDBG("The leaf hashes for '%s' were no use", qfile->getTTH());
				qfile->doubtSize();
			}
		}
		discardLeafPart();

		/* Either way, get on with the file itself. */
		requestNextChunk();
		return;
	}

	if (complete && length && !queue->verifyChunk(qfile, offset, length))
	{
		/*
		 * The bytes are on disk but do not match the tree, so this source gave
		 * us rubbish. Only this chunk is lost, which is the whole point of
		 * having the leaves.
		 */
		QERR("The chunk at %d of '%s' failed verification; discarding it",
			static_cast<int>(offset), qfile ? qfile->getLocalFilename() : "");

		queue->releaseChunk(qfile, offset, length);
		request->clearReservation();
		queue->onRequestFailed(token.c_str());
		socket->disconnect();
		return;
	}

	if (complete && length)
	{
		queue->commitChunk(qfile, offset, length);
		request = queue->lookupRequest(token.c_str());
		if (request) request->clearReservation();

		/*
		 * commitChunk() may have completed the file, in which case the queue
		 * has already dropped the entry and this request with it.
		 */
		if (!queue->lookupRequest(token.c_str()))
		{
			socket->disconnect();
			return;
		}

		/* Keep the connection and ask for the next piece. */
		requestNextChunk();
		return;
	}

	QDBG("The chunk at %d did not complete; handing it back", static_cast<int>(offset));
	if (length) queue->releaseChunk(qfile, offset, length);
	request->clearReservation();
	queue->onRequestFailed(token.c_str());
	socket->disconnect();
}

Samurai::IO::File* ADC::ClientSession::openQueuedLeaves(const char* tth, uint64_t& length)
{
	QuickDC::Core* core = &getCore();
	QuickDC::QueueManager* queue = (core) ? core->queue : 0;
	return (queue) ? queue->openLeafFile(tth, length) : 0;
}

Samurai::IO::File* ADC::ClientSession::openQueuedFile(const char* tth, uint64_t offset, int64_t length, uint64_t& servable)
{
	QuickDC::Core* core = &getCore();
	QuickDC::QueueManager* queue = (core) ? core->queue : 0;
	return (queue) ? queue->openVerifiedRange(tth, offset, length, servable) : 0;
}

void ADC::ClientSession::onGET(const char* fn, uint32_t type, uint64_t offset, int64_t length, bool compress)
{
	QDBG("Requested file: '%s' (type=%d), offset=%d, length=%d", fn, static_cast<int>(type), static_cast<int>(offset), static_cast<int>(length));

	if (!isEstablished())
	{
		QDBG("A file was asked for before the handshake finished; ignoring");
		return;
	}

	if (!upload_approved)
	{
		QDBG("Client requested a file to be sent, however no upload is approved. Ignoring request...");
		return;
	}
	
	/*
	 * One transfer at a time on a connection. A peer that asks for a file while
	 * something is already moving - which it may, since a connection can be
	 * authorised both ways at once - had the running transfer dropped where it
	 * stood, taking the download it belonged to with it. Refused as busy instead,
	 * which is what being busy is.
	 */
	if (transfer)
	{
		QDBG("A transfer is already running on this connection; refusing");
		ADC::Command* cmd = new ADC::Command(FOURCC('C','S','T','A'));
		cmd->addArgument(adc_status_code(ADC_STATUS_SEVERITY_ERROR, ADC_CODE_TRANSFER_SLOT_ERROR).c_str());
		cmd->addArgument(ADC_STR_TRANSFER_SLOT_ERROR);
		send(cmd);
		return;
	}

	/*
	 * And whatever the last request left behind, before this one takes the members
	 * over. Clearing 'file' on its own leaked it when it was ours.
	 */
	releaseTransfer();

	uint64_t internal_offset = 0; // Our internal file position (might differ from what we send).
	uint64_t internal_length = 0; // Our internal length (might differ from the file's length, when only a part of it is being transferred).

	QuickDC::Share::Manager* sharemgr = getCore().shares;
	QuickDC::Hash::Manager*   hashmgr = getCore().hash;
	QuickDC::TransferManager*  xfrmgr = getCore().transfers;

	QuickDC::Preferences* config = getCore().config;
	int slots = QuickDC::Settings::read(*config, QuickDC::Settings::Slots);
	bool slots_full = (slots > 0 && xfrmgr->countUploads() >= static_cast<size_t>(slots));

	if (type == FOURCC('l','i','s','t'))
	{
		QDBG("looking up files.xml");

		/*
		 * Plain, whatever the peer says it can read: a list response carries the
		 * XML itself, and the bzip2 form is a file that a peer fetches by name
		 * instead. ZLIG is stream compression, which is a different thing again
		 * and is asked for per transfer.
		 */
		file = sharemgr->getFile(ADC_INDEX_FILE);
		if (file) internal_length = file->size();
		ownsFile = file != nullptr;
		slots_full = false;
	}
	else if (type == FOURCC('t','t','h','l'))
	{
		if (strlen(fn) == 43 && FOURCC(static_cast<uint32_t>(fn[0]), static_cast<uint32_t>(fn[1]),
			static_cast<uint32_t>(fn[2]), static_cast<uint32_t>(fn[3])) == FOURCC('T','T','H','/'))
		{
			/* Leaves for a shared file live inside the hash cache, which the
			   hash manager owns; ours are a file of their own. */
			Samurai::IO::File* shared = sharemgr->getFileByTTH(&fn[4]);
			if (shared)
			{
				/* The cache is the hash manager's, but the handle onto it is
				   made for this request and nobody else will close it. */
				file = hashmgr->getLeafData(*shared, internal_offset, internal_length);
				if (file) ownsFile = true;
			}
			else
			{
				file = openQueuedLeaves(&fn[4], internal_length);
				if (file) ownsFile = true;
			}
		}

		slots_full = false;
	}
	else if (type == FOURCC('f','i','l','e'))
	{
		QDBG("looking up file: %s", fn);
		if (strlen(fn) == 43 && FOURCC(static_cast<uint32_t>(fn[0]), static_cast<uint32_t>(fn[1]),
			static_cast<uint32_t>(fn[2]), static_cast<uint32_t>(fn[3])) == FOURCC('T','T','H','/'))
		{
			file = sharemgr->getFileByTTH(&fn[4]);

			if (!file)
			{
				file = openQueuedFile(&fn[4], offset, length, internal_length);
				if (file) ownsFile = true;
			}

			// Disable slots check if file is small enough
			if (slots_full && file && file->size() < 65536)
				slots_full = false;

			/*
			 * And a bulletin board post whatever its size, up to the bound on how
			 * many of those may be in flight at once. A board is durable only
			 * because everyone who has read a post hands it on, so a reader turned
			 * away because somebody else is downloading a film is a board that
			 * stops working under exactly the load that makes it worth having.
			 * What keeps that affordable is the hub's own limit on how large a post
			 * may be, which is why these two numbers are chosen together.
			 */
			if (slots_full && file && sharemgr->mayServeWithoutSlot(&fn[4], xfrmgr))
				slots_full = false;
		}
		else
		{
			// NOTE: I think this is wrong from the specification's point of view.
			//       These should really be fetched as a 'list' type (see above).
			const std::string_view name(fn ? fn : "");
			if (name == ADC_INDEX_FILE || name == ADC_INDEX_FILE_BZ2)
			{
				file = sharemgr->getFile(fn);
				ownsFile = file != nullptr;
				slots_full = false;
			}
		}
	
	} else {
		QDBG("Unexpected GET type: %x type, expected %x or %x.", type,  FOURCC('l','i','s','t'),  FOURCC('f','i','l','e'));
	}
	
	if (slots_full)
	{
		QDBG("Upload slot not available\n");
		ADC::Command* cmd = new ADC::Command(FOURCC('C','S','T','A'));
		cmd->addArgument(adc_status_code(ADC_STATUS_SEVERITY_ERROR, ADC_CODE_TRANSFER_SLOT_ERROR).c_str());
		cmd->addArgument(ADC_STR_TRANSFER_SLOT_ERROR);
		send(cmd);
		return;
	}
		
	if (file)
	{
		QDBG("Found file");

		if (!internal_length) internal_length = file->size();

		/*
		 * Only the region the lookup named may go out. The leaves of a shared
		 * file are one record inside the hash cache, and that cache holds the
		 * local path, size and time of every file ever hashed - so an offset
		 * reaching past the record hands the peer the rest of it.
		 */
		if (offset > internal_length)
		{
			QDBG("Asked for %d of '%s', which is past what there is to send", static_cast<int>(offset), fn);
			sendFileError();
			return;
		}

		/* Taken away from the bound rather than added to the offset, so that a
		   length near the top of the range cannot wrap past the very bound it
		   is being measured against. */
		const uint64_t available = internal_length - offset;
		chunk_length = (length < 0 || static_cast<uint64_t>(length) > available)
			? static_cast<int64_t>(available)
			: length;

		if (chunk_length <= 0)
		{
			QDBG("Nothing of '%s' left to send at %d", fn, static_cast<int>(offset));
			sendFileError();
			return;
		}

		chunk_offset = internal_offset + offset;

		ADC::Command* cmd = new ADC::Command(FOURCC('C','S','N','D'));
		switch (type)
		{
			case FOURCC('l','i','s','t'):
				cmd->addArgument("list");
				break;
				
			case FOURCC('t','t','h','l'):
				cmd->addArgument("tthl");
				break;
				
			case FOURCC('f','i','l','e'):
				cmd->addArgument("file");
				break;
			
			default:
				return;
		}
		
		cmd->addArgument(fn);
		cmd->addArgument(std::to_string(offset).c_str());
		cmd->addArgument(std::to_string(static_cast<uint64_t>(chunk_length)).c_str());
		if (compress)
		{
			cmd->addArgument("ZL", "1");
		}
		
		send(cmd);
		
		if (compress)
			transfer = new QuickDC::ZUpload(xfrmgr, this, proxy->socket, file, chunk_offset, chunk_length);
		else
			transfer = new QuickDC::Upload(xfrmgr, this, proxy->socket, file, chunk_offset, chunk_length);
	}
	else
	{
		QDBG("File not found");
		sendFileError();
	}
}

void ADC::ClientSession::onSND(const char* filename, uint32_t type, uint64_t offset, int64_t length, bool compressed)
{
	QDBG("Receiving file (ADCSND): '%s', offset=%d, length=%d", filename, static_cast<int>(offset), static_cast<int>(length));
	(void) filename;

	QuickDC::Core* core = &getCore();
	QuickDC::QueueManager* queue = (core) ? core->queue : 0;
	QuickDC::TransferManager* xfrmgr = (core) ? core->transfers : 0;

	if (!isEstablished() || !download_approved || !queue || !xfrmgr || token.empty())
	{
		QERR("Unexpected ADCSND; no download is in progress on this connection");
		return;
	}

	if (compressed)
	{
		/*
		 * We never ask for ZL1, because there is no decompressing counterpart
		 * to ZUpload yet. A peer that sends it anyway is not something we can
		 * read, so do not pretend otherwise by writing the raw stream to disk.
		 */
		QERR("The peer sent a compressed stream, which is not supported");
		queue->onRequestFailed(token.c_str());
		socket->disconnect();
		return;
	}

	QuickDC::PendingRequest* request = queue->lookupRequest(token.c_str());
	if (!request)
	{
		QERR("ADCSND for a token we no longer know about ('%s')", token.c_str());
		socket->disconnect();
		return;
	}

	if (length <= 0)
	{
		QERR("The peer offered a nonsensical length (%d)", static_cast<int>(length));
		queue->onRequestFailed(token.c_str());
		socket->disconnect();
		return;
	}

	/* Neither has a chunk to be held to, so what it may be at most is. */
	uint64_t most = UINT64_MAX;
	if (request->getKind() == QuickDC::PendingRequest::KindFilelist)
		most = std::string_view(filename ? filename : "").ends_with(".bz2")
			? QUICKDC_FILELIST_MAX_PACKED : QUICKDC_FILELIST_MAX_PLAIN;
	else if (type == FOURCC('t','t','h','l') && request->getFile())
		most = QuickDC::LeafHashes::mostBytesFor(request->getFile()->getSize());

	if (static_cast<uint64_t>(length) > most)
	{
		QERR("The peer offered %llu bytes where there can be no more than %llu",
			static_cast<unsigned long long>(length), static_cast<unsigned long long>(most));
		queue->onRequestFailed(token.c_str());
		socket->disconnect();
		return;
	}

	/* There should be nothing running, but make sure before replacing it. */
	releaseTransfer();

	/*
	 * What was asked for decides this, not what the answer calls itself: the
	 * whole share is fetched as a file, and a peer answering an older style
	 * list request is sending the same thing under another name.
	 */
	if (request->getKind() == QuickDC::PendingRequest::KindFilelist)
	{
		QuickDC::FilelistRequest* list = request->getFilelist();
		if (!list)
		{
			QERR("The peer sent a file list we did not ask for");
			queue->onRequestFailed(token.c_str());
			socket->disconnect();
			return;
		}

		file = new Samurai::IO::File(list->getTempFilename());
		ownsFile = true;

		/* Start from scratch; a list is not resumable. */
		Samurai::IO::File(list->getTempFilename()).remove();

		chunk_offset = 0;
		chunk_length = length;
		request->setReservation(0, static_cast<uint64_t>(length));

		QuickDC::Download* download = new QuickDC::Download(xfrmgr, this, proxy->socket, file, 0, length);
		transfer = download;
		watchForStall();
		state = StateData;
		proxy->handOverTo(download);
		return;
	}

	if (type == FOURCC('t','t','h','l'))
	{
		QuickDC::QueueFile* qfile = request->getFile();
		if (!fetchingLeaves || !qfile)
		{
			QDBG("Ignoring an unsolicited tthl response");
			return;
		}

		char* name = qfile->makeLeafFilename();
		if (!name)
		{
			fetchingLeaves = false;
			requestNextChunk();
			return;
		}

		discardLeafPart();
		leafPart = std::string(name) + "." + token;
		free(name);

		Samurai::IO::File(leafPart).remove();
		file = new Samurai::IO::File(leafPart);
		ownsFile = true;

		chunk_offset = 0;
		chunk_length = length;

		QuickDC::Download* download = new QuickDC::Download(xfrmgr, this, proxy->socket, file, 0, length);
		transfer = download;
		watchForStall();
		state = StateData;
		proxy->handOverTo(download);
		return;
	}

	/* type == file */
	QuickDC::QueueFile* qfile = request->getFile();
	if (!qfile)
	{
		QERR("The peer sent file data we did not ask for");
		queue->onRequestFailed(token.c_str());
		socket->disconnect();
		return;
	}

	/*
	 * A peer is allowed to answer with less than we asked for, but not with
	 * something outside the chunk we reserved - that would corrupt ranges we
	 * have already accounted for, or that someone else is fetching.
	 */
	if (!request->haveReservation()
		|| offset != request->getReservedOffset()
		|| static_cast<uint64_t>(length) > request->getReservedLength())
	{
		QERR("The peer answered with %d bytes at %d, which is not the chunk we reserved",
			static_cast<int>(length), static_cast<int>(offset));
		queue->onRequestFailed(token.c_str());
		socket->disconnect();
		return;
	}

	file = new Samurai::IO::File(qfile->getTempFilename());
	ownsFile = true;

	chunk_offset = offset;
	chunk_length = length;

	/*
	 * Hold the request to what the peer actually promised, which may be less
	 * than we reserved. The reservation in the chunk map still covers the
	 * larger range; committing the shorter one hands the remainder back.
	 */
	request->setReservation(offset, static_cast<uint64_t>(length));

	QuickDC::Download* download = new QuickDC::Download(xfrmgr, this, proxy->socket, file, offset, length);
	transfer = download;
	watchForStall();
	state = StateData;
	proxy->handOverTo(download);
}

void ADC::ClientSession::EventHostLookup(const Samurai::IO::Net::Socket*) { }
void ADC::ClientSession::EventHostFound(const Samurai::IO::Net::Socket*) { }

void ADC::ClientSession::EventConnecting(const Samurai::IO::Net::Socket* sock)
{
	/* Asked inside the log call, because getAddress() answers null until there is
	   a peer - and a socket that is still connecting may never get one. */
	QDBG("Connecting to %s", sock && sock->getAddress()
		? sock->getAddress()->toString().c_str() : "(unknown)");
	(void) sock;
}

void ADC::ClientSession::EventConnected(const Samurai::IO::Net::Socket*)
{
	const ADC::PeerRole role = ADC::peerRole(dial);
	isClient = role.speaksFirst;
	connected = true;
	manager->add(this);
	setHandshakeDeadline(std::chrono::seconds(QUICKDC_PEER_HANDSHAKE_SECONDS));

	if (!secure)
	{
		if (isClient) onStartClient(); else onStartServer();
		return;
	}

	/*
	 * The peer asked for ADCS, so nothing may be sent in the clear: TLS comes
	 * up first and the protocol starts from EventTLSConnected(). Same shape as
	 * ADC::HubSession::EventConnected().
	 */
	QDBG("Peer wants ADCS; starting the TLS handshake");

	/* A peer's certificate is vouched for by the keyprint the hub published for
	   them, checked in EventTLSConnected(), and by nothing a CA ever signed. */
	socket->TLSsetAllowUntrusted(true);
	if (!socket->TLSInitialize(role.tlsServer))
	{
		QERR("Unable to initialize TLS for the peer connection");
		traversalFailed("TLS could not be set up");
		abandonDownload();
		manager->remove(this);
		return;
	}
	socket->TLSsendHandshake();
}

void ADC::ClientSession::EventTLSConnected(const Samurai::IO::Net::Socket*)
{
	QDBG("TLS established with the peer");

	/*
	 * KEYP: the hub told us which certificate this peer holds, and it did so
	 * over a connection we had already verified. Anything else answering here
	 * is not the peer we asked for, so nothing may be said to it.
	 */
	if (expected_keyprint)
	{
		std::string actual;

		if (!QuickDC::Keyprint::ofPeer(socket.get(), actual)
			|| !QuickDC::Keyprint::equals(expected_keyprint->c_str(), actual.c_str()))
		{
			QERR("Crypto error: the peer's certificate does not match the keyprint "
			     "the hub published for them; aborting");
			socket->disconnect();
			return;
		}

		QDBG("The peer's certificate matches the keyprint the hub published");
	}

	if (secure && isClient) onStartClient();
}

void ADC::ClientSession::EventTLSDisconnected(const Samurai::IO::Net::Socket*)
{
	QDBG("TLS shut down on the peer connection");
}

/**
 * The connection is going away. Anything we reserved but did not receive has
 * to go back to the queue, or that range of the file would be blocked for the
 * rest of the run.
 */
void ADC::ClientSession::abandonDownload()
{
	if (!download_approved || token.empty()) return;

	QuickDC::Core* core = &getCore();
	QuickDC::QueueManager* queue = (core) ? core->queue : 0;
	if (!queue) return;

	QuickDC::PendingRequest* request = queue->lookupRequest(token.c_str());
	if (!request) return;

	/*
	 * A transfer that ran to completion has already been dealt with in
	 * onTransferStopped(), which drops the request; getting here with one
	 * still registered means it did not finish.
	 */
	QDBG("Abandoning the download for token '%s'", token.c_str());
	queue->onRequestFailed(token.c_str());
}

void ADC::ClientSession::EventTimeout(const Samurai::IO::Net::Socket*)
{
	QDBG("Peer timeout");
	traversalFailed("the connection timed out");
	abandonDownload();
	manager->remove(this);
}

void ADC::ClientSession::EventDisconnected(const Samurai::IO::Net::Socket*)
{
	QDBG("Disconnected from peer");
	traversalFailed("the connection closed before the handshake");
	abandonDownload();
	manager->remove(this);
}

void ADC::ClientSession::EventDataAvailable(const Samurai::IO::Net::Socket*)
{
	if (transfer && transfer->isDownload())
	{
		receivedSinceCheck = true;
		transfer->exec();
	}
	else
	{
		proxy->read();
	}
}

void ADC::ClientSession::EventCanWrite(const Samurai::IO::Net::Socket*)
{
#ifdef DATADUMP
	QDBG("DC::Connection is ready to write");
#endif
	if (transfer && transfer->isUpload())
	{
		transfer->exec();
	}
	else
	{
		proxy->write();
	}
}

void ADC::ClientSession::EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError error, const char* msg)
{
	if (dial != ADC::PeerDial::Out && !connected
		&& error == Samurai::IO::Net::SocketError::ConnectionRefused)
	{
		/* Spread, so two ends refusing each other do not stay in step. */
		uint8_t jitter = 0;
		if (!Samurai::Util::secureRandom(&jitter, 1)) jitter = 0;
		QDBG("Traversal dial refused; dialling again");
		redial = std::make_unique<Samurai::Timer>(getCore().loop(), this,
			std::chrono::milliseconds(50 + jitter), true);
		return;
	}

	/*
	 * What the peer is told is a status code and a phrase of ours. 'msg' is the C
	 * library's text for our own errno, and it went out in a DSTA relayed through
	 * the hub - telling whoever asked for this connection what this host's
	 * operating system is and what state it is in. The code is what the peer needs
	 * to know the connection it asked for is not happening; the errno is not.
	 */
	QERR("Peer connection failed with socket error %d: %s",
		static_cast<int>(error), msg ? msg : "no detail given");

	/*
	 * And told at all only while the connection is still being made. The code means
	 * that a direct connection could not be established, so a connection that got as
	 * far as both sides naming themselves has nothing to report under it however it
	 * ends afterwards - a peer that closes once it has what it asked for ends the
	 * stream, and on some systems ends it with a reset, which arrives here as an
	 * error like any other.
	 *
	 * Sending it anyway is not merely noise. It reaches the peer through the hub as a
	 * fatal status against the token of a transfer that has already finished, which
	 * says the download it just completed failed; and the peer is the one party that
	 * already knows what became of its own end of the connection.
	 */
	/* Not for a traversal: each end's dial fails on its own and each says so. */
	if (hubsession && !isEstablished() && dial == ADC::PeerDial::Out)
		hubsession->sendPeerError(remote_sid.empty() ? 0 : remote_sid.c_str(),
			adc_status_code(ADC_STATUS_SEVERITY_FATAL, ADC_CODE_PROTOCOL_CONNECT_ERROR).c_str(),
			ADC_STR_CONNECTION_FAILED, token.empty() ? 0 : token.c_str(), ADC_COMPLIANCE);

	traversalFailed(msg && *msg ? msg : "socket error");
	abandonDownload();
	manager->remove(this);
}


