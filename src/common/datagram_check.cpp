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
// The game's traffic is checked through its packet framing: the header the game unpacks onto its stack, and the
// lengths of the messages it carries, which must add up to the datagram exactly, and then each message, field by
// field, as the game reads it (GameMessageOk and MessageOk below).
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
// (2026-12-18) per field: the host's name (tag 1) at most 0x20 characters with its terminator, the most the game's own
// field list allows it (0x256820); the game type (tag 5) one of the game's own 16 (its name table, 0x109A60, takes 0 to
// 15); the most players (tag 6) 1 to 16 (shown as "players / most", and Staging's line)
constexpr uint32_t kMaxNameBytes = 2 * 0x20;
constexpr uint32_t kGameTypes = 16;
constexpr uint32_t kMaxPlayers = 16;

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
            uint32_t value = 0;
            while (true) {
                if (at + n >= size || n == 5) return false;
                const uint8_t b = d[at + n];
                value |= uint32_t(b & 0x7F) << 7 * n;
                n++;
                if (n == 5 && b > 0x0F) return false;
                if (!(b & 0x80)) break;
            }
            at += n;
            if (tag == 5 && value >= kGameTypes) return false;
            if (tag == 6 && (value < 1 || value > kMaxPlayers)) return false;
        } else if (type == 0x10) {  // text: 32-bit byte count, then UTF-16 ending in one terminator
            if (size - at < 4) return false;
            const uint32_t bytes = uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 |
                                   uint32_t(d[at + 3]) << 24;
            at += 4;
            if (bytes < 2 || bytes > kMaxText || (bytes & 1) || bytes > uint32_t(size - at)) return false;
            if (tag == 1 && bytes > kMaxNameBytes) return false;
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
// packet's kind (7 when any of its bits 1-3 is set, else its top 4 bits; bit 0 adds a second block at the end).
// - kind 1 and 2 go on with 2 bytes; the others with nothing
// - kind 7 carries the game's messages: a byte, a count n, then n + 1 bytes copied into a 5-byte field (one byte with
//   two high bits of each message's 10-bit length, then their low bytes), a byte, and a block: its length (15 bits in
//   1 or 2 bytes, big endian, the first with its top bit set when there are 2) and that many bytes, which the game
//   splits into the n messages
// - a block (the messages, or the second one) is a length as above and its bytes
// n came from the packet unchecked, so it could copy up to 256 bytes over the stack above, return addresses
// included: a local fuzz run found it (a datagram's bytes came back as an object pointer, then as return addresses).
// A message of no bytes stops the game at its own check in the messaging layer (sub_001D9DD0, "Invalid parameter"),
// and so does a message whose first byte, its type, is not one the game knows (sub_001DA130, "No factory for this
// message type"; past that check its factory pointer is null): two more fuzz runs found them. The game registers 45
// message types at startup, numbered from 0 in order (sub_001C4AC0, called from 45 static constructors), so types run
// 0 to 44. So every byte must be accounted for, as the game's own copies send them (1963 captured datagrams, from the
// games list through a match: 18 of the types, the highest 44): n of 1 to 4, messages of 1 byte or more, each
// starting with a known type, whose lengths add up to the block's, and nothing left over.
namespace {

bool Block(const uint8_t* d, int size, int& at, int& length) {
    if (at >= size) return false;
    length = d[at++];
    if (length & 0x80) {
        if (at >= size) return false;
        length = (length & 0x7F) << 8 | d[at++];
    }
    if (length > size - at) return false;
    at += length;
    return true;
}

// (2026-12-18) What each message says. The game reads a message's bytes in a loop until none are left
// (sub_001D9DD0 calls sub_001D9770 while any remain), each one its type byte, then the fields that type's class reads
// (its vtable's second entry), in the byte stream's own sizes (vtable 0x337E30: 1, 2 and 4 bytes as they are, a text
// as its length, 1 byte or 2 with the top bit set, and its bytes). So one length the datagram gives can hold several
// messages (5 of type 22, or type 0 then type 2), and the next message starts where the last one's fields end: its
// type byte is read with no check but the factory's, so every message must be walked field by field to know where
// the next one starts. The fields below are each class's read, in order, from the game's code; where a count or a
// text's length from the datagram picks how far the game writes into a fixed object, the limit is that object's room.
struct Reader {
    const uint8_t* d;
    int at, end;
    bool Skip(int n) {
        if (n < 0 || end - at < n) return false;
        at += n;
        return true;
    }
    bool U8(int& v) {
        if (at >= end) return false;
        v = d[at++];
        return true;
    }
    bool U16(int& v) {
        if (end - at < 2) return false;
        v = d[at] | d[at + 1] << 8;
        at += 2;
        return true;
    }
    bool U32(uint32_t& v) {
        if (end - at < 4) return false;
        v = uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24;
        at += 4;
        return true;
    }
    // a text (vtable +0x50, sub_001DBEC0) into an object's field of `room` bytes: the game reads the length (sub_001DBC20)
    // and copies that many bytes, then a terminator, with no limit when it is read into a message (type 1 and 31 pass
    // none), so the length must leave room for the terminator
    bool Text(int room, int unit = 1) {
        int length = 0, low = 0;
        if (!U8(length)) return false;
        if (length & 0x80) {
            if (!U8(low)) return false;
            length = (length & 0x7F) << 8 | low;
        }
        return (length + 1) * unit <= room && Skip(length * unit);
    }
    // a wide text (vtable +0x54, sub_001DBFF0): the same, in 2-byte characters
    bool WideText(int room) { return Text(room, 2); }
};

// a player's machine as the lobby sends it (class vtable 0x339FA0, read by sub_001E7EF0): flags and its slot bytes,
// two numbers, one more byte (vtable 0x33A320), then one record for each of its four controllers that the mask's low
// bits name; the game keeps four, so higher bits name none. A controller's record (vtable 0x337520, sub_001D3200):
// a flag, the player's name (a wide text into 66 bytes, 0x26 to 0x68), two numbers, four bytes, then its base
// class's 30 bytes (sub_001E7D10)
bool PeerOk(Reader& r) {
    int v = 0, mask = 0;
    uint32_t n = 0;
    if (!r.U8(v) || !r.U8(v) || !r.U8(v) || !r.U8(mask) || !r.U8(v) || !r.U32(n) || !r.U32(n) || !r.U8(v))
        return false;
    if (mask > 0x0F) return false;
    for (int i = 0; i < 4; i++)
        if (mask & (1 << i) && !(r.U8(v) && r.WideText(0x68 - 0x26) && r.Skip(4 + 4 + 4 + 30))) return false;
    return true;
}

// a game's settings (class vtable 0x339A5C, read by sub_001E4440): four numbers, 36 + 8 + 16 bytes, then the
// game's 12 settings (its count, sub_001C3A80), each an id whose bits 20 to 23 say what follows: 0 a number (7 bits a
// byte, the top bit set on all but the last, sub_001DBA20; 64 bits take 10 bytes at most), 1 a text (a 32-bit length,
// which the game allocates, then the bytes).
//
// (2026-12-19) The game then takes each setting's definition from its low 16 bits less 1 (sub_001E4740) out of its
// own table of 12 (0x3B5828, filled by sub_00256820 at startup: kind, name, most characters), which stops the game
// past its end (sub_001C3A40, d1Net.cpp line 464, "invalid definition": the last 3 stops of a 1-hour fuzz run), and
// reads the value the way the definition's kind says, so a setting must name one of the 12 and be of its kind: a
// number read as a text would be taken for a pointer. A text is a wide string the game reads to its terminator, so it
// must end with one, within its definition's most characters (the host's name, the mission's file and name in every
// capture).
struct Setting {
    uint32_t kind, most;  // kind as in the id's bits 20 to 23; a text's most characters, its terminator included
};
constexpr Setting kSettings[12] = {
    {0x100000, 0x20},  {0x100000, 0x104}, {0, 8}, {0, 8}, {0, 8}, {0, 8},
    {0, 8},            {0, 8},            {0x100000, 0x104}, {0, 8}, {0, 8}, {0, 8},
};

bool SettingsOk(Reader& r) {
    if (!r.Skip(16 + 36 + 8 + 16)) return false;
    for (int i = 0; i < 12; i++) {
        uint32_t id = 0, length = 0;
        int b = 0x80;
        if (!r.U32(id)) return false;
        const uint32_t which = (id & 0xFFFF) - 1;  // wraps past the table for 0
        if (which >= 12 || (id & 0xF00000) != kSettings[which].kind) return false;
        if (kSettings[which].kind == 0) {
            for (int k = 0; b & 0x80; k++)
                if (k == 10 || !r.U8(b)) return false;
        } else {
            if (!r.U32(length) || length < 2 || length % 2 || length > 2 * kSettings[which].most ||
                length > uint32_t(r.end - r.at))
                return false;
            if (r.d[r.at + length - 1] || r.d[r.at + length - 2]) return false;
            r.at += int(length);
        }
    }
    return true;
}

// one message: its type byte, then its class's fields (types 15 to 30 begin with their base class's 32-bit number,
// sub_001CE6C0). B = 1 byte, W = 2, D = 4.
//
// A controller: types 0, 2, 3 and 8 name a player by their machine's slot and one of its 4 controllers, and the game's
// handlers for them (table 0x376FE8: sub_001C5E20, 1C5DF0, 1C5DC0 and 1C5D20) look the controller up with no check
// but the one that stops the game (sub_001C4B20, "invalid controller ID", two fuzz stops), so it must be 0 to 3. A
// slot no machine has is skipped by the game itself (sub_001C5CE0 finds none). The host also speaks for other slots
// (type 5, every capture), so a slot is not tied to its sender here.
constexpr int kControllers = 4;

bool MessageOk(Reader& r) {
    int type = 0, v = 0, count = 0;
    uint32_t n = 0;
    if (!r.U8(type)) return false;
    auto fixed = [&](int bytes) { return r.Skip(bytes); };
    switch (type) {
        case 0:  // D, the controller, the slot
        case 2:
            return r.U32(n) && r.U8(v) && v < kControllers && fixed(1);
        case 1:  // D, the player's name (32 bytes of room), the mission's file (260)
            return r.U32(n) && r.Text(0x3C - 0x1C) && r.Text(0x140 - 0x3C);
        case 3:  // a flag, the controller, the slot
            return r.U8(v) && r.U8(v) && v < kControllers && fixed(1);
        case 8:  // the controller, the slot, B
            return r.U8(v) && v < kControllers && fixed(2);
        case 27:  // B B B
            return fixed(3);
        case 4:  // a count, then 4 W for each, into four arrays of 8 (0x1E to 0x5E)
            return r.U8(count) && count <= 8 && fixed(8 * count);
        case 5:  // B
            return fixed(1);
        case 6:  // nothing
        case 14:
            return true;
        case 7:  // B B
            return fixed(2);
        case 9:  // B B, a count, then 4 W for each, into four arrays of 8 (0x1C to 0x5C)
            return r.U8(v) && r.U8(v) && r.U8(count) && count <= 8 && fixed(8 * count);
        case 10:  // B D
            return fixed(5);
        case 11:  // D D D B B
            return fixed(14);
        case 12:  // W B W
            return fixed(5);
        case 13:  // W B
            return fixed(3);
        case 15:  // D
            return fixed(4);
        case 16:  // D D D
            return fixed(12);
        case 17:  // W x7, D, B x5, W, and a D when that W is 0
            if (!fixed(14 + 4 + 5) || !r.U16(v)) return false;
            return v != 0 || fixed(4);
        case 18:  // D, W and a D when it is 0, B B, a count, B B, then 19 bytes for each, into arrays of 4
            if (!fixed(4) || !r.U16(v) || (v == 0 && !fixed(4))) return false;
            if (!r.U8(v) || !r.U8(v) || !r.U8(count) || !r.U8(v) || !r.U8(v)) return false;
            return count <= 4 && fixed(19 * count);
        case 19:  // D W W W W B B
            return fixed(4 + 8 + 2);
        case 20:  // D W D D B B B B D D D
            return fixed(4 + 2 + 8 + 4 + 12);
        case 21:  // D D D D D D D D B
            return fixed(4 + 28 + 1);
        case 22:  // D D D W W W B B B
            return fixed(4 + 8 + 6 + 3);
        case 23:  // D W D B
            return fixed(4 + 2 + 4 + 1);
        case 24:  // W W W W
            return fixed(8);
        case 25:  // D B D W x12
            return fixed(4 + 1 + 4 + 24);
        case 26:  // D D B x8
            return fixed(4 + 4 + 8);
        case 28:  // D W W W W B B
            return fixed(4 + 8 + 2);
        case 29:  // D W B
            return fixed(4 + 2 + 1);
        case 30:  // D B B B
            return fixed(4 + 3);
        case 31:  // a flag, a text (35 bytes of room, 0x19 to 0x3C), and D D when the flag is set
            if (!r.U8(v) || !r.Text(0x3C - 0x19)) return false;
            return v == 0 || fixed(8);
        case 32:  // D D
        case 36:
            return fixed(8);
        case 33:  // a player's machine, B
            return PeerOk(r) && fixed(1);
        case 34:  // D, and when it is not negative: 36 bytes, a player's machine, B, the game's settings
            if (!r.U32(n)) return false;
            if (int32_t(n) < 0) return true;
            return fixed(36) && PeerOk(r) && fixed(1) && SettingsOk(r);
        case 35:  // a player's machine
            return PeerOk(r);
        case 37:  // B B B
            return fixed(3);
        case 38:  // D
            return fixed(4);
        case 39:  // D B B B B B
            return fixed(4 + 5);
        case 40:  // D D B
            return fixed(9);
        case 41:  // B, 36 + 8 + 16 bytes
            return fixed(1 + 36 + 8 + 16);
        case 42:  // 8 bytes, D
            return fixed(12);
        case 43:  // 8 bytes, B, D, the game's settings
            return fixed(8 + 1 + 4) && SettingsOk(r);
        case 44:  // B W
            return fixed(3);
        default:  // no such type: the game stops (sub_001DA130, "No factory for this message type")
            return false;
    }
}

// the messages one length holds, back to back, to its last byte
bool MessagesOk(const uint8_t* d, int at, int length) {
    Reader r{d, at, at + length};
    while (r.at < r.end)
        if (!MessageOk(r)) return false;
    return true;
}

}  // namespace

// (2026-12-18) the header's count: the game's receive (sub_001D5FC0) walks the messages by bits 1 to 3 of byte 5, not
// by n, so the two must agree: when they did not, it read lengths past the 4 it keeps (PayloadLengths.h, "Attempted
// access beyond the end of a CPayloadLengths") and messages from the wrong place (two fuzz stops each). In every
// capture they agree.
bool GameMessageOk(const uint8_t* d, int size) {
    constexpr int kHeader = 6;  // the length and the 4 bytes
    constexpr int kMaxMessages = 4;
    if (size < kHeader || (d[0] | d[1] << 8) != size - 2) return false;
    const int kind = (d[5] & 0x0E) ? 7 : d[5] >> 4;
    int at = kHeader, length = 0;
    if (kind == 1 || kind == 2) {
        at += 2;
    } else if (kind == 7) {
        if (size < at + 3) return false;
        const int n = d[at + 1];
        if (n < 1 || n > kMaxMessages || n != ((d[5] >> 1) & 7)) return false;
        const uint8_t high = d[at + 2];
        at += 3;
        if (size < at + n + 1) return false;
        int messages[kMaxMessages], total = 0;
        for (int i = 0; i < n; i++) {
            messages[i] = ((high >> 2 * i) & 3) << 8 | d[at + i];
            if (messages[i] == 0) return false;
            total += messages[i];
        }
        at += n + 1;  // the low bytes and the byte after them
        if (!Block(d, size, at, length) || length != total) return false;
        for (int i = 0, m = at - length; i < n; m += messages[i++])
            if (!MessagesOk(d, m, messages[i])) return false;
    }
    if (d[5] & 1) {
        if (!Block(d, size, at, length)) return false;
    }
    return at == size;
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
