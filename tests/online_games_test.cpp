// Online Play's games list hooks (src/common/online_games.cpp): a search as the game's own, and a listed announcement
// fitted to answer one search, on the layout of the game's searches and answers (made up here, no game data): the
// search's id and 32-bit clock copied in, the host's address set to the stand-in it is listed under, and anything
// not in the game's own shape (common/datagram_check.cpp) refused.
// clang++ -std=c++20 -O1 -Isrc tests/online_games_test.cpp src/common/online_games.cpp src/common/datagram_check.cpp
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace mechassault {
bool Rev1() { return true; }
const char* OnlineCompat();
std::vector<uint8_t> MakeSearch();
bool AnswerSearch(const uint8_t* search, int size, uint32_t host, std::vector<uint8_t>& announcement);
}  // namespace mechassault

static int g_failures = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED line %d: %s\n", __LINE__, #c);         \
            g_failures++;                                              \
        }                                                              \
    } while (0)

using Bytes = std::vector<uint8_t>;

static void U16(Bytes& b, uint16_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); }

static void Number(Bytes& b, uint16_t tag, uint32_t v) {
    U16(b, tag), U16(b, 0);
    do {
        const uint8_t low = v & 0x7F;
        v >>= 7;
        b.push_back(v ? low | 0x80 : low);
    } while (v);
}

static void Text(Bytes& b, uint16_t tag, const std::u16string& s) {
    U16(b, tag), U16(b, 0x10);
    const uint32_t n = uint32_t(2 * (s.size() + 1));
    for (int i = 0; i < 4; i++) b.push_back(uint8_t(n >> 8 * i));
    for (char16_t c : s) U16(b, uint16_t(c));
    U16(b, 0);
}

// a made-up announcement in the game's layout, its XNADDR claiming address 10.9.9.9
static Bytes Announcement() {
    Bytes b = {0x88, 0xE1, 0x64, 0xC8, 0x2B};
    for (int i = 0; i < 8; i++) b.push_back(0xEE);  // the host's own search's id
    b.push_back(0x01);
    for (int i = 0; i < 4; i++) b.push_back(0);  // and its clock
    while (b.size() < 34) b.push_back(0xFF);
    const uint8_t xnaddr[36] = {10, 9, 9, 9, 1, 2, 3, 4, 5, 6, 0x00, 0x50, 0xF2, 9, 9, 9, 7, 7};
    b.insert(b.end(), xnaddr, xnaddr + 36);
    for (int i = 0; i < 24; i++) b.push_back(uint8_t(i));
    Text(b, 1, u"Pilot"), Text(b, 2, u"\\Maps\\Arena.map");
    for (uint16_t t = 3; t <= 8; t++) Number(b, t, t == 5 ? 1u : t == 6 ? 6u : t * 1000u);  // game type 1, at most 6
    Text(b, 9, u"Arena");
    for (uint16_t t = 10; t <= 12; t++) Number(b, t, 0);
    return b;
}

int main() {
    using namespace mechassault;
    CHECK(std::strcmp(OnlineCompat(), "mechassault-rev1") == 0);

    // a search: 88 E1 64 C8, 2A, an 8-byte id, a 32-bit clock (0 here)
    const Bytes s = MakeSearch();
    CHECK(s.size() == 17);
    CHECK(s[0] == 0x88 && s[1] == 0xE1 && s[2] == 0x64 && s[3] == 0xC8 && s[4] == 0x2A);
    CHECK(s[13] == 0 && s[14] == 0 && s[15] == 0 && s[16] == 0);
    CHECK(MakeSearch() != s);  // a new id each time (8 random bytes)

    // a search past 65.5 s of its clock, answered by a listed game under stand-in 10.1.2.3
    const uint8_t search[17] = {0x88, 0xE1, 0x64, 0xC8, 0x2A, 1, 2, 3, 4, 5, 6, 7, 8, 0x0B, 0x02, 0x01, 0x00};
    const Bytes a = Announcement();
    const uint32_t host = 10u | 1u << 8 | 2u << 16 | 3u << 24;  // network order
    Bytes fitted = a;
    CHECK(AnswerSearch(search, 17, host, fitted));
    CHECK(fitted.size() == a.size());
    for (int i = 0; i < 8; i++) CHECK(fitted[5 + i] == uint8_t(i + 1));
    CHECK(fitted[13] == 0x01 && fitted[14] == 0x0B && fitted[15] == 0x02 && fitted[16] == 0x01 && fitted[17] == 0);
    CHECK(std::memcmp(fitted.data() + 18, a.data() + 18, 34 - 18) == 0);
    const uint8_t want[36] = {10, 1, 2, 3, 0, 0, 0, 0, 0, 0, 0x00, 0x50, 0xF2, 1, 2, 3};
    CHECK(std::memcmp(fitted.data() + 34, want, 36) == 0);  // the listed address, whatever it claimed
    CHECK(std::memcmp(fitted.data() + 70, a.data() + 70, a.size() - 70) == 0);  // the game itself untouched

    // anything not the game's own is refused, and the announcement left as it was
    Bytes same = a;
    CHECK(!AnswerSearch(search, 16, host, same) && same == a);
    uint8_t other[17];
    std::memcpy(other, search, 17);
    other[4] = 0x2B;
    CHECK(!AnswerSearch(other, 17, host, same) && same == a);
    other[4] = 0x2A;
    other[0] = 0x00;
    CHECK(!AnswerSearch(other, 17, host, same) && same == a);
    Bytes cut(a.begin(), a.end() - 1);
    const Bytes cut0 = cut;
    CHECK(!AnswerSearch(search, 17, host, cut) && cut == cut0);
    Bytes long_name = a;
    long_name[94 + 4] = 0xFF;  // the host's name claims more bytes than there are
    const Bytes long0 = long_name;
    CHECK(!AnswerSearch(search, 17, host, long_name) && long_name == long0);
    Bytes not_announcement = a;
    not_announcement[4] = 0x2A;
    CHECK(!AnswerSearch(search, 17, host, not_announcement));

    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "ok", g_failures);
    return g_failures ? 1 : 0;
}
