// Direct play: what two players who both let the other see their address say to each other without the server (wire.h: kDirect,
// kDirectPeer, kReach, kDirectPlay). Beside client.h, and like it without sockets, clock or threads; the caller has the lock.
//
// The server tells each of the two where it sees the other, and gives them a token. Both then ask each other for 3 seconds
// whether the way is open: a router at home lets in what comes from where its own side has just sent something. Once an
// answer came, the game's messages go that way, and a question four times a second shows that it still holds. Without an
// answer for 2 seconds they go through the server again at once, and the two try anew: straight away, then every 30 seconds.
//
// Only an answer counts, not what else arrives: it alone shows that the way there is open too. Each side decides that for its own
// messages. What passes here is what the server would have passed on, locked by secret.h, whose keys still go through the server;
// so nothing on this way has to be believed. The other's address stays the one the server named: only the port may be
// another, as some routers give each way its own. So a player cannot have this game's messages sent to somebody else.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "client.h"

namespace net {

class Direct {
public:
    using Send = std::function<void(const Address& to, const uint8_t* data, size_t size)>;
    using Data = std::function<void(int seat, uint32_t standin, const uint8_t* data, size_t size)>;

    Direct(Send send, Data data) : send_(std::move(send)), data_(std::move(data)) {}

    void Meet(const Client::Meeting& m, int64_t now);  // what the server said of one
    void Reset() { peers_.clear(); }
    // A locked message for one player. False: not this way, now
    bool Play(int seat, const uint8_t* data, size_t size, int64_t now);
    void Receive(const Address& from, const uint8_t* data, size_t size, int64_t now);  // what came from anywhere but the server
    void Tick(const std::vector<Client::Seat>& players, int64_t now);  // who is in the room; every 25 ms
    int Open(int64_t now) const;                                       // to how many the way is open

private:
    struct Peer {
        int seat = 0;
        uint32_t standin = 0;
        Address told, at;       // where the server saw him; where his own messages come from
        uint64_t token = 0;
        int64_t tries = 0;      // since when this try goes on
        int64_t asked = -1;     // the last question; -1: none yet
        int64_t answered = -1;  // the last answer; -1: the way is not open
    };
    bool IsOpen(const Peer& p, int64_t now) const;
    void Reach(const Peer& p, const Address& to, bool answer);

    Send send_;
    Data data_;
    std::vector<Peer> peers_;
};

}  // namespace net
