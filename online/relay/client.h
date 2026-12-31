// A player's side of the relay (net/README.md). As on the server's side there are no sockets and no clock in here: datagrams
// from the server go into Receive, Tick is called often (every 25 ms) with the time, and what has to be sent comes out
// through the function given at the start. It repeats whatever is not answered, so the caller only says what he wants and
// looks at what is. session.cpp is the caller, and does what stands here:
// - Not thread safe: one thread, or a lock round it. Data is called inside Receive, so under that lock it may only put the
//   message into a list. xnet::Inject comes after the lock is let go: xnet calls online::Hosting and online::Left with
//   its own lock held, and the two would wait for each other for ever.
// - The time is the system's (CLOCK_MONOTONIC), not the game's, which stands still while the app is behind another one. The
//   thread has to be one that never stands still (still::Never), or the host's room closes on everybody after kSilentFor while
//   he sends his friends the code. Android may stop the whole app all the same: when place() is Over with Silent or Unknown
//   and the game still hosts, Host(seats, code()) at once gets the same code back. Not after Replaced.
// - A Reason that is not in wire.h means "not now": try again in a moment.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "wire.h"

namespace net {

// What has to be equal for two copies to play together, in parts, so that a player who is refused can be told which one
// differs. Nothing of the device or the app's build in it: a PC and a phone can be equal.
struct Version {
    uint32_t game = 0;     // which game and release
    uint32_t network = 0;  // our own number: one up when copies before and after a change must not meet
    uint32_t packs = 0;    // a hash of the downloaded content in use, 0 without
    uint32_t spare = 0;
    bool operator==(const Version&) const = default;
};

class Client {
public:
    struct Identity {
        std::array<uint8_t, 16> key{};  // this device's own, kept beside the settings: gives a seat or a code back
        Version version;
        uint32_t standin = 0;           // the address the game takes for its own, the same all run: 10.x.y.z as a number, the
                                        // 10 in the highest byte (ntohl of online::StandIn; htonl again before Inject)
        uint32_t build = 0;             // the app's number, for the server's oldest_build; its highest 8 bits name the
                                        // program, 0 for this app
    };
    using Send = std::function<void(const uint8_t* data, size_t size)>;
    // a message of the game's from another player: his seat and stand-in address, the ports the game named
    using Data = std::function<void(int seat, uint32_t standin, uint16_t from_port, uint16_t to_port, const uint8_t* data,
                                    size_t size)>;
    using Random = void (*)(void* out, size_t size);

    // the server, as its last answer had it
    enum class Service { Unknown, Ready, Paused, Update, Unreachable };
    // a code that is looked up: Waiting (asked), NotReady (the room is there, its game has not announced itself yet),
    // Found, or No with a Reason
    enum class Look { None, Waiting, NotReady, Found, No };
    // Asking: a room was asked for. In: seated. Over: refused or ended, with a Reason. None: nothing asked, or left
    enum class Place { None, Asking, In, Over };

    struct Match {  // what a found code gives the game
        std::string code;
        uint32_t standin = 0;  // its host's
        uint16_t port = 0;
        std::vector<uint8_t> announcement;
    };
    struct Seat {
        uint8_t seat = 0;
        uint32_t standin = 0;
    };

    // another player who can be reached directly, or not any more (token 0)
    struct Meeting {
        int seat = 0;
        uint32_t standin = 0;
        Address at;
        uint64_t token = 0;
    };
    using Meet = std::function<void(const Meeting&)>;

    Client(const Identity& identity, Send send, Data data, Random random);

    // Whether the other players may see this one's address, and he theirs: off until said. `meet` hears of each who may too;
    // called inside Receive, as Data is. What is then said to them is direct.h's.
    void Direct(bool on);
    // On, but not said while false: somebody is in the room whom he does not want to be seen by, or does not know yet. Those he
    // plays directly with already stay
    void MayMeet(bool yes) { may_meet_ = yes; }
    void OnMeeting(Meet meet) { meet_ = std::move(meet); }

    // Asks the server how it is, without wanting anything else yet.
    void Greet();
    // Looks a code up once: ask again for news (what was found stays until then, looking() says so). "" forgets it.
    void LookUp(const std::string& code);
    // Opens a room. `wanted`: the code this device had last, or ""; `proof`: what came with it (proof()).
    void Host(int seats, const std::string& wanted, uint64_t proof);
    void Join(const std::string& code);
    // Leaves the room, or gives up asking for one.
    void Leave();

    // In a room of one's own: whether the game takes players now, and what it announces itself with.
    void TakesPlayers(bool yes) { takes_players_ = yes; }
    // His game stands still behind another app, or is back: told to the server at once, for the system may stop this thread too.
    void Away(bool yes);
    void Announce(uint16_t port, const uint8_t* data, size_t size);
    // The host sends a player out, by his stand-in address; asked until the list is without him.
    void Remove(uint32_t standin);
    // A message of the game's for one player or for kAllSeats. False when there is no room or it is too long.
    bool Play(int seat, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size);

    void Receive(const uint8_t* data, size_t size, int64_t now);
    void Tick(int64_t now);

    Service service() const { return service_; }
    const std::string& notice() const { return notice_; }
    Look look() const { return look_; }
    Reason look_reason() const { return look_reason_; }
    bool looking() const { return look_asked_.kind != 0; }  // an answer is still to come
    const Match& match() const { return match_; }
    const Version& theirs() const { return theirs_; }  // the host's, after a Reason::Version
    Place place() const { return place_; }
    Reason place_reason() const { return place_reason_; }
    const std::string& code() const { return code_; }   // the room's
    uint64_t proof() const { return proof_; }           // that this device had it: shown with its next wish for it
    int seat() const { return seat_; }                  // this player's; the host has 0
    const std::vector<Seat>& players() const { return players_; }  // everybody in the room, this player too
    uint32_t lists() const { return lists_; }           // how many such lists have come: another number, another list
    int SeatOf(uint32_t standin) const;                 // -1: not in the room
    int64_t round_trip() const { return round_trip_; }  // to the server and back, ms; -1: not known yet
    int64_t silent(int64_t now) const { return place_ == Place::In ? now - heard_ : 0; }  // in a room: since the server was heard last

private:
    struct Asked {  // a request on its way
        uint8_t kind = 0;
        uint32_t number = 0;
        int64_t first = 0, last = 0;
        int64_t wait = 0;
    };

    void Ask(Asked& a, uint8_t kind);
    bool Due(Asked& a, int64_t now);
    void SendHello();
    void SendRequest(const Asked& a);
    void SendLife(int64_t now);
    void SendAnnouncement();
    void End(Reason reason);
    void NotFound(Reason reason);
    void Out(const Writer& w);
    void TakeInfo(Reader r, uint8_t version, int64_t now);
    void TakeRefused(uint32_t number, Reason reason, Reader r);
    void TakeList(Reader r, int64_t now);

    Identity id_;
    Send send_;
    Data data_;
    Random random_;

    Service service_ = Service::Unknown;
    std::string notice_;
    bool greet_ = false;
    uint8_t number_[8]{};          // the hello's, so that an answer is known for one
    uint64_t cookie_ = 0;
    int64_t cookie_at_ = -1;       // when it came; -1: none
    int64_t hello_first_ = -1, hello_last_ = -1;
    int64_t ticked_ = -1;

    Look look_ = Look::None;
    Reason look_reason_ = Reason::None;
    Match match_;
    Version theirs_;
    std::string look_code_;
    Asked look_asked_;

    Place place_ = Place::None;
    Reason place_reason_ = Reason::None;
    std::string code_, wanted_;
    uint64_t proof_ = 0, shown_ = 0;
    int seats_ = kMaxSeats, seat_ = 0;
    Asked place_asked_;
    uint64_t pass_ = 0;
    uint16_t list_ = 0;
    std::vector<Seat> players_;
    uint32_t lists_ = 0;
    int64_t heard_ = 0, life_at_ = -1, proved_at_ = -1, round_trip_ = -1;
    bool takes_players_ = true, away_ = false;
    std::vector<uint32_t> removing_;
    int64_t removed_at_ = -1;      // last asked; -1: at once
    Meet meet_;
    bool direct_ = false, may_meet_ = true;
    int64_t direct_at_ = -1;       // last said; -1: at once
    int no_direct_ = 0;            // how often it is still to be said that he does not
    std::vector<uint8_t> announcement_;
    uint16_t announcement_port_ = 0;
    uint32_t announcement_number_ = 0;
    int64_t announced_at_ = -1;    // last sent; -1: at once
    bool announced_ = true;        // the server has the newest
};

}  // namespace net
