/*
 * Copyright (C) 2001-2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * SUDP: search results over UDP, sealed with a key the searcher chose.
 *
 * What matters is agreeing with the peers on the network, so the fixed vector
 * below was not made by this code: it was sealed with the openssl command line,
 * following the format as the DC++ family writes it.
 */

#include "quickdc.h"
#include "network/sudp.h"

#include <cstring>
#include <string>

namespace {

/* Bytes 0..15, which is what KY "AAAQEAYEAUDAOCAJBIFQYDIOB4" names. */
const char* const VECTOR_KEY = "AAAQEAYEAUDAOCAJBIFQYDIOB4";

const char* const VECTOR_MESSAGE =
	"URES GCWTVQ6GMEUTEIDMTZ2IJF5DQV5JAJVRSU57IRA FN/a.png SI1 TO6/magnet\n";

/*
 * Sixteen bytes of 0xA5, the message, eleven bytes of 11, under AES-128-CBC with
 * the key above and an IV of zeros:
 *   openssl enc -aes-128-cbc -K 000102030405060708090a0b0c0d0e0f -iv 0 -nopad
 */
const unsigned char VECTOR_SEALED[] =
	"\x28\x28\x11\xc3\x13\x1d\xf4\x2f\x39\xf2\x6c\x43\x44\x91\x3f\xa0"
	"\x1f\x21\xe2\xd3\xb7\xb0\x44\x21\x47\x84\x5d\xb3\x3f\x6d\x32\x69"
	"\xeb\xf4\xf0\xb2\xb9\xbc\xa0\xe7\x74\x78\x8e\x95\x99\x84\x52\xe3"
	"\xea\x26\x5c\x55\xc9\xf5\x31\x55\xc0\x04\xb7\xc8\x04\x71\x04\x94"
	"\x9c\x5e\x89\x2d\xca\x61\x52\x90\xe8\x26\x6b\x18\x0d\xc7\xd8\xb2"
	"\x05\x40\xad\x4d\x47\x50\xaf\x2a\xb5\xcf\x85\xf6\x18\x1d\x8f\xb1";

std::span<const uint8_t> bytes(const std::string& s)
{
	return { reinterpret_cast<const uint8_t*>(s.data()), s.size() };
}

}

/* ------------------------------------------------------------------------- */
/* Keys                                                                      */
/* ------------------------------------------------------------------------- */

EXO_TEST(sudp_a_key_is_read_from_what_ky_carries,
{
	const std::optional<QuickDC::SUDP::Key> key = QuickDC::SUDP::parseKey(VECTOR_KEY);
	EXO_ASSERT(key.has_value());
	for (size_t n = 0; n < key->size(); n++)
		EXO_ASSERT_EQ_UINT((*key)[n], n);

	EXO_ASSERT(QuickDC::SUDP::encodeKey(*key) == VECTOR_KEY);
	return 1;
});

/* Anything but the 26 characters of a key asks for nothing, rather than for a key
   made of whatever the decoder happened to keep. */
EXO_TEST(sudp_what_is_not_a_key_is_no_key,
{
	EXO_ASSERT(!QuickDC::SUDP::parseKey(""));
	EXO_ASSERT(!QuickDC::SUDP::parseKey("AAAQEAYEAUDAOCAJBIFQYDIOB"));
	EXO_ASSERT(!QuickDC::SUDP::parseKey("AAAQEAYEAUDAOCAJBIFQYDIOB4A"));
	EXO_ASSERT(!QuickDC::SUDP::parseKey("AAAQEAYEAUDAOCAJBIFQYDIOb4"));
	EXO_ASSERT(!QuickDC::SUDP::parseKey("AAAQEAYEAUDAOCAJBIFQYDIO 4"));
	EXO_ASSERT(!QuickDC::SUDP::parseKey("AAAQEAYEAUDAOCAJBIFQYDIO14"));
	return 1;
});

EXO_TEST(sudp_drawn_keys_differ,
{
	const std::optional<QuickDC::SUDP::Key> a = QuickDC::SUDP::drawKey();
	const std::optional<QuickDC::SUDP::Key> b = QuickDC::SUDP::drawKey();
	EXO_ASSERT(a && b);
	EXO_ASSERT(*a != *b);
	return 1;
});

/* ------------------------------------------------------------------------- */
/* Sealing and opening                                                       */
/* ------------------------------------------------------------------------- */

/* What another client sealed, this one opens. */
EXO_TEST(sudp_a_datagram_sealed_elsewhere_opens,
{
	const std::optional<QuickDC::SUDP::Key> key = QuickDC::SUDP::parseKey(VECTOR_KEY);
	EXO_ASSERT(key.has_value());

	const std::optional<std::string> message = QuickDC::SUDP::open(*key,
		std::span<const uint8_t>(VECTOR_SEALED, sizeof(VECTOR_SEALED) - 1));
	EXO_ASSERT(message.has_value());
	EXO_ASSERT(*message == VECTOR_MESSAGE);
	return 1;
});

/* And what this one seals, opens - with the leading block fresh every time, so
   the same answer twice is not the same datagram twice. */
EXO_TEST(sudp_a_sealed_message_opens_and_hides_itself,
{
	const std::optional<QuickDC::SUDP::Key> key = QuickDC::SUDP::drawKey();
	EXO_ASSERT(key.has_value());

	const std::string message = VECTOR_MESSAGE;
	const std::optional<std::string> once = QuickDC::SUDP::seal(*key, message);
	const std::optional<std::string> twice = QuickDC::SUDP::seal(*key, message);
	EXO_ASSERT(once && twice);

	EXO_ASSERT(QuickDC::SUDP::couldBeSealed(once->size()));
	EXO_ASSERT(once->find("URES") == std::string::npos);
	EXO_ASSERT(*once != *twice);

	const std::optional<std::string> opened = QuickDC::SUDP::open(*key, bytes(*once));
	EXO_ASSERT(opened && *opened == message);
	return 1;
});

/* A message already a whole number of blocks still gets a full block of padding,
   or the last byte of the message would be read as padding. */
EXO_TEST(sudp_a_message_of_whole_blocks_survives,
{
	const std::optional<QuickDC::SUDP::Key> key = QuickDC::SUDP::drawKey();
	EXO_ASSERT(key.has_value());

	const std::string message(32, '\x01');
	const std::optional<std::string> sealed = QuickDC::SUDP::seal(*key, message);
	EXO_ASSERT(sealed && sealed->size() == 16 + 32 + 16);

	const std::optional<std::string> opened = QuickDC::SUDP::open(*key, bytes(*sealed));
	EXO_ASSERT(opened && *opened == message);
	return 1;
});

/* The wrong key shows as padding that does not check out, not as a garbled message. */
EXO_TEST(sudp_the_wrong_key_opens_nothing,
{
	const std::optional<QuickDC::SUDP::Key> right = QuickDC::SUDP::drawKey();
	const std::optional<QuickDC::SUDP::Key> wrong = QuickDC::SUDP::drawKey();
	EXO_ASSERT(right && wrong);

	int opened = 0;
	for (int n = 0; n < 64; n++)
	{
		const std::optional<std::string> sealed = QuickDC::SUDP::seal(*right, VECTOR_MESSAGE);
		EXO_ASSERT(sealed.has_value());
		const std::optional<std::string> garbled = QuickDC::SUDP::open(*wrong, bytes(*sealed));
		EXO_ASSERT(!garbled || *garbled != VECTOR_MESSAGE);
		if (garbled) opened++;
	}

	/* A wrong key can pass the padding check by chance - about 1 in 256 for a
	   last byte of 1 - so this asks for "seldom" rather than "never", with room
	   enough that chance alone does not fail it. */
	EXO_ASSERT(opened <= 10);
	return 1;
});

EXO_TEST(sudp_what_cannot_be_sealed_is_not_opened,
{
	const std::optional<QuickDC::SUDP::Key> key = QuickDC::SUDP::drawKey();
	EXO_ASSERT(key.has_value());

	EXO_ASSERT(!QuickDC::SUDP::open(*key, bytes(std::string())));
	EXO_ASSERT(!QuickDC::SUDP::open(*key, bytes(std::string(16, 'x'))));
	EXO_ASSERT(!QuickDC::SUDP::open(*key, bytes(std::string(33, 'x'))));
	EXO_ASSERT(!QuickDC::SUDP::open(*key, bytes(std::string(VECTOR_MESSAGE))));
	return 1;
});
