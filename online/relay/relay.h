// The relay server's rules (net/README.md). No sockets, no clock, no files: every datagram that arrives goes into
// Receive with the time it came, and what has to be sent comes out through the function given at the start. So the tests
// can run years of it in a second, over a network as bad as they like (tests/rules.cpp). One thread.
//
// What a stranger can do here is what this file is about: nothing is kept for an address before it has proved itself,
// nothing grows without a limit, and no message is trusted to be as long as it says.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "wire.h"

namespace net {

struct RelaySettings {
    char letter = 'A';            // the first character of every code: which server this is
    bool paused = false;          // no new rooms, no look-ups; matches under way go on
    uint32_t oldest_build = 0;    // an app older than this has to update
    std::string notice;           // a line for the players, plain letters
    int rooms = 64;
    int rooms_a_home = 4;         // one address, or one /48 of IPv6: open rooms, and closed ones whose code is kept
    int players_a_home = 16;
    int requests_a_home = 5;      // look-ups, rooms and seats asked for in a second, twenty times that at once
    std::array<uint8_t, 16> secret{};  // the same at every start, so that a host's proof of his code outlasts one; zeros: none
};

// Everything that is written down about what went on: numbers only.
struct Counts {
    uint64_t in = 0, in_bytes = 0, out = 0, out_bytes = 0;
    uint64_t passed = 0;          // the game's messages handed on, once for each receiver
    uint64_t junk = 0;            // not ours, or broken
    uint64_t strangers = 0;       // a pass nobody has
    uint64_t too_many = 0;        // dropped over a player's limit
    uint64_t refused = 0;
    uint64_t rooms = 0, players = 0;  // opened and let in, since the start
    uint64_t longest = 0;         // the longest message of the game's
};

class Relay {
public:
    using Random = void (*)(void* out, size_t size);
    using Send = void (*)(void* user, const Address& to, const uint8_t* data, size_t size);

    Relay(const RelaySettings& settings, Random random, Send send, void* user);
    Relay(const Relay&) = delete;

    // One datagram. `data` is the caller's buffer and may be written to: a player's message is changed in place.
    void Receive(const Address& from, uint8_t* data, size_t size, int64_t now);
    // What only time brings: silent players, codes no longer kept. Call it a few times a second.
    void Tick(int64_t now);
    // The settings that may change while it runs: paused, oldest_build, notice.
    void Change(const RelaySettings& settings);
    // Tells everybody that the server stops.
    void Stop();

    int OpenRooms() const;
    int Players() const;
    const Counts& counts() const { return counts_; }

private:
    using Home = std::array<uint8_t, 16>;
    struct Player {
        uint64_t pass = 0;          // 0: the seat is free
        Address at;                 // proved by a cookie, when he sat down or since
        Home home{};                // where he sat down: his limits count there, wherever he goes
        std::array<uint8_t, 16> key{};
        uint32_t request = 0;
        uint32_t standin = 0;
        uint32_t clock = 0;         // his clock at his last sign of life, once there was one
        bool lives = false;
        bool direct = false;        // those on the newest list may see his address
        int64_t heard = 0;          // from that address
        double messages = 0, bytes = 0;  // what may still be sent for him now, counted once for each receiver
        int64_t filled = 0;
    };
    struct Room {
        enum { Free, Open, Kept } state = Free;  // Kept: closed, its code kept for its host
        char code[kCodeLength]{};
        std::array<uint8_t, 16> version{}, owner{};
        std::array<Player, kMaxSeats> players;   // the host has seat 0
        int seats = 0;
        uint16_t list = 0;          // the player list's number, one up at each change
        bool takes_players = true;
        int64_t back = 0;           // until then players take their seats in it though it is under way: kBackWithin
        bool away = false;          // its host said so, or he fell silent
        uint16_t port = 0;
        uint16_t announcement_size = 0;
        std::array<uint8_t, kMaxAnnouncement> announcement{};
        uint32_t announcement_number = 0;  // 0: none yet
        int64_t closed = 0;
        std::vector<std::array<uint8_t, 16>> out;  // the keys of the devices its host sent out: the code keeps them
        Home home{};                // of a kept one: its host's
        // for each two who play directly, the lower seat first: their token, 0 while they do not
        std::array<std::array<uint64_t, kMaxSeats>, kMaxSeats> tokens{};
    };
    struct Tries {
        double requests = 0, misses = 0;
        int64_t filled = 0;
    };
    struct HomeHash {
        const uint8_t* key;
        size_t operator()(const Home& h) const;
    };
    struct Seated {
        Room* room = nullptr;
        Player* player = nullptr;
        int seat = 0;
        explicit operator bool() const { return player != nullptr; }
    };

    static Home HomeOf(const Address& a);
    uint64_t Cookie(const Address& a, int64_t epoch) const;
    bool CookieOk(const Address& a, uint64_t cookie, int64_t now) const;
    void Out(const Address& to, const Writer& w);
    void Refuse(const Address& to, uint32_t request, Reason reason, const Room* room = nullptr);
    // whether something may still be said now to an address that has proved nothing
    struct Allowance {
        double have = 0;
        int64_t filled = 0;
        bool Take(double a_second, int64_t now);
    };
    void Close(const Address& to, uint64_t pass, Reason reason);

    void Hello(const Address& from, Reader r, size_t size, uint8_t version, int64_t now);
    void Request(const Address& from, uint8_t kind, Reader r, int64_t now);
    void LookUp(const Address& from, uint32_t request, const std::array<uint8_t, 16>& version, const char* code,
                Tries& tries, int64_t now);
    void Host(const Address& from, uint32_t request, const std::array<uint8_t, 16>& version, Reader r, int64_t now);
    void Join(const Address& from, uint32_t request, const std::array<uint8_t, 16>& version, Reader r, Tries& tries,
              int64_t now);
    void Play(const Address& from, uint8_t* data, size_t size, int64_t now);
    void Life(const Address& from, Seated s, Reader r, int64_t now);
    void Announce(const Address& from, Seated s, Reader r);
    void Remove(Seated s, Reader r, int64_t now);
    void Direct(const Address& from, Seated s, Reader r);
    void TellPeer(const Room& room, int to, int about, uint64_t token);  // token 0: not directly any more
    void Meet(Room& room, int a, int b);     // a new token for these two, told to both
    void Part(Room& room, int seat);         // nobody plays directly with him any more

    Tries& TriesOf(const Address& a, int64_t now);
    bool MayMiss(const Tries& tries, int64_t now) const;  // another wrong code is allowed
    void Missed(Tries& tries, int64_t now) const;
    uint64_t Proof(const char* code, const std::array<uint8_t, 16>& key) const;
    Room* Find(const char* code);
    Seated Find(uint64_t pass);
    void Sit(Room& room, int seat, const Address& from, const std::array<uint8_t, 16>& key, uint32_t request,
             uint32_t standin, int64_t now);
    void SendSeat(const Room& room, int seat);
    void SendLife(const Room& room, int seat, uint32_t clock, bool list);
    void NewList(Room& room);
    void Stand(Room& room, int seat, Reason why, int64_t now);   // a player goes; with the host, the room
    void Shut(Room& room, Reason why, int64_t now);              // why: HostLeft, or Away for one who may be back
    void NewCode(char* code);
    int PlayersOf(const Home& home, const Player* but) const;

    RelaySettings settings_;
    Random random_;
    Send send_;
    void* user_;
    uint8_t key_[16];
    std::vector<Room> rooms_;
    std::unordered_map<Home, Tries, HomeHash> tries_;
    Allowance answers_, unknown_;   // to hellos and old cookies; to passes nobody has
    int64_t last_ = 0, started_ = -1;
    Counts counts_;
};

}  // namespace net
