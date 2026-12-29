// The games list's datagrams in the game's own shape (src/common/datagram_check.cpp), on made-up searches and
// announcements built here the way the game lays them out: no game data. Then the game's own traffic: one made-up
// message of each of its 45 types, the limits on each, and a few datagrams from captures of real games. Every malformed one is refused, and random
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

    // (2026-12-29) a newer copy's announcement ends in its version (sdk/runtime/xdk/lan_ping.h: "MAPV", the text, its
    // byte count). This check is v0.8.8's own, so v0.8.8 and older copies drop it and never list a newer copy's game
    for (const char* version : {"v0.8.9", "v", "v0.8.8+12 (abc1234)*", "v10.10.10+999 (0123456789ab)*"}) {
        Bytes tagged = good;
        tagged.insert(tagged.end(), {'M', 'A', 'P', 'V'});
        tagged.insert(tagged.end(), version, version + std::strlen(version));
        tagged.push_back(uint8_t(std::strlen(version)));
        CHECK(!Ok(tagged));
    }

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
    // must add up to the block that follows and fill the datagram exactly, and each message as the game reads it
    auto Finish = [](Bytes d) {
        d.insert(d.begin(), {0, 0});
        d[0] = uint8_t(d.size() - 2), d[1] = uint8_t((d.size() - 2) >> 8);
        return d;
    };
    auto GameOk = [](const Bytes& d) { return DatagramOk(1000, d.data(), int(d.size())); };
    // a kind 7 datagram holding these messages: byte 5 gives their count in bits 1 to 3 (plus `bits`), byte 7 too
    auto Pack = [&](const std::vector<Bytes>& messages, uint8_t bits = 0x00) {
        const int n = int(messages.size());
        Bytes d = {0x10, 0x20, 0x30, uint8_t(bits | n << 1), 0x00, uint8_t(n)};
        uint8_t high = 0;
        int total = 0;
        for (int i = 0; i < n; i++) high |= uint8_t((messages[i].size() >> 8) << 2 * i), total += int(messages[i].size());
        d.push_back(high);
        for (const Bytes& m : messages) d.push_back(uint8_t(m.size()));
        d.push_back(0x00);  // the byte after the lengths
        if (total > 0x7F) d.push_back(uint8_t(0x80 | total >> 8));
        d.push_back(uint8_t(total));
        for (const Bytes& m : messages) d.insert(d.end(), m.begin(), m.end());
        return Finish(d);
    };
    auto Join = [](std::initializer_list<Bytes> parts) {
        Bytes all;
        for (const Bytes& p : parts) all.insert(all.end(), p.begin(), p.end());
        return all;
    };
    auto Fill = [](uint8_t type, int bytes, uint8_t with = 0x01) {
        Bytes m = {type};
        m.insert(m.end(), size_t(bytes), with);
        return m;
    };
    auto Narrow = [](const std::string& s) {  // a text: its length (1 byte, or 2 with the top bit) and its bytes
        Bytes b;
        if (s.size() > 0x7F) b.push_back(uint8_t(0x80 | s.size() >> 8));
        b.push_back(uint8_t(s.size()));
        b.insert(b.end(), s.begin(), s.end());
        return b;
    };
    auto Wide = [](const std::string& s) {
        Bytes b = {uint8_t(s.size())};
        for (char c : s) b.push_back(uint8_t(c)), b.push_back(0);
        return b;
    };
    // a player's machine with a controller record for each mask bit, each with this name
    auto Peer = [&](uint8_t mask, const std::string& name = "Pilot") {
        Bytes b = {0x01, 0x01, 0x00, mask, 0x00};
        U32(b, 0xFFFFFFFF), U32(b, 0xFFFFFFFF), b.push_back(0x00);
        for (int i = 0; i < 4; i++) {
            if (!(mask & 1 << i)) continue;
            b.push_back(0x00);
            Bytes w = Wide(name);
            b.insert(b.end(), w.begin(), w.end());
            U32(b, 0x6A95), U32(b, 0), b.insert(b.end(), {0, 0, 0, 0});
            b.insert(b.end(), {0x00, 0xFF}), b.insert(b.end(), 28, 0x00);
        }
        return b;
    };
    // a game's settings: 76 bytes, then the game's 12 settings: texts 1, 2 and 9, numbers the rest
    auto Settings = [&](uint32_t first_id = 0x100001, Bytes first = {}, bool own = false) {
        Bytes b(76, 0x00);
        auto text = [&](uint32_t id, const std::string& s) {
            U32(b, id), U32(b, uint32_t(2 * s.size() + 2));
            for (char c : s) b.push_back(uint8_t(c)), b.push_back(0);
            b.push_back(0), b.push_back(0);
        };
        if (!own) text(first_id, "Host");
        else U32(b, first_id), b.insert(b.end(), first.begin(), first.end());
        text(0x100002, "\\Folder\\Map.ext");
        for (uint32_t id = 3; id <= 8; id++) U32(b, id), b.push_back(uint8_t(id * 2));
        text(0x100009, "Map");
        for (uint32_t id = 10; id <= 12; id++) U32(b, id), b.push_back(uint8_t(id * 2));
        return b;
    };

    // one good message of every type (made-up values, laid out as each class reads them)
    Bytes msg[45];
    msg[0] = Join({{0x00}, {0x95, 0x6A, 0, 0}, {0x00, 0x01}});  // D, controller, slot
    msg[1] = Join({{0x01, 0x0A, 0, 0, 0}, Narrow("Pilot"), Narrow("\\Folder\\Map.ext")});
    msg[2] = Join({{0x02}, {0, 0, 0, 0}, {0x03, 0x00}});
    msg[3] = {0x03, 0x01, 0x02, 0x01};                // flag, controller, slot
    msg[4] = Join({{0x04, 0x02}, Bytes(16, 0x04)});   // count 2, 8 bytes each
    msg[5] = {0x05, 0x01};
    msg[6] = {0x06};
    msg[7] = {0x07, 1, 2};
    msg[8] = {0x08, 0x03, 0x01, 0x05};                // controller, slot, B
    msg[9] = Join({{0x09, 0, 0, 0x01}, Bytes(8, 0x09)});
    msg[10] = Fill(10, 5);
    msg[11] = Fill(11, 14);
    msg[12] = Fill(12, 5);
    msg[13] = Fill(13, 3);
    msg[14] = {0x0E};
    msg[15] = Fill(15, 4);
    msg[16] = Fill(16, 12);
    msg[17] = Fill(17, 25);                           // the last W is not 0: no D after it
    msg[18] = Join({{18, 0x52, 0, 0, 0, 0x01, 0x00}, {0, 0}, {0x01}, {0, 0}, Bytes(19, 0x12)});  // count 1
    msg[19] = Fill(19, 14);
    msg[20] = Fill(20, 30);
    msg[21] = Fill(21, 33);
    msg[22] = Fill(22, 21);
    msg[23] = Fill(23, 11);
    msg[24] = Fill(24, 8);
    msg[25] = Fill(25, 33);
    msg[26] = Fill(26, 16);
    msg[27] = Fill(27, 3);
    msg[28] = Fill(28, 14);
    msg[29] = Fill(29, 7);
    msg[30] = Fill(30, 7);
    msg[31] = Join({{31, 0x01}, Narrow("Name"), Bytes(8, 0x31)});
    msg[32] = Fill(32, 8);
    msg[33] = Join({{33}, Peer(0x01), {0x00}});
    msg[34] = Join({{34, 0, 0, 0, 0}, Bytes(36, 0x00), Peer(0x03), {0x00}, Settings()});
    msg[35] = Join({{35}, Peer(0x01)});
    msg[36] = Fill(36, 8);
    msg[37] = Fill(37, 3);
    msg[38] = Fill(38, 4);
    msg[39] = Fill(39, 9);
    msg[40] = Fill(40, 9);
    msg[41] = Fill(41, 61);
    msg[42] = Fill(42, 12);
    msg[43] = Join({{43}, Bytes(8, 0x00), {0x88}, {0, 0, 0, 0}, Settings()});
    msg[44] = Fill(44, 3);
    for (int t = 0; t < 45; t++) {
        CHECK(GameOk(Pack({msg[t]})));
        Bytes shorter = msg[t];  // one byte less is never a message
        if (shorter.size() > 1) {
            shorter.pop_back();
            CHECK(!GameOk(Pack({shorter})));
        }
        CHECK(!GameOk(Pack({Join({msg[t], {0x2D}})})));  // a byte more starts a type the game does not have
        CHECK(GameOk(Pack({Join({msg[t], msg[6]})})));   // ... or another message
    }
    for (int type = 45; type < 256; type++) CHECK(!GameOk(Pack({{uint8_t(type)}})));

    // several messages in one length, as the game sends them, and up to 4 lengths
    CHECK(GameOk(Pack({Join({msg[0], msg[2]})})));
    CHECK(GameOk(Pack({Join({msg[22], msg[22], msg[22], msg[22], msg[22]})})));
    CHECK(GameOk(Pack({msg[1], msg[43]})));
    CHECK(GameOk(Pack({msg[5], msg[4], msg[17], msg[44]})));
    CHECK(GameOk(Pack({msg[34], msg[35]})));  // past 255 bytes: a length's high bits, a 2-byte block length
    {
        Bytes stretch;  // up to the datagram limit
        while (stretch.size() + msg[41].size() <= 1000) stretch = Join({stretch, msg[41]});
        CHECK(GameOk(Pack({stretch, Join({msg[41], msg[41]})})));
    }
    // the other kinds of packet and the second block (bit 0) are as before
    CHECK(GameOk(Finish({0x10, 0x20, 0x30, 0x10, 0x05, 0x00})));  // kind 1: 2 bytes
    CHECK(GameOk(Finish({0x10, 0x20, 0x30, 0x40})));              // kind 4: nothing more
    CHECK(GameOk(Finish({0x10, 0x20, 0x30, 0x41, 0x03, 0x11, 0x11, 0x11})));  // bit 0: a second block
    for (uint8_t bits : {0x10, 0x30, 0x70, 0xF0}) CHECK(GameOk(Pack({msg[17]}, bits)));

    // real datagrams from captures of copies of the game (2026-12-18), the player's name made up
    const char* real[] = {
        "0e00ba1e041202010004000403010001",                          // type 3
        "0b009f48021205010001030106",                                // type 6
        "1d001c2706140302000e04001200956a00000001020000000000012c000000",  // types 0 and 2 in one, 44
        "1100c160033409020004020c062c0000000500",                    // 44, 5
        "24005b3e0b020001001a001a118b021b034919800f0000000000006d5e503d00000000000101",  // 17
        "2900d8b606020001001f001f12320e000001000000010000000000000000a6ec1bab031c08000000000000",  // 18
        "2c0084bc061211010022002215201cb6022b7f000001000080d97f000000000000b5c861443737c742f6c3f64205",  // 21
        "1b00012605020001001102111a026b1d00000000000100000000000000",  // 26
        "7800271106122301006e006e16ffffffff01010000ba6b0000290dcc03e51201010016ffffffff02010000ba6b0000"
        "bb12c603520d01010016ffffffff03010000ba6b000062113f02b41801010016ffffffff04010000bb6b00000c0f3602"
        "fa0701010016ffffffff05010000ba6b000018109f021a10010100",  // 5 of type 22
        "5600378006141002000f3c004b0b457e00000100000050b22b4101001980a36a00019173004100000000000000000000"
        "000000000000000000000000000011011c1b03f1077c2b00000000b80247b7004101000099330100",  // 11; 25, 17
        "6d006c540602000100630063127d0107000000010000800000010022490100000101005c0082083d80858015808f8119"
        "80a36a00000000000000000000000000000000000000000000000000000000000011651a2203cc0be2018e0c0000e604"
        "959020420100009933000001000080",  // 18 with 2 entries; 25; 17 with the extra D
        "4600d95606020001003c003c139b0d0700000001009f165506040013c917070001000101001355060500118c1a26036f"
        "0c9002d90c0000f3049a0c23420100009933000001000080",  // 19 x3, 17
        "4f00c15a0012010100450045230101010100ffffffffffffffff000005500069006c006f007400956a0000000000000000"
        "0000010000000000000000000000000000000000000000000000000000000000",  // 35, the name made up
    };
    auto Hex = [](const char* h) {
        Bytes b;
        for (; h[0] && h[1]; h += 2) b.push_back(uint8_t(std::stoi(std::string(h, 2), nullptr, 16)));
        return b;
    };
    for (const char* h : real) {
        const Bytes d = Hex(h);
        CHECK(GameOk(d));
        if (!GameOk(d)) std::printf("  real: %s\n", h);
    }

    // the count in byte 5 must be byte 7's (the game walks by byte 5)
    for (int n = 1; n <= 4; n++)
        for (int bits = 0; bits < 8; bits++) {
            Bytes d = Pack(std::vector<Bytes>(size_t(n), msg[6]));
            d[5] = uint8_t((d[5] & ~0x0E) | bits << 1);
            CHECK(GameOk(d) == (bits == n));
        }
    // the count must fit the game's 5-byte field, and a message cannot be empty
    for (int n = 5; n < 256; n++) {
        Bytes d = {0x10, 0x20, 0x30, uint8_t((n & 7) << 1), 0x00, uint8_t(n)};
        d.resize(298, 0x06);
        CHECK(!GameOk(Finish(d)));
    }
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00})));  // one message of no bytes
    {
        Bytes d = Pack({msg[5], msg[5]});
        d[10] = 0, d[11] = 4;  // the first empty, the second 4, the block still adding up
        CHECK(!GameOk(d));
    }

    // a controller is 0 to 3 (types 0, 2, 3, 8)
    for (int c = 0; c < 256; c++) {
        Bytes m0 = msg[0], m2 = msg[2], m3 = msg[3], m8 = msg[8];
        m0[5] = m2[5] = m3[2] = m8[1] = uint8_t(c);
        for (const Bytes& m : {m0, m2, m3, m8}) CHECK(GameOk(Pack({m})) == (c < 4));
    }
    // a count is at most the room its arrays have: 8 for types 4 and 9, 4 for type 18
    for (int count = 0; count <= 12; count++) {
        Bytes m4 = Join({{0x04, uint8_t(count)}, Bytes(size_t(8 * count), 0x04)});
        Bytes m9 = Join({{0x09, 0, 0, uint8_t(count)}, Bytes(size_t(8 * count), 0x09)});
        Bytes m18 = Join({{18, 0x52, 0, 0, 0, 0x01, 0x00}, {0, 0}, {uint8_t(count)}, {0, 0}, Bytes(size_t(19 * count), 0x12)});
        CHECK(GameOk(Pack({m4})) == (count <= 8));
        CHECK(GameOk(Pack({m9})) == (count <= 8));
        CHECK(GameOk(Pack({m18})) == (count <= 4));
    }
    // a W of 0 brings a D after it (types 17, 18)
    {
        Bytes m17 = Fill(17, 25);
        m17[24] = m17[25] = 0;
        CHECK(!GameOk(Pack({m17})));
        CHECK(GameOk(Pack({Join({m17, {1, 2, 3, 4}})})));
        Bytes m18 = msg[18];
        m18[5] = m18[6] = 0;
        CHECK(!GameOk(Pack({m18})));
        m18.insert(m18.begin() + 7, {9, 9, 9, 9});
        CHECK(GameOk(Pack({m18})));
    }
    // a text leaves room for its terminator in the object it is read into
    auto Name1 = [&](size_t name, size_t path) {
        return Pack({Join({{0x01, 0, 0, 0, 0}, Narrow(std::string(name, 'n')), Narrow(std::string(path, 'p'))})});
    };
    CHECK(GameOk(Name1(31, 259)) && GameOk(Name1(0, 0)));
    CHECK(!GameOk(Name1(32, 10)) && !GameOk(Name1(200, 10)) && !GameOk(Name1(10, 260)) && !GameOk(Name1(10, 1000)));
    for (size_t n : {34, 35, 80}) CHECK(GameOk(Pack({Join({{31, 0x00}, Narrow(std::string(n, 't'))})})) == (n <= 34));
    for (size_t n : {32, 33, 60}) CHECK(GameOk(Pack({Join({{35}, Peer(0x01, std::string(n, 'w'))})})) == (n <= 32));
    // a player's machine has 4 controllers
    for (int mask = 0; mask < 256; mask++) CHECK(GameOk(Pack({Join({{35}, Peer(uint8_t(mask))})})) == (mask < 16));
    // a game's settings: the kinds the game reads, a text with its terminator, nothing past the end
    auto Type43 = [&](uint32_t id, Bytes value) {
        return Pack({Join({{43}, Bytes(8, 0x00), {0x88}, {0, 0, 0, 0}, Settings(id, value, true)})});
    };
    CHECK(GameOk(Type43(0x100001, {4, 0, 0, 0, 'a', 0, 0, 0})));
    CHECK(!GameOk(Type43(0x100001, {4, 0, 0, 0, 'a', 0, 'b', 0})));    // no terminator
    CHECK(!GameOk(Type43(0x100001, {3, 0, 0, 0, 'a', 0, 0})));         // odd
    CHECK(!GameOk(Type43(0x100001, {0, 0, 0, 0})));                    // nothing
    CHECK(!GameOk(Type43(0x100001, {0xFF, 0xFF, 0xFF, 0x7F, 0, 0})));  // past the end
    CHECK(!GameOk(Type43(0x200001, {0, 0, 0, 0})));  // bytes: no definition is
    CHECK(!GameOk(Type43(0xF00001, {})));
    for (uint32_t kind = 3; kind < 15; kind++) CHECK(!GameOk(Type43(kind << 20 | 1, {0, 0, 0, 0})));
    // each setting names one of the game's 12 definitions (low 16 bits less 1), of that definition's kind
    for (uint32_t low : {0u, 13u, 14u, 0x100u, 0xFFFFu}) CHECK(!GameOk(Type43(0x100000 | low, {4, 0, 0, 0, 'a', 0, 0, 0})));
    CHECK(GameOk(Type43(0x100009, {4, 0, 0, 0, 'a', 0, 0, 0})));   // the third text
    CHECK(!GameOk(Type43(0x000001, {0x05})));                        // the host's name as a number
    CHECK(!GameOk(Type43(0x100003, {4, 0, 0, 0, 'a', 0, 0, 0})));   // a number as a text
    CHECK(GameOk(Type43(0x100003 & 0xFFFF, {0x05})));
    CHECK(!GameOk(Type43(0x10000D, {4, 0, 0, 0, 'a', 0, 0, 0})));
    CHECK(GameOk(Type43(0x000003, {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01})));  // 10 bytes
    CHECK(!GameOk(Type43(0x000003, {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01})));
    {
        Bytes longest = {64, 0, 0, 0}, over = {66, 0, 0, 0};  // the host's name: 0x20 characters with the terminator
        longest.insert(longest.end(), 62, 'a'), longest.insert(longest.end(), {0, 0});
        over.insert(over.end(), 64, 'a'), over.insert(over.end(), {0, 0});
        CHECK(GameOk(Type43(0x100001, longest)));
        CHECK(!GameOk(Type43(0x100001, over)));
    }
    // type 34 with a negative first number has nothing more
    CHECK(GameOk(Pack({{34, 0xFF, 0xFF, 0xFF, 0xFF}})));
    CHECK(!GameOk(Pack({{34, 0xFF, 0xFF, 0xFF, 0x7F}})));

    // the lengths and the block must agree and fill the datagram exactly
    Bytes more = Pack({msg[24]});
    more[9] = 10;
    CHECK(!GameOk(more));  // the message says 10, the block 9
    Bytes extra = Pack({msg[24]});
    extra.push_back(0);
    extra[0]++;
    CHECK(!GameOk(extra));  // a byte left over
    Bytes cut = Pack({msg[24]});
    cut.pop_back();
    cut[0]--;
    CHECK(!GameOk(cut));  // the block runs past the end
    for (size_t n = 0; n < cut.size(); n++) {  // every cut of a good one
        Bytes c(cut.begin(), cut.begin() + n);
        if (c.size() >= 2) c[0] = uint8_t(c.size() - 2), c[1] = 0;
        CHECK(!GameOk(c));
    }
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30, 0x10, 0x05})));  // kind 1 short
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30, 0x40, 0x00})));  // kind 4 with a byte left over
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30, 0x41})));        // bit 0 without its block
    CHECK(!GameOk(Finish({0x10, 0x20, 0x30})));              // shorter than any header
    CHECK(!GameOk(Bytes{}));
    Bytes lie = Finish({0x10, 0x20, 0x30, 0x40});
    lie[0]++;
    CHECK(!GameOk(lie));  // its length is not the rest's size

    // random damage to good ones is never read past the end (AddressSanitizer)
    int game_accepted = 0;
    std::vector<Bytes> samples;
    for (int t = 0; t < 45; t++) samples.push_back(Pack({msg[t]}));
    for (const char* h : real) samples.push_back(Hex(h));
    for (int i = 0; i < 400000; i++) {
        Bytes m = samples[rng() % samples.size()];
        for (int f = 1 + int(rng() % 3); f > 0; f--) {
            const size_t at = 2 + rng() % (m.size() - 2);
            if (rng() % 4 == 0) m.resize(at); else m[at] = uint8_t(rng());
            if (m.size() <= 2) break;
        }
        if (m.size() >= 2 && rng() % 2) m[0] = uint8_t(m.size() - 2), m[1] = uint8_t((m.size() - 2) >> 8);
        game_accepted += GameOk(m);
    }
    std::printf("game traffic damage: %d of 400000 still well formed\n", game_accepted);

    std::printf(g_failures ? "%d FAILED\n" : "ok (%d failures)\n", g_failures);
    return g_failures ? 1 : 0;
}
