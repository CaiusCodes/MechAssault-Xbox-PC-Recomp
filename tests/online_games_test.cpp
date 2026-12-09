// Online Play's games list hooks (src/common/online_games.cpp): a search as the game's own, and a listed announcement
// fitted to answer one search, checked against the layout of a captured Rev 1 search and its answer (only the
// bytes this code reads or writes; the rest is made up here, no game data).
// clang++ -std=c++20 -O1 -Isrc tests/online_games_test.cpp src/common/online_games.cpp -o online_games_test.exe
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace mechassault {
bool Rev1() { return true; }
const char* OnlineCompat();
std::vector<uint8_t> MakeSearch();
bool AnswerSearch(const uint8_t* search, int size, std::vector<uint8_t>& announcement);
}  // namespace mechassault

static int g_failures = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED line %d: %s\n", __LINE__, #c);         \
            g_failures++;                                              \
        }                                                              \
    } while (0)

int main() {
    using namespace mechassault;
    CHECK(std::strcmp(OnlineCompat(), "mechassault-rev1") == 0);

    // a search: 88 E1 64 C8, 2A, an 8-byte id, a 2-byte number, 00 00
    const std::vector<uint8_t> s = MakeSearch();
    CHECK(s.size() == 17);
    CHECK(s[0] == 0x88 && s[1] == 0xE1 && s[2] == 0x64 && s[3] == 0xC8 && s[4] == 0x2A);
    CHECK(s[15] == 0 && s[16] == 0);
    CHECK(MakeSearch() != s);  // a new id each time (8 random bytes)

    // the captured pair's layout: the search's id at 5..12 and its number at 13..14; the answer has the id at 5..12,
    // one byte at 13 (kept) and the number at 14..15
    const uint8_t search[17] = {0x88, 0xE1, 0x64, 0xC8, 0x2A, 1, 2, 3, 4, 5, 6, 7, 8, 0xFC, 0xE8, 0, 0};
    std::vector<uint8_t> a(273, 0x5A);
    const uint8_t head[5] = {0x88, 0xE1, 0x64, 0xC8, 0x2B};
    std::memcpy(a.data(), head, 5);
    a[13] = 0x01;
    std::vector<uint8_t> fitted = a;
    CHECK(AnswerSearch(search, 17, fitted));
    for (int i = 0; i < 8; i++) CHECK(fitted[5 + i] == uint8_t(i + 1));
    CHECK(fitted[13] == 0x01 && fitted[14] == 0xFC && fitted[15] == 0xE8);
    CHECK(std::memcmp(fitted.data() + 16, a.data() + 16, 273 - 16) == 0);  // the game itself untouched
    CHECK(std::memcmp(fitted.data(), head, 5) == 0);

    // anything not the game's own is refused, and the announcement left as it was
    std::vector<uint8_t> same = a;
    CHECK(!AnswerSearch(search, 16, same) && same == a);
    uint8_t other[17];
    std::memcpy(other, search, 17);
    other[4] = 0x2B;
    CHECK(!AnswerSearch(other, 17, same) && same == a);
    other[4] = 0x2A;
    other[0] = 0x00;
    CHECK(!AnswerSearch(other, 17, same) && same == a);
    std::vector<uint8_t> short_one(272, 0);
    std::memcpy(short_one.data(), head, 5);
    CHECK(!AnswerSearch(search, 17, short_one));
    std::vector<uint8_t> not_announcement = a;
    not_announcement[4] = 0x2A;
    CHECK(!AnswerSearch(search, 17, not_announcement));

    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "ok", g_failures);
    return g_failures ? 1 : 0;
}
