// SipHash-2-4 (Jean-Philippe Aumasson and Daniel J. Bernstein, 2012), written from the paper: a 64-bit checksum under a
// 128-bit key that nobody can make or foresee without the key. The server's cookies and its table of homes use it.
// tests/rules.cpp checks it against the paper's own example.
#pragma once

#include <cstddef>
#include <cstdint>

namespace net {

inline uint64_t SipHash(const uint8_t key[16], const uint8_t* data, size_t size) {
    auto word = [](const uint8_t* p) {
        uint64_t v = 0;
        for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
        return v;
    };
    auto turn = [](uint64_t v, int n) { return v << n | v >> (64 - n); };
    const uint64_t k0 = word(key), k1 = word(key + 8);
    uint64_t a = k0 ^ 0x736f6d6570736575ull, b = k1 ^ 0x646f72616e646f6dull;
    uint64_t c = k0 ^ 0x6c7967656e657261ull, d = k1 ^ 0x7465646279746573ull;
    auto round = [&] {
        a += b, b = turn(b, 13), b ^= a, a = turn(a, 32);
        c += d, d = turn(d, 16), d ^= c;
        a += d, d = turn(d, 21), d ^= a;
        c += b, b = turn(b, 17), b ^= c, c = turn(c, 32);
    };
    size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        const uint64_t m = word(data + i);
        d ^= m;
        round(), round();
        a ^= m;
    }
    uint64_t last = uint64_t(size & 0xFF) << 56;
    for (size_t j = 0; i + j < size; j++) last |= uint64_t(data[i + j]) << (8 * j);
    d ^= last;
    round(), round();
    a ^= last;
    c ^= 0xFF;
    round(), round(), round(), round();
    return a ^ b ^ c ^ d;
}

}  // namespace net
