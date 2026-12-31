// mechassault-recomp: MechAssault's side of Online Play (sdk/runtime/xdk/online.h, app::GameInfo): its System Link
// games list. From captures of two Rev 1 copies (XBE_NETLOG=2), port 1001:
// - a search (broadcast about once a second while the list shows) is 17 bytes: 88 E1 64 C8, 2A, the searcher's own
//   8-byte id (the same all search), then its 32-bit millisecond clock
// - a host answers each one with its game's announcement by broadcast: 88 E1 64 C8, 2B, the search's id, one byte,
//   the search's clock, then the game (at 34 the host's XNADDR, the session's key, its name, map and settings); its
//   size varies (common/datagram_check.cpp checks it field by field)
// so a listed announcement answers a search once the search's id and clock are copied into it. The original 2002
// release's traffic has not been captured: no Online Play there yet.
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

#include "common/datagram_check.h"
#include "common/release.h"

namespace mechassault {

namespace {
constexpr uint8_t kMagic[4] = {0x88, 0xE1, 0x64, 0xC8};
constexpr uint8_t kSearch = 0x2A;
constexpr int kXnAddrAt = 34, kXnAddrSize = 36;
}  // namespace

// Only copies that say the same can meet online, the Android port's too (agreed with Nikguy321, issue #20). Each copy works out the
// computer-controlled 'Mechs for itself: the version is that of the last release that changed them, a Grinder+ option or the
// lobby, and stays the same through releases that do not
const char* OnlineCompat() { return Rev1() ? "mechassault-rev1 v0.8.11" : nullptr; }

std::vector<uint8_t> MakeSearch() {
    std::vector<uint8_t> s(kSearchSize, 0);
    std::memcpy(s.data(), kMagic, 4);
    s[4] = kSearch;
    std::random_device rd;
    for (int i = 5; i < 13; i++) s[i] = uint8_t(rd());  // its id; its clock stays 0
    return s;
}

bool AnswerSearch(const uint8_t* search, int size, uint32_t host, std::vector<uint8_t>& announcement) {
    if (!SearchOk(search, size) || !AnnouncementOk(announcement.data(), int(announcement.size()))) return false;
    std::memcpy(announcement.data() + 5, search + 5, 8);   // the searcher's id
    std::memcpy(announcement.data() + 14, search + 13, 4);  // and its clock
    // the host's address is the stand-in the server lists the game under, whatever the announcement said, in the
    // runtime's own shape (xnet XnAddrOf): the address, then 00:50:F2 and its last three bytes as the MAC
    uint8_t* x = announcement.data() + kXnAddrAt;
    std::memset(x, 0, kXnAddrSize);
    std::memcpy(x, &host, 4);
    const uint8_t mac[6] = {0x00, 0x50, 0xF2, uint8_t(host >> 8), uint8_t(host >> 16), uint8_t(host >> 24)};
    std::memcpy(x + 10, mac, 6);
    return true;
}

}  // namespace mechassault
