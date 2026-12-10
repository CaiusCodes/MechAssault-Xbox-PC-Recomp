// mechassault-recomp patch (j, 2026-12-11): the title's own XNADDR in its System Link datagrams, made the one of the
// adapter each datagram goes through. A PC on its home LAN and a virtual LAN (Radmin VPN, Hamachi, ZeroTier) has an
// address on each; the title knows only one (XNetGetTitleXnAddr), and players on the other network cannot reach it.
// So the copies of it in a datagram for another network are swapped for that network's address on the way out, and
// the copies of this PC's other addresses that come back (a host's player list) are swapped back to the title's own
// on the way in (xdk/xnet.cpp). Platform-neutral, tested on its own (tests/xnaddr_swap_test.cpp).
#pragma once

#include <cstdint>
#include <cstring>

namespace xnet {

// XNADDR: ina, inaOnline, wPortOnline, abEnet[6], abOnline[20]
inline constexpr int kXnAddrBytes = 0x24;
inline constexpr int kXnAddrEnetAt = 0x0A;

// the XNADDR a machine at this IPv4 address (network order) reports for itself: the address, and a MAC of Microsoft's
// OUI and the address's last three bytes; the rest zero
inline void MakeXnAddr(uint32_t ina, uint8_t* x) {
    std::memset(x, 0, kXnAddrBytes);
    std::memcpy(x, &ina, 4);
    const uint8_t mac[6] = {0x00, 0x50, 0xF2, uint8_t(ina >> 8), uint8_t(ina >> 16), uint8_t(ina >> 24)};
    std::memcpy(x + kXnAddrEnetAt, mac, 6);
}

// whether p[0..n) holds the XNADDR made for this address
inline bool HasXnAddr(const uint8_t* p, int n, uint32_t ina) {
    if (n < kXnAddrBytes) return false;
    uint8_t a[kXnAddrBytes];
    MakeXnAddr(ina, a);
    for (int i = 0; i + kXnAddrBytes <= n; i++)
        if (p[i] == a[0] && std::memcmp(p + i, a, kXnAddrBytes) == 0) return true;
    return false;
}

// every whole copy of the XNADDR made for `from` in p[0..n) becomes the one made for `to`; how many did. Copies do
// not overlap (one is skipped past once swapped), and nothing else in the datagram changes
inline int SwapXnAddr(uint8_t* p, int n, uint32_t from, uint32_t to) {
    if (from == to || !from || !to || n < kXnAddrBytes) return 0;
    uint8_t a[kXnAddrBytes], b[kXnAddrBytes];
    MakeXnAddr(from, a);
    MakeXnAddr(to, b);
    int count = 0;
    for (int i = 0; i + kXnAddrBytes <= n;) {
        if (p[i] == a[0] && std::memcmp(p + i, a, kXnAddrBytes) == 0) {
            std::memcpy(p + i, b, kXnAddrBytes);
            count++;
            i += kXnAddrBytes;
        } else {
            i++;
        }
    }
    return count;
}

}  // namespace xnet
