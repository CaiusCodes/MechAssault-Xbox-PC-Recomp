// The game's messages between two players, locked so that the server which passes them on reads none of them and changes
// none unnoticed. Between session.cpp and client.h: what the game says goes in at Send, what the other players' games said
// comes out through Open. No sockets, no clock and no threads in here, as in client.h; the caller has the lock.
//
// wire.h and the server know nothing of it. Every message is a kToPlayer with both ports 0 (the game's own are inside):
//   key     1, this layer's version (1), 1 when an answer is wanted (else 0), the sender's public key (32), the first
//           8 bytes of the key it has of yours, or 0s
//   locked  2, a counter (8, highest byte first), the tag (16), then locked: the part (1: 0 whole, 1 first half, 2 second
//           half), the game's from and to ports (2 each), the game's bytes
//           part 3, ports 0: who I am, for the host alone: my lasting public key (32) and the proof that I have its
//           secret (16). Sent until part 4 (ports 0, one byte 0) says that it came
// The lasting key is made from a secret of its own that never leaves the device (not Identity::key, which the server is
// told: it could pass for the player with that), so that a host knows a player again whom he sent out, in a
// later match too. The proof: BLAKE2b of 16 bytes, keyed with X25519 of the lasting secret and the host's key of this
// match, over "MechAssault player 1", the lasting key, the sender's key of this match and the host's. A host's game gets
// nothing of a player's before that. The other players never hear it; and who deletes that secret is somebody new.
// A new key pair for each match (X25519). Each pair of players has two keys, one for each direction: the 64 bytes of
// BLAKE2b, keyed with the shared secret, over "MechAssault relay 1" and both public keys, the lower first; the first 32
// are what the owner of the lower one locks with. XChaCha20-Poly1305 (Monocypher's crypto_aead_lock), with the counter as
// the first 8 bytes of the nonce and the message's first 9 bytes as what is checked but not locked.
//
// What it does not do: the players' keys reach each other through the server, so a server that lies can give each side a
// key of its own and sit in the middle. It still sees who plays with whom, when, and how much; and what a host announces
// (the match's name, map and players), which it has to hand to whoever types the code.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "client.h"

namespace net {

class Secret {
public:
    using Key = std::array<uint8_t, 32>;
    // a payload for one seat: false when it could not be sent
    using Out = std::function<bool(int seat, const uint8_t* data, size_t size)>;
    using Open = std::function<void(int seat, uint32_t standin, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size)>;
    using Random = void (*)(void* out, size_t size);
    // the host's: a player has proved who he is. False: he is not let in, and nothing of his is opened any more
    using Allow = std::function<bool(uint32_t standin, const Key& who)>;

    Secret(const std::array<uint8_t, 16>& own, Out out, Open open, Allow allow, Random random);
    ~Secret();
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;

    void Reset();  // another match: a new key pair, and nobody known
    // the game's, for one seat or kAllSeats; waits here until that player's key has come
    void Send(int seat, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now);
    void Receive(int seat, uint32_t standin, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now);
    // who is in the room, and how many lists have come (Client::lists): keys go to whoever has none yet
    void Tick(const std::vector<Client::Seat>& players, uint32_t lists, int self, int64_t now);

    uint64_t refused() const { return refused_; }  // messages that were not locked, or not with the right key
    bool Ready(uint32_t standin) const;            // both sides have each other's key
    bool Who(uint32_t standin, Key& who) const;    // the host's: false until he has proved it
    // The host's: everybody in the room has proved who he is, is let in, and has been heard since the newest list. The last because
    // a seat's stand-in address proves nothing: whoever takes a friend's who has left is that friend until he has to lock something
    bool AllKnown() const;
    // the host's: who has a seat and has not said who he is for longer than any network takes. The real program always does
    std::vector<uint32_t> Silent() const;
    void Bar(uint32_t standin);                    // nothing of this player's is opened any more, in this match

private:
    struct Waiting {
        uint16_t from_port = 0, to_port = 0;
        std::vector<uint8_t> data;
        int64_t at = 0;
    };
    struct Peer {
        uint32_t standin = 0;
        int seat = -1;                  // -1: not in the room now
        bool known = false, has_mine = false, proved = false;  // proved: he locked something with it
        Key key{}, lock{}, unlock{};    // his public key; what we lock with, and what he locks with
        uint64_t sent = 0;              // counters: never the same again while our key pair is the same (Find)
        uint64_t newest = 0, seen = 0;  // his newest counter, and which of the 64 up to it came
        int64_t told = -1, wait = 0, changed = -1;
        std::vector<Waiting> waiting;
        Waiting half;                   // of a message in two parts, the one that came first
        uint64_t half_number = 0;       // the first part's counter; 0: none
        bool half_second = false;
        bool named = false, heard_me = false, barred = false;  // he proved who he is; he knows who I am; he is out
        int64_t gone = 0, sat = 0, spoke = -1;  // when he lost his seat, when he got this one, when he last locked something
        int64_t awaited = 0;            // for how long he has had it, only while this side was awake
        Key who{};
        int64_t said = -1;              // when he was told last who I am
        std::vector<Waiting> early;     // of a player who has not proved who he is yet
    };

    Peer* Find(uint32_t standin, int64_t now);
    void Seat(Peer& p, int seat, int64_t now);
    void Tell(Peer& p, int64_t now);
    void TakeKey(Peer& p, const uint8_t* data, size_t size, int64_t now);
    void TakeLocked(Peer& p, const uint8_t* data, size_t size, int64_t now);
    void Lock(Peer& p, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size);
    void Part(Peer& p, uint8_t part, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size);
    void Flush(Peer& p, int64_t now);
    void Wipe();
    void Give(Peer& p, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now);
    void SayWho(Peer& p, int64_t now);
    void TakeWho(Peer& p, const uint8_t* data, size_t size, int64_t now);

    Out out_;
    Open open_;
    Allow allow_;
    Random random_;
    Key secret_{}, public_{};
    Key lasting_secret_{}, lasting_{};
    int self_ = -1;                     // our seat; the host has 0
    std::vector<Peer> peers_;
    std::vector<Key> before_;           // keys somebody had earlier in this match: never taken again
    uint64_t places_ = 0;               // how many there have been in peers_
    uint32_t lists_ = 0;
    int64_t listed_ = 0, ticked_ = 0;   // when the newest list came; the last Tick
    bool full_ = false;                 // somebody in the room has no place in peers_
    uint64_t refused_ = 0;
};

}  // namespace net
