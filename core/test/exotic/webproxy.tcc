/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/webproxy.h"

#include <string>

using Samurai::IO::Net::ProxySettings;
using QuickDC::parseWebProxy;

EXO_TEST(webproxy_nothing_is_no_proxy,
{
	for (const char* text : {"", " ", "\t\r\n"})
	{
		const auto proxy = parseWebProxy(text);
		if (!proxy || proxy->isEnabled()) return false;
	}
	return true;
});

EXO_TEST(webproxy_either_kind_is_read,
{
	const auto http = parseWebProxy("  http://user:p%40ss@proxy.example:3128 ");
	const auto socks = parseWebProxy("socks5://127.0.0.1:9050");

	return http && http->getKind() == ProxySettings::Kind::Http
		&& http->getHost() == "proxy.example" && http->getPort() == 3128 && http->getPassword() == "p@ss"
		&& socks && socks->getKind() == ProxySettings::Kind::Socks5 && socks->getPort() == 9050;
});

/* Unusable is not the same answer as none: none goes direct, and this must not. */
EXO_TEST(webproxy_what_is_not_a_proxy_is_not_taken_for_none,
{
	for (const char* text : {"proxy.example", "proxy.example:3128", "127.0.0.1:9050", "https://proxy.example:3128",
	                         "ftp://proxy.example", "http://", "http://:3128", "://", "off", "http://proxy:99999"})
		if (parseWebProxy(text)) return false;
	return true;
});
