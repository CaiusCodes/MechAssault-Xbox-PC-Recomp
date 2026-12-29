// the games list's ping per game (sdk/runtime/xdk/lan_ping.h): an answer to our search gives its time, smoothed;
// answers to another copy's search, unknown clocks and stale games give none
#include "xdk/lan_ping.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failed++;                                                \
        }                                                              \
    } while (0)

static std::vector<uint8_t> Search(uint8_t id, uint32_t clock) {
    std::vector<uint8_t> s = {0x88, 0xE1, 0x64, 0xC8, 0x2A};
    for (int i = 0; i < 8; i++) s.push_back(uint8_t(id + i));
    for (int i = 0; i < 4; i++) s.push_back(uint8_t(clock >> (8 * i)));
    return s;
}
static std::vector<uint8_t> Answer(uint8_t id, uint32_t clock, uint8_t key) {
    std::vector<uint8_t> a(120, 0);
    const uint8_t head[] = {0x88, 0xE1, 0x64, 0xC8, 0x2B};
    std::memcpy(a.data(), head, 5);
    for (int i = 0; i < 8; i++) a[5 + i] = uint8_t(id + i);
    for (int i = 0; i < 4; i++) a[14 + i] = uint8_t(clock >> (8 * i));
    for (int i = 0; i < 8; i++) a[70 + i] = uint8_t(key + i);
    return a;
}

int main() {
    xnet::LanPing p;
    const uint8_t k1[8] = {1, 2, 3, 4, 5, 6, 7, 8}, k2[8] = {9, 10, 11, 12, 13, 14, 15, 16};
    CHECK(p.Ms(k1, 0) == -1);
    auto s = Search(0x40, 5000);
    p.Searched(s.data(), int(s.size()), 1000);
    p.Searched(s.data(), int(s.size()), 1000);  // the same search to another address: one entry
    auto a = Answer(0x40, 5000, 1);
    p.Answered(a.data(), int(a.size()), 1012);
    CHECK(p.Ms(k1, 1012) == 12);
    // another copy's search id: left out
    auto other = Answer(0x50, 5000, 9);
    p.Answered(other.data(), int(other.size()), 1020);
    CHECK(p.Ms(k2, 1020) == -1);
    // an unknown clock: left out
    auto unknown = Answer(0x40, 7777, 9);
    p.Answered(unknown.data(), int(unknown.size()), 1020);
    CHECK(p.Ms(k2, 1020) == -1);
    // smoothed: 12 then 42 -> 12*0.7 + 42*0.3 = 21
    s = Search(0x40, 6000);
    p.Searched(s.data(), int(s.size()), 2000);
    a = Answer(0x40, 6000, 1);
    p.Answered(a.data(), int(a.size()), 2042);
    CHECK(p.Ms(k1, 2042) == 21);
    // not heard from for 10 s: no ping
    CHECK(p.Ms(k1, 2042 + 10'001) == -1);
    // a broken or short datagram is ignored
    std::vector<uint8_t> shortone(a.begin(), a.begin() + 40);
    p.Answered(shortone.data(), int(shortone.size()), 2050);
    p.Searched(shortone.data(), 16, 2050);
    // many games: at most 32 kept
    for (int g = 0; g < 100; g++) {
        s = Search(0x40, 10000 + g);
        p.Searched(s.data(), int(s.size()), 3000 + g);
        a = Answer(0x40, 10000 + g, uint8_t(g * 8));
        p.Answered(a.data(), int(a.size()), 3005 + g);
    }
    const uint8_t last[8] = {uint8_t(99 * 8), uint8_t(99 * 8 + 1), uint8_t(99 * 8 + 2), uint8_t(99 * 8 + 3),
                             uint8_t(99 * 8 + 4), uint8_t(99 * 8 + 5), uint8_t(99 * 8 + 6), uint8_t(99 * 8 + 7)};
    CHECK(p.Ms(last, 3104) == 5);
    p.Clear();
    CHECK(p.Ms(last, 3104) == -1);
    // the game's most players: field 6 after a host name (tag 1, text) and a game type (tag 5, number)
    std::vector<uint8_t> f = Answer(0x40, 1, 0x70);
    f.resize(94);
    auto u16 = [&](int v) { f.push_back(uint8_t(v)); f.push_back(uint8_t(v >> 8)); };
    u16(1); u16(0x10); f.insert(f.end(), {4, 0, 0, 0, 'M', 0, 'W', 0});
    u16(5); u16(0); f.push_back(0x81); f.push_back(0x01);  // 129, two bytes
    u16(6); u16(0); f.push_back(6);
    CHECK(xnet::LanPing::MaxPlayersOf(f.data(), int(f.size())) == 6);
    p.Noted(f.data(), int(f.size()), 4000);
    const uint8_t k70[8] = {0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77};
    CHECK(p.MaxPlayers(k70) == 6);
    // cut short, a text longer than the datagram, an unknown type, no field 6: none
    CHECK(xnet::LanPing::MaxPlayersOf(f.data(), int(f.size()) - 1) == -1);
    std::vector<uint8_t> g = f;
    g[98] = 0xFF;
    CHECK(xnet::LanPing::MaxPlayersOf(g.data(), int(g.size())) == -1);
    g = f;
    g[96] = 7;
    CHECK(xnet::LanPing::MaxPlayersOf(g.data(), int(g.size())) == -1);
    g.assign(f.begin(), f.begin() + 112);
    CHECK(xnet::LanPing::MaxPlayersOf(g.data(), int(g.size())) == -1);
    CHECK(p.MaxPlayers(k1) == -1);
    // (2026-12-29) the port's version after an announcement: it comes off whole, and is kept by the game's key
    {
        xnet::LanPing v;
        const auto bare = Answer(0x40, 1, 0x30);
        std::string got = "x";
        CHECK(xnet::LanPing::StripVersion(bare.data(), int(bare.size()), got) == -1 && got.empty());
        const auto tagged = xnet::LanPing::WithVersion(bare.data(), int(bare.size()), "v0.8.8+12 (abc1234)");
        CHECK(tagged.size() == bare.size() + 4 + 19 + 1);
        CHECK(xnet::LanPing::StripVersion(tagged.data(), int(tagged.size()), got) == int(bare.size()));
        CHECK(got == "v0.8.8+12 (abc1234)");
        // a byte count past the datagram, a broken magic, a control character, none: no version
        auto bad = tagged;
        bad.back() = 200;
        CHECK(xnet::LanPing::StripVersion(bad.data(), int(bad.size()), got) == -1);
        bad = tagged;
        bad[bare.size()] = 'X';
        CHECK(xnet::LanPing::StripVersion(bad.data(), int(bad.size()), got) == -1);
        bad = tagged;
        bad[bare.size() + 5] = '\n';
        CHECK(xnet::LanPing::StripVersion(bad.data(), int(bad.size()), got) == -1);
        bad = tagged;
        bad.back() = 0;
        CHECK(xnet::LanPing::StripVersion(bad.data(), int(bad.size()), got) == -1);
        // a long version is cut to kMaxVersion
        const std::string longv(60, 'v');
        const auto cut = xnet::LanPing::WithVersion(bare.data(), int(bare.size()), longv.c_str());
        CHECK(xnet::LanPing::StripVersion(cut.data(), int(cut.size()), got) == int(bare.size()) &&
              got.size() == xnet::LanPing::kMaxVersion);
        // by key: not heard, heard without one, heard with one
        const uint8_t key[8] = {0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37};
        std::string ver;
        CHECK(v.VersionOf(key, ver) == -1);
        v.Versioned(bare.data(), int(bare.size()), "", 10);
        CHECK(v.VersionOf(key, ver) == 0 && ver.empty());
        v.Versioned(bare.data(), int(bare.size()), "v0.8.9", 20);
        CHECK(v.VersionOf(key, ver) == 1 && ver == "v0.8.9");
        v.Versioned(shortone.data(), int(shortone.size()), "v1", 30);  // not an announcement: ignored
        CHECK(v.VersionOf(key, ver) == 1 && ver == "v0.8.9");
    }
    if (g_failed) {
        std::printf("%d failed\n", g_failed);
        return 1;
    }
    std::printf("lan_ping_test: all passed\n");
    return 0;
}
