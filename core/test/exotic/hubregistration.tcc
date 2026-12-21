/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * Listing the local hub on a public hub list: the address advertised as HH, the
 * registration server's URL and the body sent to it. The exchange with a server
 * is the qdc scenario hub-listing.qdc's; nothing here reaches another host.
 */

#include "quickdc.h"
#include "network/hubregistration.h"

namespace {
const std::string KP = "SHA256/2P3FMG3DDOUGHMLKBB4XHXN674NQAAE5FEDYO5UDVFCP7V7QWIVA";
}

/* A host the person gave is advertised over adcs://, pinned, on the hub's port. */
EXO_TEST(hublisting_a_given_host_is_pinned_on_the_hubs_port,
{
	const auto a = QuickDC::HubListing::address("hub.example.org", "", false, 1411, KP);
	return a.why.empty() && a.url == "adcs://hub.example.org:1411/?kp=" + KP;
});

EXO_TEST(hublisting_a_given_port_and_scheme_are_kept,
{
	const auto a = QuickDC::HubListing::address(" adcs://hub.example.org:4111/whatever ", "", false, 1411, KP);
	const auto b = QuickDC::HubListing::address("ADC://hub.example.org:4111", "", false, 1411, KP);
	const auto c = QuickDC::HubListing::address("[2001:db8::1]:4111", "", false, 1411, KP);
	return a.url == "adcs://hub.example.org:4111/?kp=" + KP
		&& b.url == "adc://hub.example.org:4111"
		&& c.url == "adcs://[2001:db8::1]:4111/?kp=" + KP;
});

/* Without a certificate there is nothing to pin, so plain adc://. */
EXO_TEST(hublisting_no_keyprint_is_plain_adc,
{
	return QuickDC::HubListing::address("hub.example.org", "", false, 1411, "").url == "adc://hub.example.org:1411";
});

/* A measured address counts only where the check found the port open through it. */
EXO_TEST(hublisting_a_measured_address_counts_only_when_reached,
{
	const auto reached = QuickDC::HubListing::address("", "203.0.113.5", true, 1411, KP);
	const auto blocked = QuickDC::HubListing::address("", "203.0.113.5", false, 1411, KP);
	const auto six = QuickDC::HubListing::address("", "2001:db8::5", true, 1411, "");
	const auto given = QuickDC::HubListing::address("hub.example.org", "203.0.113.5", true, 1411, "");
	return reached.url == "adcs://203.0.113.5:1411/?kp=" + KP
		&& blocked.url.empty() && !blocked.why.empty()
		&& six.url == "adc://[2001:db8::5]:1411"
		&& given.url == "adc://hub.example.org:1411";
});

EXO_TEST(hublisting_what_is_not_an_address_is_refused,
{
	for (const char* bad : {"http://hub.example.org", "hub example.org", "hub.example.org:0",
	                        "hub.example.org:70000", "hub.example.org:", "[2001:db8::1", "-hub", "a\\sb"})
		if (!QuickDC::HubListing::address(bad, "", false, 1411, KP).url.empty()) return 0;
	return QuickDC::HubListing::address("hub.example.org", "", false, 0, KP).url.empty();
});

/* https, or plain http to this machine only; /register where no path is given. */
EXO_TEST(hublisting_the_server_is_https_or_this_machine,
{
	std::string why;
	if (QuickDC::HubListing::server("https://hublist.uhub.org/", why) != "https://hublist.uhub.org/register") return 0;
	if (QuickDC::HubListing::server("https://hublist.uhub.org", why) != "https://hublist.uhub.org/register") return 0;
	if (QuickDC::HubListing::server("https://list.example:8443/api/reg", why) != "https://list.example:8443/api/reg") return 0;
	if (QuickDC::HubListing::server("http://127.0.0.1:8080/register", why) != "http://127.0.0.1:8080/register") return 0;
	if (!QuickDC::HubListing::server("http://hublist.example.org/register", why).empty() || why.empty()) return 0;
	if (!QuickDC::HubListing::server("ftp://hublist.example.org", why).empty()) return 0;
	return QuickDC::HubListing::server("", why).empty() && !why.empty();
});

/* The body is the hub's IINF line, escaped as ADC escapes, on one line. */
EXO_TEST(hublisting_the_body_is_one_escaped_iinf_line,
{
	const std::string body = QuickDC::HubListing::body("My hub", "Line one\nback\\slash", "adc://h:1");
	return body.rfind("IINF CT32 NIMy\\shub DELine\\sone\\nback\\\\slash HHadc://h:1 AP", 0) == 0
		&& body.find('\n') == std::string::npos && body.find(" VE") != std::string::npos;
});
