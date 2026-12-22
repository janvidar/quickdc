/*
 * Copyright (C) 2001-2008 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "quickdc.h"
#include <stdio.h>
#include <string>
#include <string_view>
#include <stdlib.h>
#include "network/dc/clientcommands.h"

#define FOURCC(a, b, c, d) (static_cast<uint32_t>( static_cast<uint32_t>(a) << 24 | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(c) << 8) | static_cast<uint32_t>(d)))

/**
 * $MyNick something
 */
bool DC::ClientMyNick::ClientMyNick::invoke(const char* data, size_t length) {
	if (length < 8) return false;
	const char* nick = &data[8];
	session->onNick(nick);
	return true;
}


/**
 * $Lock somelock Pk=data
 * Pk is never used, but could probably be used to get client version data.
 */
bool DC::ClientLock::ClientLock::invoke(const char* data, size_t length) {
	if (length < 12) return false;
	const char* split = strstr(data, " Pk="); // FIXME: Make sure we find the last occurence!
	if (!split || split < &data[6]) return false;
	const char* pk = &split[4];
	char* lock = strndup(&data[6], &split[0]-&data[6]);
	session->onLock(lock, pk);
	free(lock);
	return true;
}

/**
 * $Key data -- remote user sent a key, let's validate it before we continue.
 */
bool DC::ClientKey::ClientKey::invoke(const char* data, size_t length) {
	if (length < 5) return false;
	const char* key = &data[5];
	session->onKey(key);
	return true;
}

/**
 * This is the direction the other party is trying to negotiate.
 * $Direction (Upload|Download) (1-32767)
 */
bool DC::ClientDirection::ClientDirection::invoke(const char* data, size_t length) {
	if (!data || length < 19) return false;
	int priority;
	bool upload;
	const char* split = strrchr(data, ' ');
	if (!split) return false;

	/* The direction runs from the end of "$Direction " to the end of the line,
	   and the line is only as long as the peer sent. */
	const std::string_view direction(&data[11], length - 11);

	if (direction.starts_with("Upload")) upload = true;
	else if (direction.starts_with("Download")) upload = false;
	else return false;
	
	priority = Samurai::Util::Convert::to_int32(&split[1]);
	if (priority < 1 || priority > 32767) return false;
	
	session->onDirection( (upload) ? DC::ClientSession::DirUpload : DC::ClientSession::DirDownload, priority);
	return true;
}

/**
 * $Error somestring
 */
bool DC::ClientError::ClientError::invoke(const char* data, size_t length) {
	if (length < 7) return false;
	const char* message = &data[7];
	session->onError(message);
	return true;
}

/**
 * $FileLength size
 */
bool DC::ClientFileLength::ClientFileLength::invoke(const char* data, size_t length) {
	if (length < 12) return false;
	uint64_t size = Samurai::Util::Convert::to_int64(&data[12]);
	session->onFileSize(size);
	return true;
}

/**
 * $MaxedOut (no params) -- other party does not have any free slots available
 */
bool DC::ClientMaxedOut::ClientMaxedOut::invoke(const char*, size_t) {
	session->onMaxedOut();
	return true;
}

/**
 * $GetListLen (no params) -- requested the length of MyList.DcLst
 * Note: this is a compatibility function for NMDC only, never used by QuickDC
 */
bool DC::ClientGetListLen::ClientGetListLen::invoke(const char*, size_t) {
	session->onGetListLen();
	return true;
}

/**
 * $Get filename$(offset+1)
 * Or when CHUNK is enabled: 
 * $Get filename$(offset+1)$length
 *
 * FIXME: Does this mean that if CHUNK is available we are guaranteed to see the enhanced $Get?
 */
bool DC::ClientGet::ClientGet::invoke(const char* data, size_t length) {
	if (length < 8) return false;
	
	const std::string_view request(&data[5], length - 5);

	const size_t last = request.rfind('$');
	if (last == std::string_view::npos) return false;

	/* The one before it, where there are two: a plain $Get from a peer that has CHUNK
	   has only the offset. */
	const size_t first = session->supports("CHUNK") && last
		? request.rfind('$', last - 1) : std::string_view::npos;
	const bool chunked = first != std::string_view::npos;

	const std::string filename(request.substr(0, chunked ? first : last));
	const std::string from(chunked ? request.substr(first + 1, last - first - 1) : request.substr(last + 1));

	const int64_t start = Samurai::Util::Convert::to_int64(from); // counted from 1
	const int64_t wanted = chunked ? Samurai::Util::Convert::to_int64(std::string(request.substr(last + 1))) : -1;
	if (start < 1) return false;

	session->onGet(filename.c_str(), static_cast<uint64_t>(start - 1), wanted);
	return true;
}

/**
 * $Supports -- list of supported extensions
 */
bool DC::ClientSupports::ClientSupports::invoke(const char* data, size_t length) {
	if (length < 10) return false;

	const char* start = &data[10];
	const char* split;
	while ((split = strchr(&start[0], ' ')) != 0) {
		char* feature = strndup(&start[0], &split[0]-&start[0]);
		session->addSupport(feature);
		free(feature);
		start = &split[1];
	}

	/*
	 * The last feature has no space after it. DC++ happens to leave a trailing
	 * one, so what the loop above misses is whatever a peer that does not sends
	 * last - which is the whole of its list if it names a single extension.
	 */
	if (*start) session->addSupport(start);

	return true;
}

/**
 * $Send (no params) -- start transmitting file
 */
bool DC::ClientSend::ClientSend::invoke(const char*, size_t) {
	session->onSend();
	return true;
}

/**
 * $Failed message -- used when a file does not exist, as a response to $Get
 */
bool DC::ClientFailed::ClientFailed::invoke(const char* data, size_t length) {
	if (length < 8) return false;
	const char* message = &data[8];
	session->onError(message);
	return true;
}

/**
 * $GetZBlock [offset] [length] [filename]
 *
 * Quirks: If length is -1, this means until EOF.
 * Must answer: "$Sending [bytes]|[compressed data]"
 *          or: "$Failed [reason]|
 */
bool DC::ClientExtGetZBlock::ClientExtGetZBlock::invoke(const char* data, size_t length) {
	if (length < 15) return false;
	const char* split1 = strchr(&data[11], ' ');
	if (!split1) return false;
	
	const char* split2 = strchr(&split1[1], ' ');
	if (!split2) return false;
	
	char* offset = strndup(&data[11], &split1[0]-&data[11]);
	char* len = strndup(&split1[1], &split2[0]-&split1[1]);
	const char* filename = &split2[1];

	// FIXME: handle these
	session->onGetZBlock(filename, 0, -1);

	free(offset);
	free(len);

	return true;
}

/**
 * $ADCGET
 * $ADCGET {type} filename offset length [ZL1]
 *
 * type must be one of:
 * - file
 * - list
 * - tthl
 *
 * Notes:
 * - The ZL1 is optional and might not be set at all.
 * - The filename might contain spaces, so we need to parse backwards.
 *
 * Examples:
 * - "$ADCGET list / 0 -1 ZL1"
 * - "$ADCGET list / 0 -1"
 * - "$ADCGET file /files.xml 0 -1"
 * - "$ADCGET tthl TTH/PPUROLR2WSYTGPLCM3KV4V6LJC36SCTFQJFDJKA 0 -1"
 */
bool DC::ClientExtADCGET::ClientExtADCGET::invoke(const char* data_, size_t length) {
	if (!data_ || length < 18) return false;

	uint32_t type = FOURCC(data_[8], data_[9], data_[10], data_[11]);

	switch (type) {
		case FOURCC('f','i','l','e'):
		case FOURCC('l','i','s','t'):
		case FOURCC('t','t','h','l'):
		case FOURCC('t','t','h','1'):   /* what older QuickDC documented */
			break;
		default:
			return false;
	}

	char* data = strdup(data_);
	char* split = 0;
	bool zl1 = false;
	uint64_t offset = 0;
	int64_t len = 0;

	// Check for ZL1 (zlib transfer)
	split = strrchr(data, ' ');
	if (!split || strlen(split) < 2) { free(data); return false; }
	if (std::string_view(split).starts_with(" ZL1")) {
		zl1 = true;
		split[0] = '\0';
		split = strrchr(data, ' ');
	}

	// Extract chunk length
	if (!split)split = strrchr(data, ' ');
	len = Samurai::Util::Convert::to_int64(&split[1]);
	split[0] = '\0';
	split = strrchr(data, ' ');

	// Extract the offset
	if (!split) { free(data); return false; }
	offset = Samurai::Util::Convert::to_uint64(&split[1]);
	split[0] = '\0';

	/* Borrowed by the session, so it can stay where it is in 'data'. */
	const char* filename = &data[13];


	QDBG("ADCGET: filename='%s', offset='%llu', length='%lld', type=%d", filename,
		static_cast<unsigned long long>(offset), static_cast<long long>(len), static_cast<int>(type));
	session->onADCGet(filename, type, offset, len, zl1);
	
	free(data);
	return true;	
}

/**
 * Syntax: exactly like $ADCGET.
 */
bool DC::ClientExtADCSND::ClientExtADCSND::invoke(const char* data_, size_t length) {
	if (!data_ || length < 18) return false;

	uint32_t type = FOURCC(data_[8], data_[9], data_[10], data_[11]);

	switch (type) {
		case FOURCC('f','i','l','e'):
		case FOURCC('l','i','s','t'):
		case FOURCC('t','t','h','l'):
		case FOURCC('t','t','h','1'):   /* what older QuickDC documented */
			break;
		default:
			return false;
	}

	char* data = strdup(data_);
	char* split = 0;
	bool zl1 = false;
	uint64_t offset = 0;
	int64_t len = 0;

	// Check for ZL1 (zlib transfer)
	split = strrchr(data, ' ');
	if (!split || strlen(split) < 2) { free(data); return false; }
	if (std::string_view(split).starts_with(" ZL1")) {
		zl1 = true;
		split[0] = '\0';
		split = strrchr(data, ' ');
	}

	// Extract chunk length
	if (!split)split = strrchr(data, ' ');
	len = Samurai::Util::Convert::to_int64(&split[1]);
	split[0] = '\0';
	split = strrchr(data, ' ');

	// Extract the offset
	if (!split) { free(data); return false; }
	offset = Samurai::Util::Convert::to_uint64(&split[1]);
	split[0] = '\0';

	/* Borrowed by the session, so it can stay where it is in 'data'. */
	const char* filename = &data[13];


	QDBG("ADCSND: filename='%s', offset='%llu', length='%lld', type=%d", filename,
		static_cast<unsigned long long>(offset), static_cast<long long>(len), static_cast<int>(type));
	session->onADCSend(filename, type, offset, len, zl1);
	
	free(data);
	return true;	
}

// eof
