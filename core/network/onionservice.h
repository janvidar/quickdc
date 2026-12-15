/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_ONIONSERVICE_H
#define HAVE_QUICKDC_ONIONSERVICE_H

#include <samurai/io/net/socketevent.h>
#include <samurai/timer.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Samurai { class EventLoop; namespace IO { namespace Net { class Socket; } } }

/** How long after a failure the control port is tried again. */
#define QUICKDC_ONION_RETRY_SECONDS 30

namespace QuickDC {

/**
 * An onion service for the peer port, kept through Tor's control port.
 *
 * Tor is asked with ADD_ONION for an ephemeral service, which lives as long as
 * the control connection does - so the connection is held open, and when it goes
 * the address goes with it until it is made again. The key is Tor's to make the
 * first time and the caller's to keep: given back, it is the same address.
 *
 * Authentication is whichever PROTOCOLINFO offers that this can do: none, the
 * cookie file (which the user has to be allowed to read), or a password where one
 * is given. SAFECOOKIE alone is not done; Tor offers it beside COOKIE.
 *
 * See docs/tor.md, phase 2.
 */
class OnionService : public Samurai::IO::Net::SocketEventHandler, public Samurai::TimerListener
{
	public:
		struct Wanted {
			/** Tor's control port, host:port. */
			std::string control;
			std::string password;
			/** "ED25519-V3:..." as Tor gave it, or empty for a new one. */
			std::string key;
			/** The port the onion address is reached on. */
			uint16_t port = 0;
			/** Where on the loopback that goes. */
			uint16_t target = 0;

			bool operator==(const Wanted&) const = default;
		};

		/** @param changed called whenever address(), key() or problem() changes. */
		OnionService(Samurai::EventLoop& loop, std::function<void()> changed);
		~OnionService() override;

		OnionService(const OnionService&) = delete;
		OnionService& operator=(const OnionService&) = delete;

		/** Have the service be as 'wanted' says; nothing is done where it already is. */
		void start(const Wanted& wanted);

		/** Withdraw the service, and stop trying. */
		void stop();

		bool started() const { return on; }
		const Wanted& wanted() const { return want; }

		/** "xxxx.onion" while the service is up, or empty. */
		const std::string& address() const { return host; }

		/** The key of the service, once Tor has made one; to be kept and given back. */
		const std::string& key() const { return want.key; }

		/** Why there is no address, in words; empty while there is one or before the first answer. */
		const std::string& problem() const { return why; }

	protected:
		void EventConnected(const Samurai::IO::Net::Socket*) override;
		void EventDisconnected(const Samurai::IO::Net::Socket*) override;
		void EventDataAvailable(const Samurai::IO::Net::Socket*) override;
		void EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError, const char*) override;
		void EventTimeout(const Samurai::IO::Net::Socket*) override;
		void EventTimeout(Samurai::Timer*) override;

	private:
		enum class Step { Idle, Asking, Authenticating, Adding, Up };

		void connect();
		void fail(const std::string& reason);
		void send(const std::string& line);
		void reply(int code, const std::vector<std::string>& lines);
		void authenticate(const std::vector<std::string>& lines);
		void add();

		Samurai::EventLoop& loop;
		std::function<void()> changed;
		std::shared_ptr<Samurai::IO::Net::Socket> socket;
		std::unique_ptr<Samurai::Timer> retry;
		Wanted want;
		bool on = false;
		Step step = Step::Idle;
		std::string buffer;
		std::vector<std::string> lines;
		std::string host;
		std::string why;
};

}

#endif // HAVE_QUICKDC_ONIONSERVICE_H
