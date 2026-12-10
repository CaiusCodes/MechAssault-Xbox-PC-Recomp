#include "relay_seal.h"

#include <mbedtls/chachapoly.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/entropy.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace online {
namespace {

constexpr char kBase64Url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
constexpr char kLabel[] = "recomp-online relay seal v1";

// The system's random source through Mbed TLS, once for the process.
int Random(uint8_t *out, size_t size) {
	static std::mutex lock;
	static mbedtls_entropy_context entropy;
	static mbedtls_ctr_drbg_context drbg;
	static int ready = -1;
	std::lock_guard guard(lock);
	if (ready < 0) {
		mbedtls_entropy_init(&entropy);
		mbedtls_ctr_drbg_init(&drbg);
		ready = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
		                              reinterpret_cast<const unsigned char *>(kLabel), sizeof kLabel - 1) == 0;
	}
	return ready == 1 ? mbedtls_ctr_drbg_random(&drbg, out, size) : -1;
}

int RandomCallback(void *, unsigned char *out, size_t size) { return Random(out, size); }

// The X25519 public key of a secret, or the shared secret of a secret and a public key (theirs given).
bool X25519(const std::array<uint8_t, 32> &secret, const SealPublic *theirs, std::array<uint8_t, 32> &out) {
	mbedtls_ecp_group group;
	mbedtls_mpi d, z;
	mbedtls_ecp_point q;
	mbedtls_ecp_group_init(&group);
	mbedtls_mpi_init(&d);
	mbedtls_mpi_init(&z);
	mbedtls_ecp_point_init(&q);
	bool ok = mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
	          mbedtls_mpi_read_binary_le(&d, secret.data(), secret.size()) == 0 &&
	          mbedtls_ecp_check_privkey(&group, &d) == 0;
	if (ok && theirs) {
		ok = mbedtls_ecp_point_read_binary(&group, &q, theirs->data(), theirs->size()) == 0 &&
		     mbedtls_ecdh_compute_shared(&group, &z, &q, &d, RandomCallback, nullptr) == 0 &&
		     mbedtls_mpi_write_binary_le(&z, out.data(), out.size()) == 0;
	} else if (ok) {
		size_t written = 0;
		ok = mbedtls_ecp_mul(&group, &q, &d, &group.G, RandomCallback, nullptr) == 0 &&
		     mbedtls_ecp_point_write_binary(&group, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &written, out.data(),
		                                    out.size()) == 0 &&
		     written == out.size();
	}
	mbedtls_ecp_point_free(&q);
	mbedtls_mpi_free(&z);
	mbedtls_mpi_free(&d);
	mbedtls_ecp_group_free(&group);
	return ok;
}

void Nonce(uint64_t counter, uint8_t nonce[12]) {
	std::memset(nonce, 0, 12);
	for (int i = 0; i < 8; i++)
		nonce[4 + i] = uint8_t(counter >> (56 - 8 * i));
}

} // namespace

std::optional<SealKey> SealKey::Generate() {
	SealKey key;
	if (Random(key.mSecret.data(), key.mSecret.size()) != 0)
		return std::nullopt;
	// clamped as X25519 secrets are (RFC 7748)
	key.mSecret[0] &= 248;
	key.mSecret[31] &= 127;
	key.mSecret[31] |= 64;
	std::array<uint8_t, 32> pub{};
	if (!X25519(key.mSecret, nullptr, pub))
		return std::nullopt;
	key.mPublic = pub;
	return key;
}

std::string SealKey::PublicText() const {
	std::string text;
	for (size_t i = 0; i < 33; i += 3) {
		const unsigned b0 = mPublic[i], b1 = i + 1 < 32 ? mPublic[i + 1] : 0, b2 = i + 2 < 32 ? mPublic[i + 2] : 0;
		const unsigned value = (b0 << 16) | (b1 << 8) | b2;
		for (int shift = 18; shift >= 0; shift -= 6)
			text += kBase64Url[(value >> shift) & 63];
	}
	text.resize(43);
	return text;
}

std::optional<SealPublic> ParseSealPublic(const std::string &text) {
	if (text.size() != 43)
		return std::nullopt;
	SealPublic out{};
	unsigned bits = 0, value = 0;
	size_t at = 0;
	for (char c : text) {
		const char *p = std::strchr(kBase64Url, c);
		if (!p || c == '\0')
			return std::nullopt;
		value = (value << 6) | unsigned(p - kBase64Url);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (at < out.size())
				out[at++] = uint8_t(value >> bits);
			value &= (1u << bits) - 1;
		}
	}
	if (at != 32 || value != 0) // 43 characters hold 258 bits: the last two must be zero
		return std::nullopt;
	return out;
}

std::optional<SealedPair> SealedPair::Make(const SealKey &mine, const SealPublic &theirs, const std::string &room,
                                           int myNumber, int theirNumber) {
	if (myNumber == theirNumber || myNumber < 1 || theirNumber < 1)
		return std::nullopt;
	std::array<uint8_t, 32> shared{};
	if (!X25519(mine.mSecret, &theirs, shared))
		return std::nullopt;
	if (std::all_of(shared.begin(), shared.end(), [](uint8_t b) { return b == 0; }))
		return std::nullopt; // a small-order key: no secret at all
	// The two keys in one order for both members: the lower member number's first.
	const bool low = myNumber < theirNumber;
	const SealPublic &first = low ? mine.mPublic : theirs, &second = low ? theirs : mine.mPublic;
	std::string info(kLabel);
	info += '\0';
	info += room;
	info += '\0';
	info += std::to_string(std::min(myNumber, theirNumber)) + ">" + std::to_string(std::max(myNumber, theirNumber));
	info.append(reinterpret_cast<const char *>(first.data()), first.size());
	info.append(reinterpret_cast<const char *>(second.data()), second.size());
	uint8_t okm[64];
	const int r = mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), nullptr, 0, shared.data(), shared.size(),
	                           reinterpret_cast<const unsigned char *>(info.data()), info.size(), okm, sizeof okm);
	mbedtls_platform_zeroize(shared.data(), shared.size());
	if (r != 0)
		return std::nullopt;
	SealedPair pair;
	// okm[0..32): lower to higher number; okm[32..64): higher to lower
	std::memcpy(pair.mSendKey.data(), okm + (low ? 0 : 32), 32);
	std::memcpy(pair.mReceiveKey.data(), okm + (low ? 32 : 0), 32);
	mbedtls_platform_zeroize(okm, sizeof okm);
	return pair;
}

std::vector<uint8_t> SealedPair::Seal(const uint8_t *data, size_t size) {
	const uint64_t counter = ++mSent;
	std::vector<uint8_t> out(kSealOverhead + size);
	for (int i = 0; i < 8; i++)
		out[size_t(i)] = uint8_t(counter >> (56 - 8 * i));
	uint8_t nonce[12];
	Nonce(counter, nonce);
	mbedtls_chachapoly_context c;
	mbedtls_chachapoly_init(&c);
	mbedtls_chachapoly_setkey(&c, mSendKey.data());
	mbedtls_chachapoly_encrypt_and_tag(&c, size, nonce, out.data(), 8, data, out.data() + 8, out.data() + 8 + size);
	mbedtls_chachapoly_free(&c);
	return out;
}

std::optional<std::vector<uint8_t>> SealedPair::Open(const uint8_t *data, size_t size) {
	if (size < kSealOverhead)
		return std::nullopt;
	uint64_t counter = 0;
	for (int i = 0; i < 8; i++)
		counter = (counter << 8) | data[i];
	if (counter == 0)
		return std::nullopt;
	if (mAny && counter <= mNewest) {
		const uint64_t behind = mNewest - counter;
		if (behind >= 64 || (mWindow >> behind) & 1)
			return std::nullopt; // too old, or opened already
	}
	const size_t length = size - kSealOverhead;
	std::vector<uint8_t> out(length);
	uint8_t nonce[12];
	Nonce(counter, nonce);
	mbedtls_chachapoly_context c;
	mbedtls_chachapoly_init(&c);
	mbedtls_chachapoly_setkey(&c, mReceiveKey.data());
	const int r = mbedtls_chachapoly_auth_decrypt(&c, length, nonce, data, 8, data + 8 + length, data + 8, out.data());
	mbedtls_chachapoly_free(&c);
	if (r != 0)
		return std::nullopt;
	if (!mAny || counter > mNewest) {
		const uint64_t ahead = mAny ? counter - mNewest : 64;
		mWindow = ahead >= 64 ? 1 : (mWindow << ahead) | 1;
		mNewest = counter;
		mAny = true;
	} else {
		mWindow |= uint64_t(1) << (mNewest - counter);
	}
	return out;
}

} // namespace online
