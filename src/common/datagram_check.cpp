// mechassault-recomp (j, 2026-12-09): what MechAssault's own System Link datagrams look like, checked before the game
// reads one (app::GameInfo::datagram_ok, sdk/runtime/xdk/xnet.cpp); anything else did not come from a copy of the game
// and is dropped. From captures of Rev 1 copies (XBE_NETLOG=2), from the games list through a match:
// - port 1000, the game's own traffic: each datagram begins with its length less those two bytes (16 bits, little
//   endian), then a packet header (GameMessageOk below)
// - port 1001, the games list: a search and a game's announcement (AnnouncementOk below)
// - nothing is bigger than one Ethernet frame holds (1472 bytes of UDP data)
// The original 2002 release's traffic has not been captured: it gets the size limit only.
//
// The announcement is the one input that reaches every player who looks at the games list, from anyone who hosts, so
// it is checked field by field (MW2 Recompiled's lesson: a sender-chosen length is where such code goes wrong). Its
// size follows the host's name, the mission's names and its numbers (each 1 to 5 bytes), so it is not fixed: a check
// for the 273 bytes of the first captures hid most games.
//
// The game's traffic is checked as far as its packet header, which the game unpacks onto its stack (see below). Its
// messages after that are not checked yet.
#include "common/datagram_check.h"

#include <cstring>

#include "common/release.h"

namespace mechassault {

namespace {

constexpr uint8_t kMagic[4] = {0x88, 0xE1, 0x64, 0xC8};  // every Rev 1 games list datagram starts with it
constexpr uint8_t kSearch = 0x2A, kAnnouncement = 0x2B;
// after the header (34 bytes: the search's id and clock, then the players and slots), the host's XNADDR (36), and the
// session's id and key (24)
constexpr int kFieldsAt = 94;
// the fields every announcement has, tag 1 to 12 in order: T text, N number. From the host's own announcements on
// every game type and multiplayer mission (2026-12-09). Tags after 12 (none seen) may follow, numbers or texts with the
// same limits, in case downloadable content adds one
constexpr char kCore[] = "TTNNNNNNTNNN";
constexpr int kCoreTags = 12;
constexpr int kMaxTag = 32;
constexpr uint32_t kMaxText = 128;  // bytes of a text field, its terminator included; the longest seen is 58

// a character a name or a file name shows: no control characters, no lone surrogate halves
bool Printable(uint16_t c) {
    if (c < 0x20 || (c >= 0x7F && c <= 0x9F)) return false;
    if (c >= 0xD800 && c <= 0xDFFF) return false;
    return c != 0xFFFE && c != 0xFFFF;
}

// the mission's file: a path in the game's own folder, as \Folder\Name.ext, and nothing that could leave it
bool PathOk(const uint8_t* text, uint32_t units) {
    if (units < 2) return false;
    uint16_t prev = 0;
    for (uint32_t i = 0; i < units; i++) {
        const uint16_t c = uint16_t(text[2 * i] | text[2 * i + 1] << 8);
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-' || c == ' ' || c == '.' || c == '\\';
        if (!ok || (i == 0 && c != '\\') || (c == '.' && prev == '.') || (c == '\\' && prev == '\\')) return false;
        prev = c;
    }
    return prev != '\\';
}

}  // namespace

// a search: the header, the searcher's 8-byte id and a 32-bit millisecond clock (which the answer repeats)
bool SearchOk(const uint8_t* d, int size) {
    return size == kSearchSize && std::memcmp(d, kMagic, 4) == 0 && d[4] == kSearch;
}

bool AnnouncementOk(const uint8_t* d, int size) {
    if (size < kFieldsAt || size > kMaxAnnouncement || std::memcmp(d, kMagic, 4) != 0 || d[4] != kAnnouncement)
        return false;
    int at = kFieldsAt, last_tag = 0;
    while (at < size) {
        if (size - at < 5) return false;
        const int tag = d[at] | d[at + 1] << 8, type = d[at + 2] | d[at + 3] << 8;
        at += 4;
        if (tag <= last_tag || tag > kMaxTag) return false;  // each field once, in order
        if (last_tag < kCoreTags && (tag != last_tag + 1 || type != (kCore[last_tag] == 'T' ? 0x10 : 0x00)))
            return false;  // none of the twelve missing, each its own kind
        last_tag = tag;
        if (type == 0x00) {  // a number, 7 bits a byte, low first; at most 32 bits
            int n = 0;
            while (true) {
                if (at + n >= size || n == 5) return false;
                const uint8_t b = d[at + n++];
                if (n == 5 && b > 0x0F) return false;
                if (!(b & 0x80)) break;
            }
            at += n;
        } else if (type == 0x10) {  // text: 32-bit byte count, then UTF-16 ending in one terminator
            if (size - at < 4) return false;
            const uint32_t bytes = uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 |
                                   uint32_t(d[at + 3]) << 24;
            at += 4;
            if (bytes < 2 || bytes > kMaxText || (bytes & 1) || bytes > uint32_t(size - at)) return false;
            const uint32_t units = bytes / 2 - 1;
            const uint8_t* text = d + at;
            if (text[bytes - 2] != 0 || text[bytes - 1] != 0) return false;
            for (uint32_t i = 0; i < units; i++)
                if (!Printable(uint16_t(text[2 * i] | text[2 * i + 1] << 8))) return false;
            if (tag == 2 && !PathOk(text, units)) return false;  // the mission's file
            at += int(bytes);
        } else {
            return false;
        }
    }
    return last_tag >= kCoreTags;
}

// A datagram to the game's port: its 16-bit length, then the packet header the game unpacks (sub_001D8470) into 24
// bytes on its receiving function's stack (sub_001D5FC0, right below its return address): 4 bytes, the last giving the
// packet's kind (7 when any of its bits 1-3 is set, else its top 4 bits). Kind 7 goes on with a byte, a count n, and n
// + 1 bytes copied into a 5-byte field: one byte with two high bits for each of n message lengths, then their low
// bytes. n came from the packet unchecked, so it could copy up to 256 bytes over the stack above, return addresses
// included: a local fuzz run found it (a datagram's bytes came back as an object pointer, then as return addresses).
// The game's own copies send n of 1 or 2; 4 is the most its field holds. Each copy of the game writes at least the
// length and the 4 bytes (sub_001D83E0).
bool GameMessageOk(const uint8_t* d, int size) {
    constexpr int kHeader = 6;    // the length and the 4 bytes
    constexpr int kMaxLengths = 4;
    if (size < kHeader || (d[0] | d[1] << 8) != size - 2) return false;
    const int kind = (d[5] & 0x0E) ? 7 : d[5] >> 4;
    if (kind != 7) return true;
    return size >= kHeader + 2 && d[7] <= kMaxLengths;
}

bool DatagramOk(uint16_t port, const uint8_t* data, int size) {
    constexpr int kMaxSize = 1472;
    if (size > kMaxSize) return false;
    if (!Rev1()) return true;
    switch (port) {
        case 1000:
            return GameMessageOk(data, size);
        case 1001:
            return size == kSearchSize ? SearchOk(data, size) : AnnouncementOk(data, size);
        default:
            return true;
    }
}

}  // namespace mechassault
