/*
 * Copyright (C) 2001-2007 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_ADC_LOCALHUB_USER_H
#define HAVE_QUICKDC_ADC_LOCALHUB_USER_H

#include <chrono>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <list>

#include <samurai/timestamp.h>

#include "network/adc/adccommon.h"

namespace Samurai {
namespace IO {
namespace Net {
class Socket;
}
}
}

namespace ADC {

class Command;
class CommandProxy;

namespace LocalHub {

class Hub;
class ServiceMap;
class Subscriptions;

/**
 * The most features one user may advertise in the SU field of its INF.
 *
 * The field is a list the user writes, and the hub consults the whole set once
 * per recipient of every feature cast - so an unbounded list is an unbounded
 * amount of work for anyone else's search.
 */
inline constexpr size_t MAX_USER_FEATURES = 64;

/**
 * The most extensions one session may offer in its SUP.
 *
 * Bounded for the same reason the features are, and separately because the two
 * sets are fed by different commands: a SUP may be sent again at any point in a
 * session, so a client can name extensions for as long as it likes, and each
 * name is held until the connection ends.
 */
inline constexpr size_t MAX_USER_EXTENSIONS = 64;

/**
 * Inbound commands one user may have processed: a sustained rate, and a burst it
 * may spend at once. A client answering a search sends its results in one go,
 * which is what the burst is sized for.
 */
inline constexpr double HUB_COMMAND_RATE = 50.0;
inline constexpr double HUB_COMMAND_BURST = 200.0;

/**
 * And in bytes of INF, which is relayed to everybody and never dropped for a slow
 * reader: a burst of them fills other users' queues, not the sender's.
 */
inline constexpr double HUB_INF_RATE = 8.0 * 1024;
inline constexpr double HUB_INF_BURST = 64.0 * 1024;

/**
 * The longest INF kept for a user, update upon update. Everybody who logs in is sent
 * everybody's, and one longer than a line may be would disconnect them.
 */
inline constexpr size_t MAX_USER_INF = 4 * 1024;

/** The longest nickname, in bytes. */
inline constexpr size_t MAX_USER_NICK = 255;

enum State { State_None, State_Protocol, State_Identify, State_Verify, State_Normal, State_WaitDisconnect };
enum Credentials { Cred_User, Cred_Operator, Cred_Admin };

class Connection {
	public:
		Connection(std::shared_ptr<Samurai::IO::Net::Socket>);
		virtual ~Connection();

		virtual void resetTimer();

		/** Seconds since anything was read from or written to this connection. */
		time_t getIdleTime();

	protected:
		std::shared_ptr<Samurai::IO::Net::Socket> socket;

		/* Held by value: a connection is retired from inside its own socket
		   callbacks, where there is no second chance to release anything. */
		Samurai::TimeStamp last_act;
};


class User : public Connection {
	public:
		/** @param viaTor arrived at the hub's onion address; see DCServer::hubDoor(). */
		User(std::shared_ptr<Samurai::IO::Net::Socket>, Hub*, bool viaTor = false);
		virtual ~User();

		User(const User&) = delete;
		User& operator=(const User&) = delete;
		
		bool setINF(ADC::Command* cmd, Hub* hub);

		void addFeature(const std::string& feature);
		void addFeatures(const char* features);
		void clearFeatures();
		bool hasFeature(const char* feature) const;
		size_t countFeatures() const { return features.size(); }

		/**
		 * What this session offered in its SUP, which is a different question
		 * from what it advertises in the 'SU' field of its INF.
		 *
		 * 'SU' tells the other clients on the hub what this one can do, so the
		 * hub relays it and casts searches by it; SUP tells the hub what this
		 * session may be asked for, and the hub is the only reader. An extension
		 * can be one without being the other - BBS0 is deliberately not an 'SU'
		 * flag, since reading boards from a hub concerns no other client - and a
		 * board descriptor goes only to a session that asked for it here.
		 */
		void addExtension(const std::string& extension);
		void removeExtension(const std::string& extension);
		bool supportsExtension(const char* extension) const;
		size_t countExtensions() const { return extensions.size(); }

		/**
		 * Spend one token from this user's inbound allowance.
		 *
		 * @return false when the allowance is exhausted, which is the hub's cue
		 *         to drop the connection rather than go on doing work for it.
		 */
		bool allowCommand();

		/** As allowCommand(), for the bytes of an INF. */
		bool allowINF(size_t bytes);

		/**
		 * The bulletin boards this session follows, and what it has left to spend
		 * on following them.
		 *
		 * Held by the session rather than by the board store, which is what makes a
		 * subscription end when the connection does without anything having to
		 * remember to cancel it. There would be nothing to look the session up by
		 * afterwards either: a SID is handed out again to whoever connects next.
		 */
		Subscriptions& getSubscriptions() { return *subscriptions; }
		const Subscriptions& getSubscriptions() const { return *subscriptions; }

		/**
		 * Queue a command for this user.
		 * @return false if the send queue ceiling was reached and the command was
		 *         dropped, which means the user is not keeping up at all.
		 */
		bool send(ADC::Command* cmd, bool more = false);
		void read();

		sid_t getSID() const { return sid; }

		/** Null until the user's INF has been taken in. */
		const char* getNick() const { return nick; }
		const char* getCID() const { return cid; }

		/**
		 * Where this user's connection to the hub comes from, or nothing.
		 *
		 * The address the hub observed, which is the only one it knows without
		 * being told: what a client says about its own address is a claim, and
		 * INF_CHECK_IP is what compares the two. Nothing rather than a
		 * placeholder for a connection that has no peer - one that has already
		 * gone - so that two unknown addresses do not compare equal. Nothing
		 * for a user through Tor too: the loopback is Tor's address, not theirs.
		 */
		std::string getObservedAddress() const;

		/** Through the hub's onion address: no address, and no trust in the loopback it arrives from. */
		const bool viaTor;
		enum State getState() const { return state; };
		enum Credentials getCredentials() const { return credentials; }

		/** Logged in with the password of an account, whatever rights it has. */
		bool isRegistered() const { return registered; }
		
		size_t getSendQueueSize();

	protected:

		/** Hold the addresses an INF claims to what the connection shows, or drop them. */
		void checkAddresses(ADC::Command* cmd, Hub* hub);

		ADC::CommandProxy* proxy;
		enum State state;
		enum Credentials credentials;
		bool registered = false;
		sid_t sid;
		ADC::Command* command_sup;
		ADC::Command* command_inf;
		char* nick;
		char* cid;

		/** What this user's password was asked with, while it is being verified. */
		std::string salt;

		/*
		 * HIS0: the hub time its first INF said it had read main chat up to, or 0
		 * where it named none. Taken out of the INF before anyone else is told it,
		 * and used for the login it arrived with and nothing else.
		 */
		uint64_t historySince = 0;

		/*
		 * A set rather than a list of pointers: hasFeature() is asked once per
		 * include and exclude term of every feature cast, for every user on the
		 * hub, and a linear scan over a list the user itself decides the length
		 * of turns one search into work proportional to that length.
		 */
		std::set<std::string> features;

		/*
		 * Kept apart from the features above rather than merged into them: the two
		 * arrive in different commands, mean different things to different readers,
		 * and a client that names an extension in its SUP has said nothing about
		 * what it wants other clients told. See addExtension().
		 */
		std::set<std::string> extensions;

		/*
		 * By pointer, and never null: Subscriptions is declared with the board
		 * store, which needs the credentials declared here, so holding one by
		 * value would have each of the two headers requiring the other.
		 */
		Subscriptions* subscriptions;

		bool locked;

		/* Inbound command allowance. See allowCommand(). */
		double tokens;
		std::chrono::steady_clock::time_point tokens_filled;
		double inf_tokens = HUB_INF_BURST;
		std::chrono::steady_clock::time_point inf_filled = std::chrono::steady_clock::now();

		/** A deferred disconnect is already queued for this user. */
		bool disconnecting;

		/**
		 * Quit bookkeeping, kept apart from 'state' because the quit may be
		 * deferred: state moves to State_WaitDisconnect immediately, so by the
		 * time the deferred pass runs it can no longer tell whether the user had
		 * been visible to anyone and owes them an IQUI.
		 */
		bool quitting;
		bool announce_quit;


	friend class ADC::LocalHub::Hub;
};

} // namespace LocalHub
} // namespace ADC

#endif // HAVE_QUICKDC_ADC_LOCALHUB_USER_H
