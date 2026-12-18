// mechassault-recomp patch (j, 2026-12-18): addresses in the log without the addresses. Players attach their logs to
// public bug reports, so xnet's log lines name another PC by a short tag instead: "lan-xxxx" for private and link-local
// networks (10/8, 172.16/12, 192.168/16, 169.254/16), "vpn-xxxx" for the ranges virtual LANs use (100.64/10 Tailscale
// and other carrier-grade NAT, 26/8 Radmin VPN), "net-xxxx" for anything else. xxxx is 16 bits of a hash of the address
// and a salt picked at random each run, so one PC keeps its tag through one log but the tag tells nothing about the
// address and differs in the next log. 0.0.0.0, 255.255.255.255 and loopback (127/8, the one-PC test copies) are shown
// as they are. XBE_NETLOG=1, a developer's switch, shows every address in full (FullIp).
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace xnet {

// a.b.c.d of an IPv4 address in network order
inline std::string FullIp(uint32_t a) {
    char s[32];
    std::snprintf(s, sizeof(s), "%u.%u.%u.%u", a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF, a >> 24);
    return s;
}

inline uint64_t SplitMix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

// the address's tag in the log (network order), salted
inline std::string RedactedIp(uint32_t a, uint64_t salt) {
    const uint8_t b0 = a & 0xFF, b1 = (a >> 8) & 0xFF;
    if (a == 0 || a == 0xFFFFFFFFu || b0 == 127) return FullIp(a);
    const char* kind = "net";
    if (b0 == 10 || (b0 == 172 && (b1 & 0xF0) == 16) || (b0 == 192 && b1 == 168) || (b0 == 169 && b1 == 254))
        kind = "lan";
    else if ((b0 == 100 && (b1 & 0xC0) == 64) || b0 == 26)
        kind = "vpn";
    char s[16];
    std::snprintf(s, sizeof(s), "%s-%04x", kind, unsigned(SplitMix64(uint64_t(a) ^ salt) & 0xFFFF));
    return s;
}

}  // namespace xnet
