/*
 * Copyright (C) 2001-2008 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include <map>

#include "quickdc.h"
#include "network/commandparser.h"
#include "network/transfer.h"
#include "network/dc/hubcommands.h"
#include "network/dc/clientcommands.h"
#include "network/dc/dccommandparser.h"
#include "network/dc/dccommandproxy.h"
#include <samurai/io/net/socket.h>

#define READ_BUF_SIZE 65536

DC::CommandProxy::CommandProxy(std::shared_ptr<Samurai::IO::Net::Socket> socket, DC::ClientSession* session) : QuickDC::CommandProxy(std::move(socket)), client(true), closed(false), handover(0)
{
	new DC::ClientKey(this, session);
	new DC::ClientGet(this, session);
	new DC::ClientLock(this, session);
	new DC::ClientSend(this, session);
	new DC::ClientError(this, session);
	new DC::ClientFailed(this, session);
	new DC::ClientMyNick(this, session);
	new DC::ClientSupports(this, session);
	new DC::ClientMaxedOut(this, session);
	new DC::ClientDirection(this, session);
	new DC::ClientExtADCGET(this, session);
	new DC::ClientExtADCSND(this, session);
	new DC::ClientFileLength(this, session);
	new DC::ClientGetListLen(this, session);
	new DC::ClientExtGetZBlock(this, session);
}

DC::CommandProxy::CommandProxy(std::shared_ptr<Samurai::IO::Net::Socket> socket, DC::HubSession* session) : QuickDC::CommandProxy(std::move(socket)), client(false), closed(false), handover(0)
{
	new DC::To(this, session);
	new DC::Quit(this, session);
	new DC::Hello(this, session);
	new DC::UserIP(this, session);
	new DC::Search(this, session);
	new DC::SearchResultParser(this, session);
	new DC::MyINFO(this, session);
	new DC::OpList(this, session);
	new DC::HubName(this, session);
	new DC::HubTopic(this, session);
	new DC::GetPass(this, session);
	new DC::BadPass(this, session);
	new DC::LoggedIn(this, session);
	new DC::NickList(this, session);
	new DC::Supports(this, session);
	new DC::ForceMove(this, session);
	new DC::HubIsFull(this, session);
	new DC::LockParser(this, session);
	new DC::PublicChat(this, session);
	new DC::ActionChat(this, session);
	new DC::UserCommand(this, session);
	new DC::ConnectToMe(this, session);
	new DC::ValidateDenied(this, session);
	new DC::RevConnectToMe(this, session);
}


DC::CommandProxy::~CommandProxy() {
	clearParsers();
}

/**
 * This will parse the connection stream from 
 * a DC server (either HUB or p2p connection) and
 * figure out what is a command, and what is not. 
 * A command is handed off to the apropriate parser,
 * that will take care of the details of it.
 */ 
void DC::CommandProxy::invoke(const char* command, size_t length) {
	QNET("recv[%d]: '%s'", socket->getFD(), command);

	/**
	 * In the command line, isolate the command name 
	 * and lookup a handler for it.
	 */
	size_t sep = 0;
	for (size_t i = 0; i < length; i++) {
		if (command[i] == ' ') {
			sep = i;
			break;
		}
	}
	if (sep == 0) sep = length;
	if (sep == 0) return;

	/**
	 * Call the command handler, or the fallback handler
	 * if one doesn't exist.
	 */
	char* cmd = strndup(command, sep);
	
	if (mapper.count(cmd) > 0) {
		if (!mapper[cmd]->invoke(command, length)) {
			defaultHandler(command);
		}
		
	} else {
		// check for chat, which is no command, but a special case.
		if (!client) {
			if (cmd[0] == '<') mapper["PublicChat"]->invoke(command, length);
			else if (cmd[0] == '*') mapper["ActionChat"]->invoke(command, length);
			else defaultHandler(cmd);
		} else {
			defaultHandler(cmd);
		}
	}
	free(cmd);
}

void DC::CommandProxy::send(Command* cmd)
{
	queue.push(cmd);
}

bool DC::CommandProxy::write()
{
	queue.lock();
	
	bool ok = true;
	bool more = true;
	while (more && queue.getQueueSize())
	{
		QuickDC::QueuedCommand* qcmd = queue.first();
		const char* command = qcmd->getRawCommand();
		size_t size    = qcmd->getSize();
		size_t offset  = qcmd->getOffset();
		size_t toSend  = size-offset;

		LOG_NET("send", socket->getFD(), command, toSend);
		
		ssize_t sent = socket->write(&command[offset], toSend);
		
		if (sent == -1)
		{
			ok = false;
			more = false;
			break;
		}
	
		qcmd->setOffset(offset + sent);
	
		// FIXME: toSend
		if (static_cast<size_t>(sent) < toSend)
		{
			socket->toggleWriteNotifier(true);
			more = false;
		}
		else
		{
			queue.pop();
			delete qcmd;
		}
	}

	if (ok)
	{
		if (!queue.getQueueSize())
		{
			socket->toggleWriteNotifier(false);
		}
		
		queue.flush();
	}
	
	queue.unlock();
	return ok;
}

bool DC::CommandProxy::read()
{
	/* Per thread: two cores on two threads read at once, and shared scratch hands one the other's bytes. */
	thread_local char buf[READ_BUF_SIZE+1] = {0,};
	size_t n = 0;
	std::error_code ec;
	switch (socket->read(buf, READ_BUF_SIZE, n, ec))
	{
		case Samurai::IO::ReadResult::Ok:
			break;

		/* Nothing to parse; the socket reports again when there is. */
		case Samurai::IO::ReadResult::WouldBlock:
		case Samurai::IO::ReadResult::EndOfFile:
			return true;

		case Samurai::IO::ReadResult::Error:
			return false;
	}
	readbuffer->append(buf, n);
	size_t split = readbuffer->find('|');
	while (split != Samurai::IO::Buffer::npos)
	{
		if (!split)
		{
			readbuffer->remove(1);
			split = readbuffer->find('|');
			continue;
		}

		/* Refused before it is parsed, so the offending bytes are never acted on. */
		if (split > QuickDC::MAX_COMMAND_LINE)
			return dropOverlongLine();

		const std::string command = readbuffer->copyRange(0, split); // excludes the pipe
		readbuffer->remove(split+1);

		/* The handlers read a command as a C string while counting its bytes, and the
		   two disagree from a NUL on. Nothing in NMDC carries one. */
		if (command.find('\0') == std::string::npos)
			invoke(command.c_str(), split);

		/* A handler dropped the connection; the rest of the packet is not ours
		   to act on any more. */
		if (closed || handover) break;

		split = readbuffer->find('|');
	}

	/* Nothing has terminated the command that is still buffered, and it is
	   already longer than one may be. */
	if (!closed && !handover && readbuffer->size() > QuickDC::MAX_COMMAND_LINE)
		return dropOverlongLine();

	if (handover)
	{
		QuickDC::Download* download = handover;
		handover = 0;

		const size_t left = readbuffer->size();
		if (left && !closed)
		{
			const std::string data = readbuffer->copyRange(0, left);
			readbuffer->remove(left);
			download->pushPending(data.data(), left);

			/* It may all be here, with no further read event coming. May finish and
			   delete the transfer. */
			download->exec();
		}
	}

	return !closed;
}

void DC::CommandProxy::handOverTo(QuickDC::Download* download)
{
	handover = download;
}

/*
 * Neither NMDC nor the buffer holding it bounds a command, and the buffer doubles
 * as it grows - so without a ceiling a peer decides how much memory we hold on
 * its behalf simply by never sending a pipe.
 */
bool DC::CommandProxy::dropOverlongLine()
{
	QERR("NMDC command longer than %zu bytes; closing connection",
		QuickDC::MAX_COMMAND_LINE);
	readbuffer->clear();
	close();
	return false;
}


void DC::CommandProxy::close() {
	/* getAddress() is an InetAddress, not a string; "%s" walked the object. It is
	   also null once the peer has gone, which is the ordinary way to arrive here. */
	QDBG("DC::CommandProxy() - closing socket (remote=%s:%d)",
		socket->getAddress() ? socket->getAddress()->toString().c_str() : "(unknown)",
		socket->getPort());
	closed = true;
	socket->disconnect();
}

void DC::CommandProxy::connect() {
	socket->connect();
}

void DC::CommandProxy::defaultHandler(const char* command) {
	QDBG("UNHANDLED: '%s'", command);
	(void) command;
}


void DC::CommandProxy::registerParser(const char* cmd, DC::CommandParser* parser) {
	mapper.insert(std::pair<const char*, DC::CommandParser*>(cmd, parser));
}

void DC::CommandProxy::clearParsers() {
	while (mapper.size()) {
		DC::CommandParser* parser = (*mapper.begin()).second;
		mapper.erase(mapper.begin());
		delete parser;
	}
}

