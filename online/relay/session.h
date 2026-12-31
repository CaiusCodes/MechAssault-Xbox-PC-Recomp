// Online play for one running game: a thread and a socket round the player's side of the relay (client.h). The game's own threads say
// what they want and send; what arrives goes back through the functions given at the start. Of the game it knows only how its System
// Link finds a match: searches and announcements go to one port by broadcast, all else to one player's stand-in address. online.cpp
// is what the game itself calls.
//
// Locks: the game's socket layer (xnet) calls Hosting and Left with its own lock held, so these only set flags; and none of GameSide's
// functions that go into that layer is ever called with this one's lock held.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "client.h"
#include "direct.h"
#include "secret.h"
#include "sockets.h"

namespace net {

// Addresses are in network order here, ports are the game's own numbers. The last five may be left out.
struct GameSide {
    uint16_t games_port = 0;  // where searches and announcements go
    std::function<std::vector<uint8_t>()> make_search;
    // fits an announcement to one search, its host at that address; false when either has not the game's own shape
    std::function<bool(const uint8_t* search, int size, uint32_t host, std::vector<uint8_t>& announcement)> answer_search;
    // a message for the game's socket on `port`. False: it cannot be reached now, as when the app has just gone behind another one
    std::function<bool(uint16_t port, uint32_t address, uint16_t from_port, const uint8_t* data, int size)> inject;
    std::function<bool()> forget;                  // a match is over: drop what arrived and was not read yet. False: not now either
    std::function<bool(const std::vector<uint8_t>& announcement)> full;  // no slot is open in that match
    std::function<bool()> away;                    // the game stands still behind another app: it reads and answers nothing
    std::function<void()> thread;                  // called by the thread as it starts
    std::function<void(const char* line)> log;     // never an address or a code
};

class Session {
public:
    // server: a name or an address, with :port or without; a * in it stands for the letter a code begins with
    // own (ours): what this player's lasting key is made from (secret.h), never sent; none: one by chance
    Session(const std::string& server, const Client::Identity& identity, GameSide game,
            const std::array<uint8_t, 16>* own = nullptr);
    ~Session();  // leaves the match and ends the thread
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    static void Random(void* out, size_t size);  // from the system: for keys

    void Choose(bool online);     // the player went to online play, or away from it
    uint32_t StandIn() const { return standin_; }
    void Send(uint16_t from_port, uint32_t address, uint16_t port, const uint8_t* data, int size);
    void Hosting(bool on);        // the game opened a match of its own, or closed it
    void Left();                  // the game left the match it had joined
    // the host's (ours; secret.h): whom he sends out, now and whenever that player comes back. Out: everybody who is not let in
    void Out(const std::vector<Secret::Key>& keys);
    bool Remove(uint32_t standin, Secret::Key& who);  // network order. False: he is not here, or has not proved who he is yet
    bool Removed();               // the match he joined last sent him out
    void PlayDirect(bool on);     // the player lets the others see his address, and plays directly with those who do too (direct.h)
    void HandOver();              // ours: the game restarts itself: not a word more, and the seat stays for the new copy, which asks for it
    void Goodbye();               // the program ends: the match is left at once, by whatever thread asks for it

    std::string HostCode();       // of the match this game hosts, once there is one
    uint64_t HostProof();         // that the code is this device's
    void LastCode(const std::string& code, uint64_t proof);  // of its last one, before the game restarted itself: wanted again
    void LookUp(const std::string& code);    // what the player typed; "" forgets it
    enum class Found { None, Waiting, Yes, No };
    Found found(Reason& why);     // why: with No
    bool HostAway();              // Waiting, because its host is behind another app
    bool HostLost();              // in the match he joined last, its host's game fell silent, without a word that he left
    Client::Service service();
    std::string Status();         // one line for the player

private:
    enum class Role { None, Host, Guest };
    struct Message {
        uint32_t address = 0;  // to whom or from whom
        uint16_t port = 0, from_port = 0;
        std::vector<uint8_t> data;
        int64_t at = 0;
    };
    struct Newcomer {              // to a host's match
        uint32_t standin = 0;
        int64_t since = 0;
        bool greeted = false, asked = false, in = false;  // in: this game has got both
        std::vector<Message> first;
    };
    struct Allowance {
        double messages = 0, bytes = 0;
        int64_t at = 0;
    };
    struct Lookup;                 // a question to the system for the server's address, on its way

    static int64_t Now();
    void Log(const char* format, ...) __attribute__((format(printf, 2, 3)));
    void Wake();
    void Run();
    bool Lost(int64_t now) const;
    void Resolve(int64_t now);
    void Reach(const sockaddr_storage& to, socklen_t size);
    void Reopen(int64_t now);
    void Read(int64_t now);
    void Drive(int64_t now, bool away);
    void DriveHost(int64_t now, bool away);
    void DriveLook(int64_t now);
    void Over(int64_t now);
    void Write(const uint8_t* data, size_t size);
    void WriteTo(const Address& to, const uint8_t* data, size_t size);
    void Take(int seat, uint32_t standin, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size);

    const std::string server_;
    const GameSide game_;
    const uint32_t standin_;  // network order
    std::atomic<bool> chosen_{false}, hosting_{false}, left_{false}, stop_{false};
    sys::Waker wake_;

    std::mutex lock_;  // everything below
    Client client_;
    Secret secret_;                    // between the client and the game: what the server passes on is locked
    Direct direct_;                    // those of its messages that need no server
    bool directly_ = false;            // the player said so
    int open_ = 0;                     // to how many the way is open, as last told to the log
    sys::Socket socket_ = sys::kNone;
    bool bad_ = false;                 // the system refused to send: another network, perhaps
    int64_t opened_ = 0;
    sockaddr_storage to_{};
    socklen_t to_size_ = 0;
    char letter_ = 0;                  // of the code whose server that is
    int64_t resolved_ = 0, greeted_ = 0;
    std::shared_ptr<Lookup> lookup_;
    Role role_ = Role::None;
    int64_t again_ = 0;                // when to ask for the room or the seat again
    int tries_ = 0;
    bool cut_ = false;                 // he had his seat, and lost it without anybody's word: not even the room may be there at once
    bool refused_ = false;             // the server does not open this host's room: his code is no use to anybody
    bool replaced_ = false;            // another copy with this device's key hosted in his place, once
    bool takes_ = true;                // the host's game took players when it was last asked
    std::vector<uint32_t> back_;       // who was in his match when the server lost it: they come back without greeting anybody
    size_t players_ = 0;               // in the match, as last told to the log
    int64_t went_ = 0, shut_until_ = 0;  // the host is behind another app since then; back, but not ready for the others before then
    bool with_others_ = false;         // as he went, somebody was in his match
    int64_t host_heard_ = 0;           // in the match he joined last; 0: its host left, or there was none
    std::string code_, join_, joined_, host_code_, seen_code_;
    uint64_t host_proof_ = 0;
    Reason ended_ = Reason::None;      // why the match his code found is none for him, until he types one again
    bool host_away_ = false;           // the server's last word about his code was that its host is away
    int64_t seen_ = 0;                 // when the server last knew the match he typed
    bool gone_ = false;                // it does not now, but did a moment ago
    int look_tries_ = 0;
    int64_t look_next_ = 0, searched_ = 0, sent_ = 0;
    std::vector<uint8_t> search_, announcement_;
    uint16_t announcement_port_ = 0;
    bool announcement_new_ = false, announcement_said_ = false;
    int64_t asked_ = 0, announced_ = 0;
    std::vector<Message> held_, arrived_;
    bool forget_ = false, ask_ = false;
    Allowance allowed_[kMaxSeats];
    Newcomer newcomers_[kMaxSeats];
    uint64_t dropped_ = 0;
    std::vector<Secret::Key> out_;     // a host's: who is not let in
    std::vector<uint32_t> sent_out_;   // by stand-in address, still to be told to the server
    bool removed_ = false;

    std::thread thread_;
};

}  // namespace net
