/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_HUBREGISTRATION_H
#define HAVE_QUICKDC_HUBREGISTRATION_H

#include <samurai/io/net/http/client.h>
#include <samurai/io/net/proxy.h>
#include <samurai/io/net/url.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace QuickDC {

/**
 * Listing the local hub on a public hub list, the way uhub does it: one HTTPS POST
 * to the list's registration server, its body the hub's own IINF line - with HH,
 * the address strangers reach it at - answered by "202 Accepted". The list then
 * sends a pinger to that address, and lists the hub once it has found it there.
 *
 * Unlike uhub, which announces once at start, a QuickDC hub's address is often
 * not fixed: it is announced again whenever what would be sent changes, and
 * daily, so that a hub list that dropped it while the computer was off has it back.
 */
namespace HubListing {

/** What is advertised as HH, or why there is nothing to advertise. */
struct Address {
	std::string url;
	std::string why;
};

/**
 * The address to list the hub at.
 *
 * @param configured what the person gave, if anything: "host", "host:port",
 *        "adc://host:port" or "adcs://host:port". Takes precedence.
 * @param measured the public address a reachability check saw, and 'reached'
 *        whether it found the port reachable from outside through it: only
 *        then is it an address a pinger can use.
 * @param port the port the hub is reached on, where 'configured' names none.
 * @param keyprint the client's own certificate's, "SHA256/...", or empty: with
 *        one, the address is adcs:// pinned to it, unless 'configured' asked
 *        for adc:// itself.
 */
Address address(const std::string& configured, const std::string& measured, bool reached,
                uint16_t port, const std::string& keyprint);

/** The body: "IINF CT32 NI.. DE.. HH.. AP.. VE..", escaped, without a newline. */
std::string body(const std::string& name, const std::string& description, const std::string& address);

/**
 * The registration server's URL, checked: https, or plain http only to this
 * machine (a hub list run here, as in a test), with /register where it gives
 * no path. Empty, with 'why', where it is not one.
 */
std::string server(const std::string& configured, std::string& why);

/** The state reported in CoreStatus::hubListing. */
enum class State { Off, Waiting, Registering, Accepted, Refused, Failed };
const char* name(State state);

/**
 * What is wanted of the registration at one moment: nothing (off), nothing yet
 * (with why), or this body sent to this server.
 */
struct Wanted {
	bool on = false;
	std::string waiting;
	std::string server;
	std::string address;
	std::string body;
	std::optional<Samurai::IO::Net::ProxySettings> proxy;
	std::string unusable;
};

class Client final : private Samurai::IO::Net::HTTP::RequestEventHandler {
	public:
		/** Announced again this often while nothing changes. */
		static constexpr uint64_t RENEW_SECONDS = 24 * 3600;
		/** And after a failure to reach the server, or its being busy, this often. */
		static constexpr uint64_t RETRY_SECONDS = 3600;

		/** 'changed' is told whenever state(), address() or message() changes. */
		Client(Samurai::EventLoop& loop, std::function<void()> changed);
		~Client() override;

		Client(const Client&) = delete;
		Client& operator=(const Client&) = delete;

		/** Bring the registration in line with 'wanted' as of 'now', seconds since the epoch. */
		void reconcile(const Wanted& wanted, uint64_t now);

		State state() const { return current; }
		const std::string& address() const { return listed; }
		/** The server's answer, or why there is none; in words. */
		const std::string& message() const { return said; }

	private:
		void EventHttpResponse(Samurai::IO::Net::HTTP::Client*, const Samurai::IO::Net::HTTP::Response&) override;
		void EventHttpError(Samurai::IO::Net::HTTP::Client*, Samurai::IO::Net::HTTP::Status, const char* msg) override;

		void set(State state, const std::string& address, const std::string& message);

		Samurai::IO::Net::HTTP::Client http;
		std::function<void()> changed;
		State current = State::Off;
		std::string listed;
		std::string said;

		/** What was last sent, server and body, and when. */
		std::string sent;
		uint64_t sentAt = 0;
		bool busy = false;
};

}

}

#endif // HAVE_QUICKDC_HUBREGISTRATION_H
