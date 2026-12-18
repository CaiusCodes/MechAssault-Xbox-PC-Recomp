// The games list's datagrams in the game's own shape (src/common/datagram_check.cpp), on made-up searches and
// announcements built here the way the game lays them out: no game data. Every malformed one is refused, and random
// damage to a good one is never read past its end (build with -fsanitize=address to check that too).
// c++ -std=c++20 -O1 -Isrc tests/datagram_check_test.cpp src/common/datagram_check.cpp -o datagram_check_test
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "common/datagram_check.h"

namespace mechassault {
bool Rev1() { return true; }  // release.cpp reads the loaded image; these are Rev 1's datagrams
}  // namespace mechassault

using mechassault::AnnouncementOk;
using mechassault::DatagramOk;
using mechassault::SearchOk;
using Bytes = std::vector<uint8_t>;

static int g_failures = 0;
#define CHECK(c)                                               \
    do {                                                       \
        if (!(c)) {                                            \
            std::printf("FAILED line %d: %s\n", __LINE__, #c); \
            g_failures++;                                      \
        }                                                      \
    } while (0)

static void U16(Bytes& b, uint16_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); }
static void U32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back(uint8_t(v >> 8 * i)); }

static void Number(Bytes& b, uint16_t tag, uint32_t v) {
    U16(b, tag), U16(b, 0);
    do {
        const uint8_t low = v & 0x7F;
        v >>= 7;
        b.push_back(v ? low | 0x80 : low);
    } while (v);
}

static void Text(Bytes& b, uint16_t tag, const std::u16string& s) {
    U16(b, tag), U16(b, 0x10), U32(b, uint32_t(2 * (s.size() + 1)));
    for (char16_t c : s) U16(b, uint16_t(c));
    U16(b, 0);
}

static Bytes Header() {
    Bytes b = {0x88, 0xE1, 0x64, 0xC8, 0x2B};
    for (int i = 0; i < 8; i++) b.push_back(uint8_t(0x30 + i));  // the searcher's id
    b.push_back(1), b.push_back(0x12), b.push_back(0x34), b.push_back(0x01), b.push_back(0);  // and its clock
    while (b.size() < 34) b.push_back(0xFF);
    const uint8_t xnaddr[36] = {10, 1, 2, 3, 0, 0, 0, 0, 0, 0, 0x00, 0x50, 0xF2, 1, 2, 3};
    b.insert(b.end(), xnaddr, xnaddr + 36);
    for (int i = 0; i < 24; i++) b.push_back(uint8_t(i * 7));  // session id and key
    return b;
}

// an announcement laid out as the game's are: two texts, six numbers, a text, three numbers
static Bytes Announcement(const std::u16string& name = u"Pilot One", const std::u16string& path = u"\\Maps\\Arena.map",
                          const std::u16string& title = u"Arena") {
    Bytes b = Header();
    Text(b, 1, name);
    Text(b, 2, path);
    Number(b, 3, 20), Number(b, 4, 0xF4C2A1B3u), Number(b, 5, 10), Number(b, 6, 6), Number(b, 7, 10);
    Number(b, 8, 14);
    Text(b, 9, title);
    Number(b, 10, 0xC864E188u), Number(b, 11, 0), Number(b, 12, 0);
    return b;
}

// each check gets a buffer exactly its size, so a read past the end is a heap overflow the sanitizer sees
static bool Ok(const Bytes& b) {
    std::unique_ptr<uint8_t[]> exact(new uint8_t[b.size() ? b.size() : 1]);
    if (!b.empty()) std::memcpy(exact.get(), b.data(), b.size());
    return DatagramOk(1001, exact.get(), int(b.size()));
}

int main() {
    {  // per field (2026-12-18): the host's name, the game type and the most players in the game's own ranges
        auto with = [](uint32_t type, uint32_t most) {
            Bytes b = Header();
            Text(b, 1, u"Pilot One");
            Text(b, 2, u"\\Maps\\Arena.map");
            Number(b, 3, 20), Number(b, 4, 1), Number(b, 5, type), Number(b, 6, most), Number(b, 7, 10);
            Number(b, 8, 14);
            Text(b, 9, u"Arena");
            Number(b, 10, 1), Number(b, 11, 0), Number(b, 12, 0);
            return b;
        };
        CHECK(Ok(with(0, 1)) && Ok(with(15, 16)) && Ok(with(6, 4)));
        CHECK(!Ok(with(16, 6)) && !Ok(with(200, 6)) && !Ok(with(0xFFFFFFFFu, 6)));
        CHECK(!Ok(with(1, 0)) && !Ok(with(1, 17)) && !Ok(with(1, 1000)));
        CHECK(Ok(Announcement(std::u16string(31, u'N'))));    // 31 characters and the terminator: the most
        CHECK(!Ok(Announcement(std::u16string(32, u'N'))));   // one more
    }

    // searches
    Bytes search = {0x88, 0xE1, 0x64, 0xC8, 0x2A, 1, 2, 3, 4, 5, 6, 7, 8, 0x55, 0x66, 0, 0};
    CHECK(SearchOk(search.data(), int(search.size())) && Ok(search));
    Bytes s2 = search;
    s2[13] = 0xF6, s2[14] = 0x05, s2[15] = 0x01;  // its clock past 65.5 s
    CHECK(Ok(s2));
    CHECK(!Ok(Bytes(search.begin(), search.end() - 1)));
    s2 = search;
    s2[4] = 0x2B;
    CHECK(!Ok(s2));
    s2 = search;
    s2[0] ^= 1;
    CHECK(!Ok(s2));

    // good announcements of different sizes
    const Bytes good = Announcement();
    CHECK(AnnouncementOk(good.data(), int(good.size())) && Ok(good));
    CHECK(Ok(Announcement(u"A", u"\\M\\B.c", u"B")));
    CHECK(Ok(Announcement(u"P\u00e9lot \u00d8ne", u"\\Maps\\Long_Name-2.map", u"Long Name 2")));
    CHECK(Ok(Announcement(u"Pilot", u"\\Maps\\Arena.map", std::u16string(63, u'x'))));  // a 128-byte map title
    CHECK(Announcement().size() != Announcement(u"Somebody Else").size());

    // header
    Bytes b = good;
    b[0] = 0;
    CHECK(!Ok(b));
    b = good;
    b[4] = 0x2A;
    CHECK(!Ok(b));
    CHECK(!Ok(Bytes(good.begin(), good.begin() + 93)));
    CHECK(!Ok(Bytes(good.begin(), good.begin() + 94)));  // no fields at all

    // texts
    CHECK(!Ok(Announcement(u"Pilot", u"\\Maps\\Arena.map", std::u16string(64, u'x'))));  // 130 bytes
    CHECK(!Ok(Announcement(u"bell\u0007")));
    CHECK(!Ok(Announcement(u"half \xD800 a pair")));
    CHECK(!Ok(Announcement(u"Pilot", u"\\Maps\\..\\..\\x.map")));
    CHECK(!Ok(Announcement(u"Pilot", u"C:\\x.map")));
    CHECK(!Ok(Announcement(u"Pilot", u"Maps\\x.map")));
    CHECK(!Ok(Announcement(u"Pilot", u"\\Maps/x.map")));
    CHECK(!Ok(Announcement(u"Pilot", u"\\Maps\\\\x.map")));
    CHECK(!Ok(Announcement(u"Pilot", u"\\Maps\\")));
    CHECK(!Ok(Announcement(u"Pilot", u"\\Maps\\x%s.map")));
    const int name_len = 94 + 4;  // where the first text's byte count is
    b = good;
    b[name_len] = 0xFF, b[name_len + 1] = 0xFF, b[name_len + 2] = 0xFF, b[name_len + 3] = 0xFF;  // longer than it all
    CHECK(!Ok(b));
    b = good;
    b[name_len] += 1;  // odd
    CHECK(!Ok(b));
    b = good;
    b[name_len] -= 2;  // its terminator is no longer its last character
    CHECK(!Ok(b));
    b = good;
    b[name_len + 4 + 2] = 0, b[name_len + 4 + 3] = 0;  // a terminator inside it
    CHECK(!Ok(b));

    // fields
    // fields: the twelve, in order, each its own kind; more may follow
    b = good;
    Number(b, 13, 7), Text(b, 20, u"later");
    CHECK(Ok(b));
    b = good;
    Number(b, 12, 1);  // twice
    CHECK(!Ok(b));
    b = good;
    Number(b, 33, 1);
    CHECK(!Ok(b));
    b = good;
    Number(b, 14, 1), Number(b, 13, 1);  // out of order
    CHECK(!Ok(b));
    b = Header();
    Text(b, 2, u"\\M\\B.c"), Text(b, 1, u"Pilot");  // out of order
    CHECK(!Ok(b));
    b = Header();
    Text(b, 1, u"Pilot"), Number(b, 2, 5);  // a number where the mission's file goes
    CHECK(!Ok(b));
    b = Header();
    Number(b, 0, 1);
    CHECK(!Ok(b));
    b = good;
    b[94 + 2] = 0x11;  // a type the game does not send
    CHECK(!Ok(b));
    b = good;
    Number(b, 13, 1);
    CHECK(Ok(b));
    b.pop_back(), b.push_back(0x80), b.push_back(0x80), b.push_back(0x80), b.push_back(0x80), b.push_back(0x10);
    CHECK(!Ok(b));  // more than 32 bits
    b.pop_back(), b.push_back(0x80), b.push_back(0x01);
    CHECK(!Ok(b));  // six bytes
    b = good;
    Number(b, 13, 300);
    b.pop_back();  // cut inside the number
    CHECK(!Ok(b));
    b = good;
    b.push_back(0);  // a byte after the last field
    CHECK(!Ok(b));
    b = good;
    while (b.size() < 600) b.push_back(0);
    CHECK(!Ok(b));

    // every cut of a good one is refused, and random damage is never read past the end
    for (size_t n = 0; n < good.size(); n++) CHECK(!Ok(Bytes(good.begin(), good.begin() + n)));
    std::mt19937 rng(1);
    int accepted = 0;
    for (int i = 0; i < 200000; i++) {
        Bytes m = good;
        const int flips = 1 + int(rng() % 4);
        for (int f = 0; f < flips; f++) {
            const size_t at = 94 + rng() % (m.size() - 94);
            switch (rng() % 3) {
                case 0: m[at] ^= uint8_t(1u << (rng() % 8)); break;
                case 1: m[at] = uint8_t(rng()); break;
                default: m.resize(at); break;
            }
            if (m.size() <= 94) break;
        }
        accepted += Ok(m);
    }
    std::printf("random damage: %d of 200000 still well formed\n", accepted);

    // the game's own traffic (port 1000): its length, a packet header, and for kind 7 the messages' lengths, which
    // must add up to the block that follows and fill the datagram exactly (made-up bytes)
    auto Finish = [](Bytes d) {
        d.insert(d.begin(), {0, 0});
        d[0] = uint8_t(d.size() - 2), d[1] = uint8_t((d.size() - 2) >> 8);
        return d;
    };
    auto Put = [](Bytes& d, int length, uint8_t fill) {  // a block: its length (1 or 2 bytes) and its bytes
        if (length > 0x7F) d.push_back(uint8_t(0x80 | length >> 8));
        d.push_back(uint8_t(length));
        d.insert(d.end(), size_t(length), fill);
    };
    auto Kind7 = [&](std::initializer_list<int> messages, uint8_t h3 = 0x02) {
        Bytes d = {0x10, 0x20, 0x30, h3, 0x00, uint8_t(messages.size())};
        uint8_t high = 0;
        int i = 0, total = 0;
        for (int m : messages) high |= uint8_t((m >> 8) << 2 * i++), total += m;
        d.push_back(high);
        for (int m : messages) d.push_back(uint8_t(m));
        d.push_back(0x01);  // the byte after the lengths
        Put(d, total, 0x11);  // each message's type, 17, and its bytes
        return Finish(d);
    };
    auto GameOk = [](const Bytes& d) { return DatagramOk(1000, d.data(), int(d.size())); };
    CHECK(GameOk(Kind7({26})));
    CHECK(GameOk(Kind7({60, 7})));
    CHECK(GameOk(Kind7({1, 2, 3, 4})));
    CHECK(GameOk(Kind7({300})));           // a length past 255 (high bits) and a 2-byte block length
    CHECK(GameOk(Kind7({1000, 200, 5})));  // up to the datagram limit
    for (uint8_t k : {0x02, 0x04, 0x08, 0x0E, 0x34, 0x72, 0xF2}) CHECK(GameOk(Kind7({5}, k)));  // bytes giving kind 7
    CHECK(GameOk(Finish({0x10, 0x20, 0x30, 0x10, 0x05, 0x00})));  // kind 1: 2 bytes
    CHECK(GameOk(Finish({0x10, 0x20, 0x30, 0x40})));              // kind 4: nothing more
    Bytes second = {0x10, 0x20, 0x30, 0x41};                      // bit 0: a second block
    Put(second, 3, 0x11);
    CHECK(GameOk(Finish(second)));

    // the count must fit the game's 5-byte field, and a message cannot be empty
    Bytes over = Kind7({1, 1, 1, 1});
    over[7] = 5;
    CHECK(!GameOk(over));
    for (int n = 5; n < 256; n++) {  // a count past the field, with plenty of bytes after it
        Bytes d = {0x10, 0x20, 0x30, 0x02, 0x00, uint8_t(n)};
        d.resize(298, 0x41);
        CHECK(!GameOk(Finish(d)));
    }
    Bytes none = Kind7({1});
    none[7] = 0;
    CHECK(!GameOk(none));  // no messages
    Bytes empty = Finish({0x10, 0x20, 0x30, 0x02, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00});
    CHECK(!GameOk(empty));  // one message of no bytes
    Bytes empty2 = Kind7({4, 4});
    empty2[10] = 0, empty2[12] = 8;  // the second message empty, the block still adding up
    CHECK(!GameOk(empty2));

    // each message must start with a type the game registered (0 to 44)
    auto TypeAt = [](std::initializer_list<int> messages, int which) {  // where message `which` starts
        int total = 0, at = 2 + 4 + 3 + int(messages.size()) + 1, i = 0;
        for (int m : messages) total += m;
        at += total > 0x7F ? 2 : 1;
        for (int m : messages) {
            if (i++ == which) break;
            at += m;
        }
        return size_t(at);
    };
    for (int type : {0, 1, 17, 44}) {
        Bytes d = Kind7({26});
        d[TypeAt({26}, 0)] = uint8_t(type);
        CHECK(GameOk(d));
    }
    for (int type : {45, 46, 0x80, 0xFF}) {
        Bytes d = Kind7({26});
        d[TypeAt({26}, 0)] = uint8_t(type);
        CHECK(!GameOk(d));
        Bytes two = Kind7({300, 4, 9});  // a later message too
        two[TypeAt({300, 4, 9}, 2)] = uint8_t(type);
        CHECK(!GameOk(two));
        two[TypeAt({300, 4, 9}, 2)] = 44;
        CHECK(GameOk(two));
    }

    // the lengths and the block must agree and fill the datagram exactly
    Bytes more = Kind7({8});
    more[9] = 9;
    CHECK(!GameOk(more));  // the message says 9, the block 8
    Bytes extra = Kind7({8});
    extra.push_back(0);
    extra[0]++;
    CHECK(!GameOk(extra));  // a byte left over
    Bytes cut = Kind7({8});
    cut.pop_back();
    cut[0]--;
    CHECK(!GameOk(cut));  // the block runs past the end
    for (size_t n = 0; n < cut.size(); n++) {  // every cut of a good one
        Bytes c(cut.begin(), cut.begin() + n);
        if (c.size() >= 2) c[0] = uint8_t(c.size() - 2), c[1] = 0;
        CHECK(!GameOk(c));
    }
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30, 0x10, 0x05})));       // kind 1 short
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30, 0x40, 0x00})));       // kind 4 with a byte left over
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30, 0x41})));             // bit 0 without its block
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30})));                   // shorter than any header
    CHECK(!GameOk(Bytes{}));
    Bytes lie = Finish({0x10, 0x20, 0x30, 0x40});
    lie[0]++;
    CHECK(!GameOk(lie));  // its length is not the rest's size

    // random damage to good ones is never read past the end (AddressSanitizer)
    int game_accepted = 0;
    const Bytes samples[] = {Kind7({26}), Kind7({60, 7}), Kind7({300, 2}), Finish({0x10, 0x20, 0x30, 0x10, 5, 0})};
    for (int i = 0; i < 200000; i++) {
        Bytes m = samples[rng() % 4];
        for (int f = 1 + int(rng() % 3); f > 0; f--) {
            const size_t at = 2 + rng() % (m.size() - 2);
            if (rng() % 4 == 0) m.resize(at); else m[at] = uint8_t(rng());
            if (m.size() <= 2) break;
        }
        if (m.size() >= 2 && rng() % 2) m[0] = uint8_t(m.size() - 2), m[1] = uint8_t((m.size() - 2) >> 8);
        game_accepted += GameOk(m);
    }
    std::printf("game traffic damage: %d of 200000 still well formed\n", game_accepted);

    std::printf(g_failures ? "%d FAILED\n" : "ok (%d failures)\n", g_failures);
    return g_failures ? 1 : 0;
}
