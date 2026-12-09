// mechassault-recomp: MechAssault's side of Online Play (sdk/runtime/xdk/online.h, app::GameInfo): its System Link
// games list. From captures of two Rev 1 copies (XBE_NETLOG=2), port 1001:
// - a search (broadcast about once a second while the list shows) is 17 bytes: 88 E1 64 C8, 2A, the searcher's own
//   8-byte id (the same all search), a 2-byte number that changes with each search, 00 00
// - a host answers each one with its game's announcement, 273 bytes by broadcast: 88 E1 64 C8, 2B, the search's id,
//   one byte, the search's number, then the game (the host's XNADDR, the session's key, its name, map and settings)
// so a listed announcement answers a search once the search's id and number are copied into it. The original 2002
// release's traffic has not been captured: no Online Play there yet.
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

#include "common/release.h"

namespace mechassault {

namespace {
constexpr uint8_t kMagic[4] = {0x88, 0xE1, 0x64, 0xC8};
constexpr uint8_t kSearch = 0x2A, kAnnouncement = 0x2B;
constexpr int kSearchSize = 17, kAnnouncementSize = 273;
}  // namespace

const char* OnlineCompat() { return Rev1() ? "mechassault-rev1" : nullptr; }

std::vector<uint8_t> MakeSearch() {
    std::vector<uint8_t> s(kSearchSize, 0);
    std::memcpy(s.data(), kMagic, 4);
    s[4] = kSearch;
    std::random_device rd;
    for (int i = 5; i < 15; i++) s[i] = uint8_t(rd());
    return s;
}

bool AnswerSearch(const uint8_t* search, int size, std::vector<uint8_t>& announcement) {
    if (size != kSearchSize || std::memcmp(search, kMagic, 4) != 0 || search[4] != kSearch) return false;
    if (announcement.size() != size_t(kAnnouncementSize) || std::memcmp(announcement.data(), kMagic, 4) != 0 ||
        announcement[4] != kAnnouncement)
        return false;
    std::memcpy(announcement.data() + 5, search + 5, 8);  // the searcher's id
    announcement[14] = search[13];                         // and its search's number
    announcement[15] = search[14];
    return true;
}

}  // namespace mechassault
