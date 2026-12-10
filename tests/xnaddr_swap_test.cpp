// The title's own XNADDR made each adapter's (sdk/runtime/xdk/xnaddr_swap.h): whole copies only, every one, nothing
// else touched, and the way back
#include "xdk/xnaddr_swap.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failed++;                                                \
        }                                                              \
    } while (0)

using xnet::HasXnAddr;
using xnet::kXnAddrBytes;
using xnet::MakeXnAddr;
using xnet::SwapXnAddr;

// network order, as the runtime keeps addresses
static uint32_t Ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { return uint32_t(a) | uint32_t(b) << 8 | uint32_t(c) << 16 | uint32_t(d) << 24; }

int main() {
    const uint32_t lan = Ip(192, 168, 1, 20), vpn = Ip(26, 7, 8, 9), other = Ip(26, 1, 2, 3);
    uint8_t x[kXnAddrBytes];
    MakeXnAddr(lan, x);
    CHECK(x[0] == 192 && x[3] == 20);
    CHECK(x[10] == 0x00 && x[11] == 0x50 && x[12] == 0xF2 && x[13] == 168 && x[14] == 1 && x[15] == 20);
    for (int i = 4; i < 10; i++) CHECK(x[i] == 0);
    for (int i = 16; i < kXnAddrBytes; i++) CHECK(x[i] == 0);

    // an announcement-like datagram: header, the host's XNADDR at 34, a player's after, the host's again at the end
    std::vector<uint8_t> d(273, 0xAB);
    MakeXnAddr(lan, d.data() + 34);
    MakeXnAddr(other, d.data() + 100);
    MakeXnAddr(lan, d.data() + 273 - kXnAddrBytes);
    const std::vector<uint8_t> before = d;
    CHECK(HasXnAddr(d.data(), int(d.size()), lan));
    CHECK(!HasXnAddr(d.data(), int(d.size()), vpn));
    CHECK(SwapXnAddr(d.data(), int(d.size()), lan, vpn) == 2);
    uint8_t want[kXnAddrBytes];
    MakeXnAddr(vpn, want);
    CHECK(std::memcmp(d.data() + 34, want, kXnAddrBytes) == 0);
    CHECK(std::memcmp(d.data() + 273 - kXnAddrBytes, want, kXnAddrBytes) == 0);
    uint8_t player[kXnAddrBytes];
    MakeXnAddr(other, player);
    CHECK(std::memcmp(d.data() + 100, player, kXnAddrBytes) == 0);  // another player's is left alone
    for (size_t i = 0; i < d.size(); i++) {
        const bool swapped = (i >= 34 && i < 34 + kXnAddrBytes) || i >= d.size() - kXnAddrBytes;
        if (!swapped) CHECK(d[i] == before[i]);
    }
    // and back
    CHECK(SwapXnAddr(d.data(), int(d.size()), vpn, lan) == 2);
    CHECK(d == before);

    // part of one (the address alone, or a cut copy) is not a copy
    std::vector<uint8_t> part(64, 0);
    std::memcpy(part.data() + 3, &lan, 4);
    CHECK(SwapXnAddr(part.data(), int(part.size()), lan, vpn) == 0);
    std::vector<uint8_t> cut(kXnAddrBytes - 1);
    MakeXnAddr(lan, x);
    std::memcpy(cut.data(), x, cut.size());
    CHECK(!HasXnAddr(cut.data(), int(cut.size()), lan));
    CHECK(SwapXnAddr(cut.data(), int(cut.size()), lan, vpn) == 0);

    // nothing to do: the same address, or none
    CHECK(SwapXnAddr(d.data(), int(d.size()), lan, lan) == 0);
    CHECK(SwapXnAddr(d.data(), int(d.size()), 0, vpn) == 0);
    CHECK(SwapXnAddr(d.data(), int(d.size()), lan, 0) == 0);
    CHECK(d == before);

    // two copies back to back are both swapped
    std::vector<uint8_t> two(2 * kXnAddrBytes);
    MakeXnAddr(lan, two.data());
    MakeXnAddr(lan, two.data() + kXnAddrBytes);
    CHECK(SwapXnAddr(two.data(), int(two.size()), lan, vpn) == 2);
    CHECK(std::memcmp(two.data(), want, kXnAddrBytes) == 0 && std::memcmp(two.data() + kXnAddrBytes, want, kXnAddrBytes) == 0);

    if (g_failed) {
        std::printf("%d failed\n", g_failed);
        return 1;
    }
    std::printf("xnaddr swap: all passed\n");
    return 0;
}
