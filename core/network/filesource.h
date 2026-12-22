/*
 * Copyright (C) 2001-2010 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_FILESOURCE_H
#define HAVE_QUICKDC_FILESOURCE_H

#include "quickdc.h"
#include <string.h>
#include <stdlib.h>
#include <samurai/timestamp.h>
#include "network/chunkmap.h"
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/** A source is forgotten after this many consecutive failures. */
#define QUICKDC_SOURCE_MAX_RETRIES 50

/** How long to leave a source alone after it failed us. */
#define QUICKDC_SOURCE_RETRY_INTERVAL 60

/** A source is forgotten when we have not seen it for this long (30 days). */
#define QUICKDC_SOURCE_MAX_AGE (30*24*60*60)

namespace QuickDC {

/** The hubs a peer was asked through without ever connecting. */
class HubsTried {
	public:
		void add(const std::string& hub);
		bool contains(std::string_view hub) const;
		void clear() { hubs.clear(); }

	private:
		std::vector<std::string> hubs;
};

/**
 * A file source is basically a source for downloading a specific file.
 * This does not contain any information about the file itself.
 * For obvious reasons this scheme works best with the ADC protocol, but
 * the NMDC protocol with extensions support alot of the needed stuff here,
 * except the needed clientID and thus the base32 encoded nick is used instead.
 *
 * This is basically a URL notation.
 *
 * Examples:
 * dchub://host:port/clientID/file (1)
 *   adc://host:port/clientID/TTH:xxxxxxxxxxx
 *
 * A source for a directory is encoded as:
 * {protocol}://host:port/{clientID}/dir/
 *
 * A source for the root directory (all shares) is encoded as follows:
 * {protocol}://host:port/{clientID}/ (2)
 *
 * A source for the file list (index) is encoded as follows:
 * {protocol}://host:port/{clientID} (3)
 *
 * 1) NOTE: clientID is basically a nick for 'dchub' protocol,
 *          This will have to be escaped so that it does not contain
 *          any characters that will confuse decoding the URL.
 *          that means '/'.
 * 2) NOTE: Must have trailing slash. See 4.
 * 3) Without the trailing slash this means download the file listing,
 *    however with the trailing slash this means download the root
 *    directory.
 *
 * The distinction in 3) is carried by 'filename': no filename at all means the
 * file list, while a filename that is present but empty means the root directory.
 */
class FileSource {
	public:

		/**
		 * A filesource might be a on the form: adc://{server}:{port}/{cid}
		 * Use isValid() to check whether the URL could be decoded at all.
		 */
		FileSource(const char* url);

		/**
		 * Create a file source. This is usually created from a search reply,
		 * but might also be created from parsing a file list.
		 *
		 * @param hub      A hub URL, example: adc://host:port
		 * @param userID   A user ID, such as a CID (ADC) or nick (NMDC)
		 * @param filename Filename, might be 0 indicating the TTH root should be used.
		 *
		 * The filename might be set, if not set use TTH-sum based on the QueueFile.
		 * If the filename is "index" without a preceding "/", the file source
		 * interpreted as downloading the file list.
		 */
		FileSource(const char* hub, const char* userID, const char* filename = 0);

		virtual ~FileSource();

	public:

		/**
		 * @return the filename in utf-8, however might be 0 if no filename is known.
		 */
		inline const char* getName() const { return filename ? filename->c_str() : 0; }

		/**
		 * @return the Client/User ID where the file source is detected.
		 */
		inline const char* getClientID() const { return cid ? cid->c_str() : 0; }

		/**
		 * @return the URL to the hub where the user is connected to.
		 */
		inline const char* getHubUrl() const { return hub ? hub->c_str() : 0; }

		/**
		 * @return false if this source could not be decoded, and thus can
		 *         neither be used nor stored.
		 */
		inline bool isValid() const { return (hub && cid); }

		/**
		 * @return true if this source refers to a file list rather than to
		 *         a file or a directory.
		 */
		inline bool isFilelist() const { return !filename.has_value(); }

		/**
		 * Encode this source back into the URL notation described above.
		 * This is what is written to the download queue on disk.
		 *
		 * @return a newly allocated string which the caller must free(),
		 *         or 0 if this source is not valid.
		 */
		char* toURL() const;

	public:

		/**
		 * The source was seen again; in a search reply, in a file list, or
		 * because we transferred something from it. Clears the failure count.
		 */
		void touch();

		/**
		 * We failed to get anything useful out of this source.
		 */
		void onFailure();

		/**
		 * The source says it does not have the file: not busy, which is worth trying
		 * again, but an answer, and asking again a minute later would only hear it
		 * again, fifty times over. Expired at once. Seen with the file again, in a
		 * search reply, it is a source again - see touch().
		 */
		void onUnavailable();

		/** We are about to ask this source for something. */
		void onAttempt();

		/**
		 * The user is not on any hub we are on just now. Not a failure: the
		 * source is left alone for the retry interval and then looked for again,
		 * without counting towards giving up on it. Being away for long enough is
		 * what isExpired() measures by not having been seen.
		 */
		void onAbsent();

		/**
		 * The user answered a search that went out on this hub. The hub becomes
		 * the one they are asked through, unless they have already been reached
		 * through another.
		 */
		void foundOn(const char* hub);

		/** The user connected after being asked through this hub. */
		void reachedOn(const std::string& hub);

		/**
		 * Asking through this hub came to nothing, and the user is on another one
		 * that has not been tried. Says more about the hub than about the source, so
		 * it is not counted as a failure and the other may be asked at once.
		 */
		void onUnansweredOn(const std::string& hub);

		/** The hubs asking through came to nothing on. */
		inline HubsTried& getHubsTried() { return tried; }
		inline const HubsTried& getHubsTried() const { return tried; }

		/**
		 * Which parts of the file this source has, as a PSR "PI" field. Kept
		 * as it arrived, since decoding needs a block size we may not know yet.
		 */
		void setAvailability(const char* indexes);

		inline bool isPartial() const { return !availability.empty(); }

		bool getAvailability(uint64_t blockSize, uint64_t fileSize, ChunkMap& out) const;

		/**
		 * @return false if this source failed recently and should be left
		 *         alone for now. A busy peer must not be hammered.
		 */
		bool isReadyToRetry() const;

		inline size_t getRetryCount() const { return retryCount; }
		inline const Samurai::TimeStamp& getLastSeen() const { return lastSeen; }

		/**
		 * How fast this source has actually been handing chunks over, in bytes per
		 * second, or zero until one has arrived.
		 *
		 * Measured from asking to arriving, so the round trip that each chunk costs
		 * is counted in it. That is the point of the figure: it decides how much to
		 * ask for next time, and asking for too little is precisely what makes the
		 * overhead worth counting.
		 *
		 * Not persisted. A source's throughput says as much about the network in
		 * between as about the peer, and neither is worth assuming a week later.
		 */
		uint64_t getThroughput() const;

		/**
		 * A chunk arrived: this many bytes, this long after it was asked for.
		 *
		 * Ignored if either is zero, which is what a request that failed or was
		 * answered with nothing looks like.
		 */
		void onChunkDone(uint64_t bytes, double seconds);

		/**
		 * @return true if this source has failed too many times, or has not
		 *         been seen for too long, and should be forgotten.
		 */
		bool isExpired() const;

		/**
		 * @return true if this source refers to the given user, however the
		 *         hub's address is spelled, and on any ADC hub for a CID.
		 */
		bool matches(const char* hub, const char* cid) const;

		static bool samePeer(std::string_view hubA, std::string_view idA,
		                     std::string_view hubB, std::string_view idB);

	public: /* used when loading the queue from disk */

		void setRetryCount(size_t count);
		void setLastSeen(const Samurai::TimeStamp& seen);

	protected:
		/*
		 * Optional rather than empty, because an empty value means something of
		 * its own in each of the three: a source with no filename at all is the
		 * file list while one with an empty filename is the root directory (see
		 * 3 above), and a source we could not decode has no hub and no client ID
		 * rather than blank ones - which is what isValid() reports on.
		 */
		std::optional<std::string> hub;      // (adcs?|dchub)://(host(:port)?)
		std::optional<std::string> cid;      // clientID (CID on ADC, nick on NMDC).
		std::optional<std::string> filename; // filename, full path, or nothing (tth is used instead).
		size_t retryCount;    // expire this after ~50 tries
		Samurai::TimeStamp lastSeen; // expire this after ~30 days.
		Samurai::TimeStamp lastAttempt; // not persisted; a restart may retry at once.
		bool absent = false;
		bool reached = false;   // by way of 'hub'
		bool elsewhere = false; // another hub is to be tried at once
		HubsTried tried;
		std::string availability; // PSR "PI" notation, empty if they have it all
		double throughput;    // bytes per second, smoothed; 0 until a chunk arrives
};

}

#endif // HAVE_QUICKDC_FILESOURCE_H
