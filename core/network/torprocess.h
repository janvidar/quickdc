/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_TORPROCESS_H
#define HAVE_QUICKDC_TORPROCESS_H

#include <samurai/io/net/socketevent.h>
#include <samurai/timer.h>

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Samurai { class EventLoop; namespace IO { namespace Net { class Socket; } } }

/** How long a Tor that failed or exited is left before it is started again. */
#define QUICKDC_TOR_RESTART_SECONDS 10

/** How long Tor has to write where its control port is before it is given up on. */
#define QUICKDC_TOR_START_SECONDS 30

namespace QuickDC {

/**
 * A Tor of this client's own: the tor executable shipped beside it (the Tor
 * Project's expert bundle; see docs/tor.md, phase 3), run as a child process.
 *
 * It gets a directory of its own under the profile, a SOCKS and a control port
 * on the loopback that Tor picks, and cookie authentication. Once on its control
 * port this takes ownership of it, so Tor exits when the connection closes - with
 * this client, however it ends - and Tor is also told this process's ID, which
 * covers the time before that.
 *
 * Bootstrap progress is followed through STATUS_CLIENT events. socks() is given
 * only once Tor says it is done, and connections out wait for it; the onion service
 * uses control() and cookie(). A Tor that exits, or will not start, is reported
 * and started again after QUICKDC_TOR_RESTART_SECONDS.
 */
class TorProcess : public Samurai::IO::Net::SocketEventHandler, public Samurai::TimerListener
{
	public:
		enum class State { Off, Starting, Connecting, Ready, Failed };

		/** @param changed called whenever state(), progress() or problem() changes. */
		TorProcess(Samurai::EventLoop& loop, std::function<void()> changed);
		~TorProcess() override;

		TorProcess(const TorProcess&) = delete;
		TorProcess& operator=(const TorProcess&) = delete;

		/**
		 * Run 'program' with 'directory' as its home; nothing is done where that
		 * is already so. An empty program is the one shipped beside QuickDC.
		 */
		void start(const std::string& program, const std::string& directory);

		/** Have Tor exit, and stop starting it again. */
		void stop();

		bool started() const { return on; }
		State state() const { return now; }

		/** Tor's bootstrap progress, 0 to 100, and its own words for where it is. */
		int progress() const { return percent; }
		const std::string& summary() const { return phase; }

		/** Why Tor is not running, in words; empty while it is or is getting there. */
		const std::string& problem() const { return why; }

		/** host:port of its SOCKS port once Ready, or empty. */
		const std::string& socks() const { return socksAt; }

		/** host:port of its control port while it runs, and the cookie that opens it. */
		const std::string& control() const { return controlAt; }
		std::string cookie() const;

		/** The tor executable shipped beside this program, or empty where there is none. */
		static std::string bundled();

	protected:
		void EventConnected(const Samurai::IO::Net::Socket*) override;
		void EventDisconnected(const Samurai::IO::Net::Socket*) override;
		void EventDataAvailable(const Samurai::IO::Net::Socket*) override;
		void EventError(const Samurai::IO::Net::Socket*, Samurai::IO::Net::SocketError, const char*) override;
		void EventTimeout(const Samurai::IO::Net::Socket*) override;
		void EventTimeout(Samurai::Timer*) override;

	private:
		/* What each reply on the control connection answers, in the order asked. */
		enum class Asked { Authenticate, TakeOwnership, Socks, Events, Bootstrap };

		void launch();
		bool spawn(std::string& failure);
		bool exited(std::string& how);
		void terminate();
		void fail(const std::string& reason);
		void teardown();
		void tell();

		void dialControl();
		void send(const std::string& line, Asked asked);
		void reply(int code, const std::vector<std::string>& lines);
		void bootstrap(const std::string& line);

		Samurai::EventLoop& loop;
		std::function<void()> changed;
		std::shared_ptr<Samurai::IO::Net::Socket> socket;
		std::unique_ptr<Samurai::Timer> poll;
		std::unique_ptr<Samurai::Timer> again;

		std::string program;
		std::string directory;
		bool on = false;
		State now = State::Off;
		int percent = 0;
		std::string phase;
		std::string why;
		std::string socksAt;
		/* The SOCKS port Tor named, held back until it is connected. */
		std::string pending;
		std::string controlAt;

		/* Polls since the process was started, for QUICKDC_TOR_START_SECONDS. */
		int waited = 0;
		std::deque<Asked> asked;
		std::string buffer;
		std::vector<std::string> lines;

#if defined(_WIN32)
		void* process = nullptr;
#else
		int pid = 0;
#endif
};

}

#endif // HAVE_QUICKDC_TORPROCESS_H
