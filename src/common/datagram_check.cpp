// mechassault-recomp (j, 2026-12-09): what MechAssault's own System Link datagrams look like, checked before the game
// reads one (app::GameInfo::datagram_ok, sdk/runtime/xdk/xnet.cpp); anything else did not come from a copy of the game
// and is dropped. From captures of two Rev 1 copies (XBE_NETLOG=2), from the games list through a match:
// - port 1000, the game's own traffic: each datagram begins with its length less those two bytes (16 bits, little
//   endian)
// - port 1001, the games list: a search is 17 bytes and a game's announcement 273
// - nothing is bigger than one Ethernet frame holds (1472 bytes of UDP data)
// The original 2002 release's traffic has not been captured: it gets the size limit only.
#include <cstdint>

#include "common/release.h"

namespace mechassault {

bool DatagramOk(uint16_t port, const uint8_t* data, int size) {
    constexpr int kMaxSize = 1472;
    if (size > kMaxSize) return false;
    if (!Rev1()) return true;
    switch (port) {
        case 1000:
            return size >= 2 && (data[0] | data[1] << 8) == size - 2;
        case 1001:
            return size == 17 || size == 273;
        default:
            return true;
    }
}

}  // namespace mechassault
