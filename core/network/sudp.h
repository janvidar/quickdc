/*
 * Copyright (C) 2001-2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#ifndef HAVE_QUICKDC_SUDP_H
#define HAVE_QUICKDC_SUDP_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

/*
 * SUDP: search results sent over UDP, encrypted with a key the searcher chose.
 *
 * A search goes out through the hub carrying KY, a fresh AES-128 key; whoever
 * answers it over UDP seals the answer with that key. On a TLS hub the key is
 * seen by the hub and the clients on it and nobody else, so what a search found
 * is no longer readable by everyone on the path between the two peers.
 *
 * The wire format is the one the DC++ family settled on, since that is what the
 * peers on the network speak: 16 random bytes, then the message, then PKCS#5
 * padding to a whole block, all under AES-128-CBC with an IV of zeros. The
 * random block in front is what does the work of an IV.
 */
namespace QuickDC {
namespace SUDP {

inline constexpr size_t KeySize = 16;
inline constexpr size_t BlockSize = 16;

using Key = std::array<uint8_t, KeySize>;

/** A fresh key, or nothing when no random bytes could be had. */
std::optional<Key> drawKey();

/**
 * The key a KY argument names: exactly the 26 base32 characters that encode 16
 * bytes. Anything else is no key, and a search carrying it is answered as one
 * that never asked for encryption.
 */
std::optional<Key> parseKey(std::string_view base32);

/** The key as KY carries it. */
std::string encodeKey(const Key& key);

/**
 * The datagram that carries 'message' sealed with 'key', or nothing when no
 * random bytes could be had for the leading block.
 */
std::optional<std::string> seal(const Key& key, std::string_view message);

/**
 * The message a sealed datagram carries, or nothing when 'key' is not the one
 * it was sealed with - which shows as padding that does not check out. A wrong
 * key passes that about once in 256, so what it gives still has to be looked at.
 */
std::optional<std::string> open(const Key& key, std::span<const uint8_t> datagram);

/** Whether a datagram this long could be a sealed one: the random block and at least one more. */
constexpr bool couldBeSealed(size_t length)
{
	return length >= 2 * BlockSize && length % BlockSize == 0;
}

}
}

#endif // HAVE_QUICKDC_SUDP_H
