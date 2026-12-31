// The messages between a player's copy of the game and our relay server, byte by byte (net/README.md has the table and
// the reasons). Both sides use this file. It knows nothing of sockets, clocks or the game.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace net {

inline constexpr uint8_t kVersion = 1;
inline constexpr size_t kHead = 4;               // 'M' 'R', the version, the kind
inline constexpr size_t kPass = 8;
inline constexpr size_t kProof = 8;              // with a host's seat, for his code: his to show when he asks for it again
inline constexpr size_t kPlayHead = kHead + kPass + 1 + 2 + 2;  // before the game's own bytes
inline constexpr size_t kMaxPayload = 1472;      // the most the game's own filter lets through (datagram_check.cpp)
inline constexpr size_t kMaxAnnouncement = 512;  // the same filter's limit for an announcement
inline constexpr size_t kMaxNotice = 160;
inline constexpr size_t kHelloSize = 240;        // filled up, so that no answer is longer than its question
inline constexpr size_t kMaxMessage = kPlayHead + kMaxPayload;
inline constexpr size_t kCodeLength = 7;
inline constexpr int kMaxSeats = 8;              // the game's own limit for System Link
inline constexpr uint8_t kAllSeats = 0xFF;
inline constexpr uint8_t kListKnown = 0xFF;      // in a sign of life: you have the newest list
inline constexpr uint8_t kTakesPlayers = 1;      // in the host's sign of life
inline constexpr uint8_t kAway = 2;              // there too: his app is behind another one, and his game stands still
inline constexpr size_t kToken = 8;              // two players' own, for what they say to each other directly
inline constexpr size_t kVersionSize = 16;       // what has to be equal for two copies to play together (client.h)
// what upstream's code screen can type: no 0 1 I L O U
inline constexpr char kCodeLetters[] = "23456789ABCDEFGHJKMNPQRSTVWXYZ";
inline constexpr int kCodeLetterCount = int(sizeof(kCodeLetters)) - 1;

// how often a player gives a sign of life, and how long either side waits for one (milliseconds)
inline constexpr int64_t kLifeEvery = 2000;
inline constexpr int64_t kSilentFor = 30000;

enum Kind : uint8_t {
    kHello = 1, kLookUp = 2, kHost = 3, kJoin = 4,
    kToPlayer = 16, kLife = 17, kAnnounce = 18, kLeave = 19,
    // Direct play (agreed with Nikguy321, issue #20, 2026-12-31, but for the list's number, which came later). kDirect: a
    // player's pass (8), 1 when he lets the others see his address, else 0 (1), and the number of the newest player list he has (2):
    // a yes is for those on it, and none at all with an older one, so that nobody he does not know of yet is told his
    // address. Said again with each sign of life and each new list, for it has no answer of its own. For two who both said yes,
    // the server tells each where the other is (kDirectPeer); everything else stays as it is
    kDirect = 20,
    // from player to player, never to the server or from it: the pair's token (8), then
    kReach = 21,       // 0 a question, 1 its answer (1): whether the way between them is open
    kDirectPlay = 22,  // what a kToPlayer has behind its ports, for one player
    // The host sends a player out (agreed, as above). His pass (8), the player's seat (1) and stand-in address (4), which
    // has to be that seat's. The player gets kClosed with Removed; his device gets no seat in this room again, nor in the
    // next one with the same code. The answer is the list without him; asked again until that has come
    kRemove = 31,
    kInfo = 129, kFound = 130, kSeat = 131, kRefused = 132,
    kFromPlayer = 144, kLifeBack = 145, kAnnounced = 146, kClosed = 147, kProve = 148,
    // the receiver's pass (8), the other player's seat (1), stand-in address (4), address (16, IPv4 as ::ffff:a.b.c.d) and
    // port (2), and their token (8). The address and the port all 0: not directly any more
    kDirectPeer = 149,  // 150 to 159 kept free
};

enum class State : uint8_t { On = 0, Paused = 1, Update = 2 };

// An app takes a number it does not know for "not now, try again in a moment": a later server may have more of them.
enum class Reason : uint8_t {
    None = 0,
    StaleCookie = 1,  // ask for a new one and try again; the player never sees this
    NoRoom = 2,       // no room has that code
    Closed = 3,       // its host left a short while ago; he may be back with the same code
    Full = 4,
    Started = 5,      // its match is under way
    Version = 6,      // another version of the game, or other packs
    Limit = 7,        // too many tries from this home: a minute's wait
    Paused = 8,
    Update = 9,       // this app is too old for the server
    Busy = 10,        // the server has no free room
    Address = 11,     // another player in the room has the same stand-in address: take a new one
    Away = 12,        // its host is behind another app, or not heard: he may be back any moment, so ask again
    // why a room or a seat ended (kClosed)
    HostLeft = 32,
    Silent = 33,      // nothing heard for kSilentFor
    Unknown = 34,     // the server does not know this pass, as after its restart
    Stopping = 35,
    Replaced = 36,    // the same device came back in with a new request
    Removed = 37,     // the host sent this device out; an answer to kJoin too
    // the player's side's own words, never sent
    Unreachable = 64,
    NoAnswer = 65,    // the room is there, but its host's game never announced itself
};

// A stand-in address is 10.x.y.z as a number, the 10 in its highest byte and first on the wire: never a real address.
inline constexpr bool ValidStandIn(uint32_t a) { return a >> 24 == 10 && (a & 0xFFFFFF) != 0; }

inline bool ValidCode(const char* code) {  // kCodeLength characters
    for (size_t i = 0; i < kCodeLength; i++)
        if (!code[i] || !std::strchr(kCodeLetters, code[i])) return false;
    return true;
}

struct Address {  // a real one: a socket's
    std::array<uint8_t, 16> ip{};  // IPv4 as ::ffff:a.b.c.d
    uint16_t port = 0;
    bool operator==(const Address& o) const { return ip == o.ip && port == o.port; }
};

// Reads a message. Past its end everything is 0 and ok() is false: no reading function can leave the buffer.
class Reader {
public:
    Reader(const uint8_t* data, size_t size) : at_(data), left_(size) {}
    bool ok() const { return ok_; }
    size_t left() const { return left_; }
    const uint8_t* at() const { return at_; }
    uint8_t U8() {
        const uint8_t* p = Take(1);
        return p ? p[0] : 0;
    }
    uint16_t U16() {
        const uint8_t* p = Take(2);
        return p ? uint16_t(p[0] << 8 | p[1]) : 0;
    }
    uint32_t U32() {
        const uint8_t* p = Take(4);
        return p ? uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3] : 0;
    }
    uint64_t U64() {
        const uint64_t high = U32();
        return high << 32 | U32();
    }
    void Bytes(void* out, size_t n) {
        const uint8_t* p = Take(n);
        if (p) std::memcpy(out, p, n);
        else std::memset(out, 0, n);
    }

private:
    const uint8_t* Take(size_t n) {
        if (n > left_) {
            ok_ = false;
            left_ = 0;
            return nullptr;
        }
        const uint8_t* p = at_;
        at_ += n;
        left_ -= n;
        return p;
    }
    const uint8_t* at_;
    size_t left_;
    bool ok_ = true;
};

// Writes a message into its own buffer, which holds the longest one there is. What would not fit is left out, and
// ok() is false.
class Writer {
public:
    explicit Writer(Kind kind) {
        U8('M');
        U8('R');
        U8(kVersion);
        U8(kind);
    }
    bool ok() const { return ok_; }
    size_t size() const { return size_; }
    const uint8_t* data() const { return data_; }
    void U8(uint8_t v) {
        if (uint8_t* p = Room(1)) p[0] = v;
    }
    void U16(uint16_t v) {
        if (uint8_t* p = Room(2)) p[0] = uint8_t(v >> 8), p[1] = uint8_t(v);
    }
    void U32(uint32_t v) {
        U16(uint16_t(v >> 16));
        U16(uint16_t(v));
    }
    void U64(uint64_t v) {
        U32(uint32_t(v >> 32));
        U32(uint32_t(v));
    }
    void Bytes(const void* in, size_t n) {
        uint8_t* p = Room(n);
        if (p && n) std::memcpy(p, in, n);
    }
    void FillTo(size_t size) {
        while (ok_ && size_ < size) U8(0);
    }

private:
    uint8_t* Room(size_t n) {
        if (n > sizeof(data_) - size_) {
            ok_ = false;
            return nullptr;
        }
        uint8_t* p = data_ + size_;
        size_ += n;
        return p;
    }
    uint8_t data_[kMaxMessage];
    size_t size_ = 0;
    bool ok_ = true;
};

// the kind of a message of ours, 0 for anything else; `version` gets its version
inline uint8_t KindOf(const uint8_t* data, size_t size, uint8_t& version) {
    if (size < kHead || data[0] != 'M' || data[1] != 'R') return 0;
    version = data[2];
    return data[3];
}

}  // namespace net
