// End-to-end sealing of the datagrams that go through the room's relay (signal/src/wsrelay.ts): the room
// passes them between members' sockets but cannot read or change them.
//
// Each member makes a key pair for each room (X25519) and sends its public key when it hosts or joins;
// the room hands every member the others' keys. Two members derive a key for each direction from their
// shared secret, the room id and both member numbers (HKDF-SHA-256), and seal every datagram with
// ChaCha20-Poly1305 under a 64-bit counter: 8 bytes of counter and 16 of tag, 24 bytes more per
// datagram. A datagram that was changed, replayed, or sealed for another pair, room or direction does
// not open.
//
// What it does not do: the room hands out the public keys, so a server changed to hand out its own could
// read the datagrams of the games that joined it after the change (as WebRTC's certificate fingerprints,
// which also travel through the server). It keeps the datagrams out of any log, trace or inspection on
// the relay's path, and stops the relay or a member forging a datagram as another member.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace online {

inline constexpr size_t kSealOverhead = 8 + 16;
using SealPublic = std::array<uint8_t, 32>;

// One member's key pair for one room.
class SealKey {
public:
	// A new key pair from the system's random source; nothing when that failed.
	static std::optional<SealKey> Generate();
	// The public key as the room carries it: 43 characters of base64url.
	std::string PublicText() const;
	const SealPublic &Public() const { return mPublic; }

private:
	friend class SealedPair;
	SealPublic mPublic{};
	std::array<uint8_t, 32> mSecret{};
};

// A public key from the room's text, or nothing when it is not 43 characters of base64url.
std::optional<SealPublic> ParseSealPublic(const std::string &text);

// The keys between this member and one other, and the counters that keep each direction in order.
class SealedPair {
public:
	// Nothing when their key is not a usable X25519 public key (one that gives an all-zero secret), or
	// both members have the same number.
	static std::optional<SealedPair> Make(const SealKey &mine, const SealPublic &theirs, const std::string &room,
	                                      int myNumber, int theirNumber);
	// The datagram sealed for the other member: kSealOverhead bytes longer.
	std::vector<uint8_t> Seal(const uint8_t *data, size_t size);
	// The other member's datagram opened, or nothing when it is too short, does not authenticate, or is
	// one this pair already opened or one more than 64 datagrams older than the newest.
	std::optional<std::vector<uint8_t>> Open(const uint8_t *data, size_t size);

private:
	std::array<uint8_t, 32> mSendKey{};
	std::array<uint8_t, 32> mReceiveKey{};
	uint64_t mSent = 0;
	uint64_t mNewest = 0;  // the highest counter opened
	uint64_t mWindow = 0;  // bit i: counter mNewest - i was opened
	bool mAny = false;
};

} // namespace online
