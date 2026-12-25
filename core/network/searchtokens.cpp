/*
 * Copyright (C) 2001-2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/searchtokens.h"
#include "network/probe.h"
#include "debug/dbg.h"

#include <samurai/util/base32.h>
#include <samurai/util/random.h>

#include <algorithm>

/*
 * How much entropy a search token carries.
 *
 * Not a secret - a search goes to every client on the hub, so the token in it is
 * public the moment it is sent. It is drawn rather than counted so that somebody
 * who never saw the search cannot produce one that looks like an answer to it.
 */
#define QUICKDC_SEARCH_TOKEN_ENTROPY 12

std::string QuickDC::SearchTokens::issue()
{
	unsigned char raw[QUICKDC_SEARCH_TOKEN_ENTROPY];
	if (!Samurai::Util::secureRandom(raw, sizeof(raw)))
	{
		/*
		 * No weaker substitute, for the same reason a transfer token has none: a
		 * token derived from the clock is one a stranger can produce, and a search
		 * carrying no token at all is honest about having nothing to check.
		 */
		QERR("Unable to obtain random bytes for a search token");
		return std::string();
	}

	char encoded[Samurai::Util::base32_encode_size(QUICKDC_SEARCH_TOKEN_ENTROPY)];
	Samurai::Util::base32_encode(raw, encoded);

	remember(encoded);
	return std::string(encoded);
}


void QuickDC::SearchTokens::remember(const char* token)
{
	if (!token || !*token) return;

	/* Already outstanding: a search repeated to several hubs is one search. */
	if (issued(token)) return;

	/* Drawn for every search, whether or not its hub will be told it: the hub
	   decides that, and a key nobody asked with is never used. */
	tokens.push_back({ token, SUDP::drawKey(), {} });

	/* The oldest goes. A reply arrives seconds after the search that asked for it,
	   so the ones that have fallen off the end are ones nothing will answer. */
	while (tokens.size() > QUICKDC_SEARCH_TOKENS_REMEMBERED)
		tokens.pop_front();
}


bool QuickDC::SearchTokens::issued(const char* token) const
{
	return answered(token).has_value();
}


std::string QuickDC::SearchTokens::tokenFor(const char* token, const std::string& hubUrl)
{
	if (!token) return std::string();

	const auto search = std::find_if(tokens.begin(), tokens.end(),
		[token](const Search& remembered) { return remembered.token == token; });
	if (search == tokens.end() || hubUrl.empty()) return token;

	auto hub = std::find(search->hubs.begin(), search->hubs.end(), hubUrl);
	if (hub == search->hubs.end()) hub = search->hubs.insert(hub, hubUrl);

	return search->token + '.' + std::to_string(hub - search->hubs.begin());
}


std::optional<QuickDC::SearchTokens::Answered> QuickDC::SearchTokens::answered(const char* token) const
{
	if (!token || !*token) return std::nullopt;

	const std::string_view quoted(token);
	for (const Search& search : tokens)
	{
		if (quoted == search.token) return Answered{ search.token, std::string() };
		if (!quoted.starts_with(search.token)) continue;

		for (size_t n = 0; n < search.hubs.size(); n++)
			if (quoted.substr(search.token.size()) == '.' + std::to_string(n))
				return Answered{ search.token, search.hubs[n] };
	}
	return std::nullopt;
}


std::string QuickDC::SearchTokens::replyKey(const char* token) const
{
	if (!token || !*token) return std::string();

	for (const Search& search : tokens)
		if (search.token == token)
			return search.key ? SUDP::encodeKey(*search.key) : std::string();

	return std::string();
}


/* Newest first: an answer to the search just sent is the likeliest to arrive. */
std::optional<std::string> QuickDC::SearchTokens::open(std::span<const uint8_t> datagram) const
{
	if (!SUDP::couldBeSealed(datagram.size())) return std::nullopt;

	for (auto it = tokens.rbegin(); it != tokens.rend(); ++it)
	{
		if (!it->key) continue;
		std::optional<std::string> message = SUDP::open(*it->key, datagram);

		/* The padding alone passes for a wrong key now and then, and what that opens is noise. */
		if (message && identifyDatagram(message->data(), message->size()) == Protocol::ADC)
			return message;
	}
	return std::nullopt;
}


void QuickDC::SearchTokens::forget()
{
	tokens.clear();
}
