// LAN / Virtual LAN's per-sender limit (sdk/runtime/xdk/sender_cap.h): real play never touches it, a flood from one PC
// is held to burst + rate while another PC is untouched, the byte limit, and the 64-sender list
#include "xdk/sender_cap.h"

#include <cstdio>

static int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failed++;                                                \
        }                                                              \
    } while (0)

using xnet::SenderCap;

static uint32_t Ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {  // network order
    return uint32_t(a) | uint32_t(b) << 8 | uint32_t(c) << 16 | uint32_t(d) << 24;
}

// 8 players for 10 minutes at the 20 Hz fix's rate, with the games list's searches and announcements on top: each of
// the 7 others sends 20 game datagrams a second (39 bytes) plus a 273-byte announcement a second; nothing is dropped
static void NormalPlay() {
    SenderCap cap;
    uint64_t allowed = 0;
    for (uint64_t ms = 0; ms < 10 * 60 * 1000; ms += 50) {
        for (uint8_t p = 2; p <= 8; p++) {
            allowed += cap.Allow(Ip(192, 168, 1, p), 39, ms + p);
            if (ms % 1000 == 0) allowed += cap.Allow(Ip(192, 168, 1, p), 273, ms + p);
        }
    }
    CHECK(cap.TotalDropped() == 0);
    CHECK(allowed == 7ull * (12000 + 600));
}

// one PC sends 50,000 datagrams a second for 10 seconds: it gets the burst plus the rate, about 2,000 + 10 x 1,000;
// another PC sending at the normal rate meanwhile loses nothing
static void Flood() {
    SenderCap cap;
    const uint32_t bad = Ip(10, 0, 0, 66), good = Ip(10, 0, 0, 7);
    uint64_t bad_in = 0, good_in = 0, good_sent = 0;
    for (uint64_t us = 0; us < 10'000'000; us += 20) {  // every 20 microseconds: 50,000 a second
        bad_in += cap.Allow(bad, 64, us / 1000);
        if (us % 50'000 == 0) {
            good_in += cap.Allow(good, 39, us / 1000);
            good_sent++;
        }
    }
    const double expected = SenderCap::kDatagramBurst + 10 * SenderCap::kDatagramsPerSecond;
    CHECK(bad_in >= uint64_t(expected * 0.98) && bad_in <= uint64_t(expected * 1.02));
    CHECK(cap.Dropped(bad) == 500'000 - bad_in);
    CHECK(good_in == good_sent);
    CHECK(cap.Dropped(good) == 0);
    std::printf("flood: %llu of 500000 let in (burst + rate = %.0f)\n", (unsigned long long)bad_in, expected);
}

// 1,400-byte datagrams at 1,000 a second (1.34 MiB/s) stay under the datagram limit but pass the byte limit
static void Bytes() {
    SenderCap cap;
    const uint32_t a = Ip(26, 1, 2, 3);
    uint64_t in = 0;
    for (uint64_t ms = 0; ms < 10'000; ms++) in += cap.Allow(a, 1400, ms);
    const double expected = (SenderCap::kByteBurst + 10 * SenderCap::kBytesPerSecond) / 1400;
    CHECK(cap.TotalDropped() > 0);
    CHECK(in >= uint64_t(expected * 0.98) && in <= uint64_t(expected * 1.02));
    std::printf("bytes: %llu of 10000 let in (about %.0f)\n", (unsigned long long)in, expected);
}

// 10,000 different senders: the list never holds more than 64, and the one heard from least recently goes first
static void ManySenders() {
    SenderCap cap;
    for (uint32_t i = 0; i < 10'000; i++) {
        CHECK(cap.Allow(Ip(10, uint8_t(i >> 16), uint8_t(i >> 8), uint8_t(i)), 39, i));
        CHECK(cap.Tracked() <= SenderCap::kMaxSenders);
    }
    CHECK(cap.Tracked() == SenderCap::kMaxSenders);
    // a sender kept busy stays tracked while strangers come and go
    SenderCap busy;
    const uint32_t friendly = Ip(192, 168, 0, 2);
    for (uint32_t i = 0; i < 5'000; i++) {
        busy.Allow(friendly, 39, 2 * i);
        busy.Allow(Ip(172, 16, uint8_t(i >> 8), uint8_t(i)), 39, 2 * i + 1);
    }
    for (uint32_t i = 0; i < 2'000; i++) busy.Allow(friendly, 39, 10'000);  // its burst is still its own
    CHECK(busy.Dropped(friendly) == 0);  // still tracked: its full burst, not a stranger's reset one
    CHECK(!busy.Allow(friendly, 39, 10'000));  // and the 2,001st at once is over it
    CHECK(busy.Dropped(friendly) == 1);
    busy.Clear();
    CHECK(busy.Tracked() == 0 && busy.TotalDropped() == 0);
}

int main() {
    NormalPlay();
    Flood();
    Bytes();
    ManySenders();
    if (g_failed) {
        std::printf("%d failed\n", g_failed);
        return 1;
    }
    std::printf("sender_cap_test: all passed\n");
    return 0;
}
