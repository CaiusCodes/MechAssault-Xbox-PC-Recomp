// mechassault-recomp (developers' tool, 2026-12-18): runs datagram_check over every datagram in logs made with
// XBE_NETLOG=2 ("xnet: in/out <port> <size> <hex>"), all of them sent by the game's own copies, and prints any it
// would drop. A real game's traffic must pass whole.
//   clang++ -std=c++20 -O1 -Isrc tests/capture_check.cpp src/common/datagram_check.cpp
//   a.exe <log> [<log> ...]
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "common/datagram_check.h"

namespace mechassault {
bool Rev1() { return true; }  // captures of Rev 1 copies
}

int main(int argc, char** argv) {
    long seen = 0, dropped = 0;
    for (int a = 1; a < argc; a++) {
        std::ifstream in(argv[a]);
        std::string line;
        while (std::getline(in, line)) {
            size_t p = line.find("xnet: ");
            if (p == std::string::npos) continue;
            p += 6;
            if (line.compare(p, 3, "in ") != 0 && line.compare(p, 3, "out") != 0) continue;
            unsigned port = 0, size = 0;
            int used = 0;
            if (sscanf(line.c_str() + p + 3, " %u %u %n", &port, &size, &used) != 2 || (port != 1000 && port != 1001))
                continue;
            std::vector<uint8_t> d;
            const char* h = line.c_str() + p + 3 + used;
            unsigned b = 0;
            int k = 0;
            while (sscanf(h, "%2x%n", &b, &k) == 1) {
                d.push_back(uint8_t(b));
                h += k;
                while (*h == ' ') h++;
            }
            if (d.size() != size) continue;  // cut short in the log
            seen++;
            if (!mechassault::DatagramOk(uint16_t(port), d.data(), int(d.size()))) {
                if (dropped++ < 40) {
                    printf("%s: %u %u ", argv[a], port, size);
                    for (uint8_t x : d) printf("%02X", x);
                    printf("\n");
                }
            }
        }
    }
    printf("%ld datagrams, %ld would be dropped\n", seen, dropped);
    return dropped ? 1 : 0;
}
