/*
 * Copyright (C) 2001-2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

#include "network/sudp.h"

#include <samurai/util/base32.h>
#include <samurai/util/random.h>

#include <openssl/evp.h>

#include <memory>

namespace {

struct ContextFree { void operator()(EVP_CIPHER_CTX* ctx) const { EVP_CIPHER_CTX_free(ctx); } };

/*
 * One pass of AES-128-CBC over whole blocks, with padding left to the caller:
 * the format's padding is checked by hand on the way in, and OpenSSL's own check
 * would turn a wrong key into an error indistinguishable from a broken context.
 */
bool crypt(const QuickDC::SUDP::Key& key, std::span<const uint8_t> in, uint8_t* out, bool encrypt)
{
	std::unique_ptr<EVP_CIPHER_CTX, ContextFree> ctx(EVP_CIPHER_CTX_new());
	if (!ctx) return false;

	const uint8_t iv[QuickDC::SUDP::BlockSize] = { };
	if (EVP_CipherInit_ex(ctx.get(), EVP_aes_128_cbc(), nullptr, key.data(), iv, encrypt ? 1 : 0) != 1)
		return false;
	EVP_CIPHER_CTX_set_padding(ctx.get(), 0);

	int written = 0;
	if (EVP_CipherUpdate(ctx.get(), out, &written, in.data(), static_cast<int>(in.size())) != 1)
		return false;

	int tail = 0;
	if (EVP_CipherFinal_ex(ctx.get(), out + written, &tail) != 1)
		return false;

	return static_cast<size_t>(written + tail) == in.size();
}

}

std::optional<QuickDC::SUDP::Key> QuickDC::SUDP::drawKey()
{
	Key key;
	if (!Samurai::Util::secureRandom(key.data(), key.size())) return std::nullopt;
	return key;
}

std::optional<QuickDC::SUDP::Key> QuickDC::SUDP::parseKey(std::string_view base32)
{
	/* The decoder skips what is not in its alphabet, so a key with stray
	   characters in it would decode to something else rather than fail. */
	if (base32.size() != Samurai::Util::base32_encode_size(KeySize) - 1) return std::nullopt;
	for (char c : base32)
		if (!((c >= 'A' && c <= 'Z') || (c >= '2' && c <= '7'))) return std::nullopt;

	Key key;
	if (Samurai::Util::base32_decode(base32, key) != key.size()) return std::nullopt;
	return key;
}

std::string QuickDC::SUDP::encodeKey(const Key& key)
{
	char encoded[Samurai::Util::base32_encode_size(KeySize)];
	Samurai::Util::base32_encode(key, encoded);
	return encoded;
}

std::optional<std::string> QuickDC::SUDP::seal(const Key& key, std::string_view message)
{
	const size_t pad = BlockSize - (message.size() % BlockSize);
	std::string plain(BlockSize, '\0');

	if (!Samurai::Util::secureRandom(plain.data(), BlockSize)) return std::nullopt;
	plain.append(message);
	plain.append(pad, static_cast<char>(pad));

	std::string sealed(plain.size(), '\0');
	const std::span<const uint8_t> in(reinterpret_cast<const uint8_t*>(plain.data()), plain.size());
	if (!crypt(key, in, reinterpret_cast<uint8_t*>(sealed.data()), true)) return std::nullopt;
	return sealed;
}

std::optional<std::string> QuickDC::SUDP::open(const Key& key, std::span<const uint8_t> datagram)
{
	if (!couldBeSealed(datagram.size())) return std::nullopt;

	std::string plain(datagram.size(), '\0');
	if (!crypt(key, datagram, reinterpret_cast<uint8_t*>(plain.data()), false)) return std::nullopt;

	const size_t pad = static_cast<uint8_t>(plain.back());
	if (pad < 1 || pad > BlockSize) return std::nullopt;
	for (size_t n = plain.size() - pad; n < plain.size(); n++)
		if (static_cast<uint8_t>(plain[n]) != pad) return std::nullopt;

	return plain.substr(BlockSize, plain.size() - BlockSize - pad);
}
