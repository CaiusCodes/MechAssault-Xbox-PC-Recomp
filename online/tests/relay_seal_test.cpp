// End-to-end sealing for the room's relay (net/relay_seal.cpp). Made-up payloads only.
#include "relay_seal.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace online;

static int failures = 0;

#define CHECK(condition)                                                                           \
	do {                                                                                           \
		if (!(condition)) {                                                                        \
			std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);                         \
			++failures;                                                                            \
		}                                                                                          \
	} while (0)

static std::vector<uint8_t> Bytes(const std::string &s) { return {s.begin(), s.end()}; }

int main() {
	auto a = SealKey::Generate(), b = SealKey::Generate(), c = SealKey::Generate();
	CHECK(a && b && c);
	if (!a || !b || !c)
		return 1;
	CHECK(a->Public() != b->Public());
	// the public key's text form goes through the room and back
	const std::string text = a->PublicText();
	CHECK(text.size() == 43);
	CHECK(ParseSealPublic(text) == a->Public());
	for (const std::string bad : {std::string(), text.substr(1), text + "A", "!" + text.substr(1),
	                              text.substr(0, 42) + "B" /* nonzero padding bits */, std::string(43, '=')})
		CHECK(!ParseSealPublic(bad));

	auto ab = SealedPair::Make(*a, b->Public(), "room1", 1, 2);
	auto ba = SealedPair::Make(*b, a->Public(), "room1", 2, 1);
	CHECK(ab && ba);
	if (!ab || !ba)
		return 1;
	const auto hello = Bytes("a game datagram");
	const auto sealed = ab->Seal(hello.data(), hello.size());
	CHECK(sealed.size() == hello.size() + kSealOverhead);
	CHECK(std::string(sealed.begin(), sealed.end()).find("a game datagram") == std::string::npos);
	CHECK(ba->Open(sealed.data(), sealed.size()) == hello);
	// once only
	CHECK(!ba->Open(sealed.data(), sealed.size()));
	// the other way
	const auto back = ba->Seal(hello.data(), hello.size());
	CHECK(ab->Open(back.data(), back.size()) == hello);
	// never its own direction: a sealed datagram sent back to its sender does not open
	auto mine = ab->Seal(hello.data(), hello.size());
	CHECK(!ab->Open(mine.data(), mine.size()));
	CHECK(ba->Open(mine.data(), mine.size()) == hello);
	// any changed byte, counter included, fails
	for (size_t i = 0; i < sealed.size(); i++) {
		auto changed = ab->Seal(hello.data(), hello.size());
		changed[i] ^= 0x20;
		CHECK(!ba->Open(changed.data(), changed.size()));
	}
	CHECK(!ba->Open(sealed.data(), kSealOverhead - 1));
	// an empty datagram seals and opens
	auto empty = ab->Seal(nullptr, 0);
	CHECK(ba->Open(empty.data(), empty.size()) == std::vector<uint8_t>{});
	// out of order within 64 opens once each; older than 64 behind the newest does not
	std::vector<std::vector<uint8_t>> burst;
	for (int i = 0; i < 70; i++)
		burst.push_back(ab->Seal(hello.data(), hello.size()));
	CHECK(ba->Open(burst[69].data(), burst[69].size()) == hello);
	CHECK(ba->Open(burst[10].data(), burst[10].size()) == hello);
	CHECK(!ba->Open(burst[10].data(), burst[10].size()));
	CHECK(!ba->Open(burst[5].data(), burst[5].size()));
	CHECK(ba->Open(burst[6].data(), burst[6].size()) == hello);
	// another room, another member, or a third player's keys: nothing opens
	auto other = SealedPair::Make(*b, a->Public(), "room2", 2, 1);
	auto ca = SealedPair::Make(*c, a->Public(), "room1", 3, 1);
	auto ac = SealedPair::Make(*a, c->Public(), "room1", 1, 3);
	CHECK(other && ca && ac);
	auto next = ab->Seal(hello.data(), hello.size());
	CHECK(!other->Open(next.data(), next.size()));
	CHECK(!ca->Open(next.data(), next.size()));
	auto swapped = SealedPair::Make(*b, a->Public(), "room1", 3, 1); // b claims another member number
	CHECK(swapped && !swapped->Open(next.data(), next.size()));
	CHECK(ba->Open(next.data(), next.size()) == hello);
	auto fromC = ca->Seal(hello.data(), hello.size());
	CHECK(!ba->Open(fromC.data(), fromC.size()));
	CHECK(ac->Open(fromC.data(), fromC.size()) == hello);
	// keys that give no secret, or one member twice
	CHECK(!SealedPair::Make(*a, SealPublic{}, "room1", 1, 2));
	SealPublic one{};
	one[0] = 1;
	CHECK(!SealedPair::Make(*a, one, "room1", 1, 2));
	CHECK(!SealedPair::Make(*a, b->Public(), "room1", 2, 2));
	CHECK(!SealedPair::Make(*a, b->Public(), "room1", 0, 2));

	std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "ok", failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
