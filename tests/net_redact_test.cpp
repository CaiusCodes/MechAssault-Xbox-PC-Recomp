// addresses in the log as tags (sdk/runtime/xdk/net_redact.h): which ranges get which tag, what stays in full, and that
// the tag depends on the run's salt
#include "xdk/net_redact.h"

#include <cstdio>
#include <cstring>
#include <set>

static int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failed++;                                                \
        }                                                              \
    } while (0)

using xnet::FullIp;
using xnet::RedactedIp;

static uint32_t Ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return uint32_t(a) | uint32_t(b) << 8 | uint32_t(c) << 16 | uint32_t(d) << 24;
}

static bool Shaped(const std::string& s, const char* kind) {
    if (s.size() != 8 || s.compare(0, 4, std::string(kind) + "-") != 0) return false;
    for (size_t i = 4; i < 8; i++)
        if (!std::strchr("0123456789abcdef", s[i])) return false;
    return true;
}

int main() {
    const uint64_t salt = 0x1234567890ABCDEFull;
    CHECK(FullIp(Ip(192, 168, 1, 20)) == "192.168.1.20");
    // shown as they are
    CHECK(RedactedIp(0, salt) == "0.0.0.0");
    CHECK(RedactedIp(0xFFFFFFFFu, salt) == "255.255.255.255");
    CHECK(RedactedIp(Ip(127, 0, 0, 3), salt) == "127.0.0.3");
    CHECK(RedactedIp(Ip(127, 9, 9, 9), salt) == "127.9.9.9");
    // private and link-local
    for (uint32_t a : {Ip(10, 0, 0, 1), Ip(10, 255, 1, 2), Ip(172, 16, 0, 1), Ip(172, 31, 255, 255),
                       Ip(192, 168, 1, 20), Ip(169, 254, 3, 4)})
        CHECK(Shaped(RedactedIp(a, salt), "lan"));
    // virtual LAN ranges
    for (uint32_t a : {Ip(100, 64, 0, 1), Ip(100, 127, 255, 254), Ip(26, 12, 34, 56)})
        CHECK(Shaped(RedactedIp(a, salt), "vpn"));
    // everything else, including the neighbours of the ranges above
    for (uint32_t a : {Ip(8, 8, 8, 8), Ip(172, 15, 0, 1), Ip(172, 32, 0, 1), Ip(100, 63, 0, 1), Ip(100, 128, 0, 1),
                       Ip(192, 169, 0, 1), Ip(25, 1, 1, 1), Ip(27, 1, 1, 1), Ip(11, 0, 0, 1)})
        CHECK(Shaped(RedactedIp(a, salt), "net"));
    // no address digits leak into the tag of a real address
    CHECK(RedactedIp(Ip(192, 168, 1, 20), salt).find("192") == std::string::npos);
    // the same address keeps its tag in one run; another run's salt gives another tag (most of the time)
    const uint32_t a = Ip(192, 168, 1, 20);
    CHECK(RedactedIp(a, salt) == RedactedIp(a, salt));
    int differ = 0;
    for (uint64_t s2 = 1; s2 <= 100; s2++) differ += RedactedIp(a, salt) != RedactedIp(a, salt ^ (s2 * 0x9E37ull));
    CHECK(differ >= 98);
    // different addresses mostly get different tags in one run
    std::set<std::string> tags;
    for (uint32_t i = 1; i <= 200; i++) tags.insert(RedactedIp(Ip(192, 168, 1, uint8_t(i)), salt));
    CHECK(tags.size() >= 199);
    if (g_failed) {
        std::printf("%d failed\n", g_failed);
        return 1;
    }
    std::printf("net_redact_test: all passed (%s)\n", RedactedIp(a, salt).c_str());
    return 0;
}
