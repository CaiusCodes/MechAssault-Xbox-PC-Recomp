// The relay server's rules (relay.h, net/README.md).
#include "relay.h"

#include <algorithm>

#include "siphash.h"

namespace net {
namespace {

// a cookie is good for the rest of its 32 seconds and the 32 after
constexpr int64_t kCookieEpoch = 32000;
// a closed room's code waits this long for its host: he may be writing to his friends, with the game behind another app
constexpr int64_t kKeepCode = 60 * 60 * 1000;
// What the server sends on for one player, counted once for each receiver: otherwise one message to all others would cost
// him one and this machine's line seven. The busiest a match gets is a state to each of seven others 20 to 30 times a second,
// 210 messages and 24 KB with our own bytes; more than twice that, and two seconds of it at once after a pause.
constexpr size_t kMostOut = 64;          // devices a host has sent out of one room
constexpr double kMessagesASecond = 1000, kBytesASecond = 64 * 1024, kBurst = 2;
// What one home may ask at once, in seconds of its allowance (requests_a_home). A player's app looks a code up again every
// 3 seconds while the host is not ready, and every 15 seconds while it searches; many players can share one address.
constexpr double kRequestBurst = 20;
// Codes that do not exist: ten at once, then one every 6 seconds. Of 700 million codes a guesser with one address tries
// 14,400 a day.
constexpr double kMissesASecond = 1.0 / 6, kMissBurst = 10;
// Not in the first minute after a start: then the players of every match under way ask for codes that are unknown until their
// hosts have asked for them, and seven of them in one home are no guessers. The limit for all questions still holds
constexpr int64_t kComeBack = 60 * 1000;
// Such a host says at once that his match is under way. Whoever was in it is not known here, and takes his seat again within the ten seconds
// after which the others' games would give him up. A newcomer looks the code up first, and hears there that he is late
constexpr int64_t kBackWithin = 15 * 1000;
constexpr size_t kMaxHomes = 4096;
// Answers a second to addresses that have proved nothing. No answer is longer than its question; this only keeps a flood of
// questions from taking the server's whole time. Unknown passes have their own share: they are the shortest messages, and
// must not use up what new players need.
constexpr double kAnswersASecond = 5000, kUnknownASecond = 1000;

void Fill(double& have, double rate, double most, int64_t since, int64_t now) {
    if (now > since) have = std::min(most, have + rate * double(now - since) / 1000.0);
}

}  // namespace

size_t Relay::HomeHash::operator()(const Home& h) const { return size_t(SipHash(key, h.data(), h.size())); }

Relay::Relay(const RelaySettings& settings, Random random, Send send, void* user)
    : settings_(settings), random_(random), send_(send), user_(user), tries_(64, HomeHash{key_}) {
    random_(key_, sizeof(key_));
    if (settings_.secret == std::array<uint8_t, 16>{}) random_(settings_.secret.data(), settings_.secret.size());
    settings_.rooms = std::clamp(settings_.rooms, 1, 8192);  // a pass has 13 bits for the room
    if (!std::strchr(kCodeLetters, settings_.letter) || !settings_.letter) settings_.letter = 'A';
    settings_.notice.resize(std::min(settings_.notice.size(), kMaxNotice));
    rooms_.resize(size_t(settings_.rooms));
}

void Relay::Change(const RelaySettings& settings) {
    settings_.paused = settings.paused;
    settings_.oldest_build = settings.oldest_build;
    settings_.notice = settings.notice.substr(0, kMaxNotice);
}

int Relay::OpenRooms() const {
    int n = 0;
    for (const Room& r : rooms_) n += r.state == Room::Open;
    return n;
}

int Relay::Players() const {
    int n = 0;
    for (const Room& r : rooms_)
        if (r.state == Room::Open)
            for (const Player& p : r.players) n += p.pass != 0;
    return n;
}

int Relay::PlayersOf(const Home& home, const Player* but) const {
    int n = 0;
    for (const Room& r : rooms_)
        if (r.state == Room::Open)
            for (const Player& p : r.players) n += p.pass && &p != but && p.home == home;
    return n;
}

bool Relay::Allowance::Take(double a_second, int64_t now) {
    Fill(have, a_second, a_second, filled, now);
    filled = now;
    if (have < 1) return false;
    have -= 1;
    return true;
}

// ---- what leaves ----------------------------------------------------------------------------------------------------

void Relay::Out(const Address& to, const Writer& w) {
    if (!w.ok()) return;  // none of ours is too long; a mistake here must not send half a message
    counts_.out++;
    counts_.out_bytes += w.size();
    send_(user_, to, w.data(), w.size());
}

void Relay::Refuse(const Address& to, uint32_t request, Reason reason, const Room* room) {
    counts_.refused += reason != Reason::StaleCookie;
    Writer w(kRefused);
    w.U32(request);
    w.U8(uint8_t(reason));
    if (room) w.Bytes(room->version.data(), room->version.size());  // what the host has: the app can say what differs
    Out(to, w);
}

void Relay::Close(const Address& to, uint64_t pass, Reason reason) {
    Writer w(kClosed);
    w.U64(pass);
    w.U8(uint8_t(reason));
    Out(to, w);
}

void Relay::SendSeat(const Room& room, int seat) {
    const Player& p = room.players[size_t(seat)];
    Writer w(kSeat);
    w.U32(p.request);
    w.U64(p.pass);
    w.U8(uint8_t(seat));
    w.U8(uint8_t(room.seats));
    w.Bytes(room.code, kCodeLength);
    w.U64(seat == 0 ? Proof(room.code, room.owner) : 0);
    Out(p.at, w);
}

void Relay::SendLife(const Room& room, int seat, uint32_t clock, bool list) {
    const Player& p = room.players[size_t(seat)];
    Writer w(kLifeBack);
    w.U64(p.pass);
    w.U32(clock);
    w.U16(room.list);
    if (!list) {
        w.U8(kListKnown);
    } else {
        int n = 0;
        for (const Player& q : room.players) n += q.pass != 0;
        w.U8(uint8_t(n));
        for (int i = 0; i < kMaxSeats; i++)
            if (room.players[size_t(i)].pass) {
                w.U8(uint8_t(i));
                w.U32(room.players[size_t(i)].standin);
            }
    }
    Out(p.at, w);
}

// ---- addresses that have proved nothing -----------------------------------------------------------------------------

uint64_t Relay::Cookie(const Address& a, int64_t epoch) const {
    uint8_t in[16 + 2 + 8];
    std::memcpy(in, a.ip.data(), 16);
    in[16] = uint8_t(a.port >> 8);
    in[17] = uint8_t(a.port);
    for (int i = 0; i < 8; i++) in[18 + i] = uint8_t(uint64_t(epoch) >> (8 * i));
    return SipHash(key_, in, sizeof(in));
}

bool Relay::CookieOk(const Address& a, uint64_t cookie, int64_t now) const {
    const int64_t epoch = now / kCookieEpoch;
    return cookie == Cookie(a, epoch) || (epoch > 0 && cookie == Cookie(a, epoch - 1));
}

void Relay::Hello(const Address& from, Reader r, size_t size, uint8_t version, int64_t now) {
    uint8_t number[8];
    r.Bytes(number, sizeof(number));
    const uint32_t build = r.U32();
    if (!r.ok() || size < kHelloSize) {
        counts_.junk++;
        return;
    }
    Writer w(kInfo);
    w.Bytes(number, sizeof(number));
    w.U64(Cookie(from, now / kCookieEpoch));
    w.U8(uint8_t(version != kVersion || build < settings_.oldest_build ? State::Update
                 : settings_.paused ? State::Paused : State::On));
    w.U32(settings_.oldest_build);
    w.U8(uint8_t(settings_.letter));
    w.U8(uint8_t(settings_.notice.size()));
    w.Bytes(settings_.notice.data(), settings_.notice.size());
    Out(from, w);
}

void Relay::Receive(const Address& from, uint8_t* data, size_t size, int64_t now) {
    counts_.in++;
    counts_.in_bytes += size;
    now = last_ = std::max(now, last_);  // a clock that goes back must not give anybody more time
    if (started_ < 0) started_ = now;
    uint8_t version = 0;
    const uint8_t kind = KindOf(data, size, version);
    if (kind == kHello) {
        // the one message that a newer or an older app also gets an answer to: that it has to update
        if (answers_.Take(kAnswersASecond, now)) Hello(from, Reader(data + kHead, size - kHead), size, version, now);
        return;
    }
    if (!kind || version != kVersion) {
        counts_.junk++;
        return;
    }
    if (kind >= kLookUp && kind <= kJoin) Request(from, kind, Reader(data + kHead, size - kHead), now);
    else if ((kind >= kToPlayer && kind <= kDirect) || kind == kRemove) Play(from, data, size, now);
    else counts_.junk++;
}

// ---- requests: the address is proved by its cookie --------------------------------------------------------------------

Relay::Home Relay::HomeOf(const Address& a) {
    static constexpr uint8_t k4[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    Home h = a.ip;
    // IPv6: the /48. Anybody can have one for nothing, and 65,536 of the usual /64 in it, each a home of its own if we let it
    if (std::memcmp(h.data(), k4, sizeof(k4)) != 0) std::fill(h.begin() + 6, h.end(), uint8_t(0));
    return h;
}

Relay::Tries& Relay::TriesOf(const Address& a, int64_t now) {
    const Home home = HomeOf(a);
    const double rate = settings_.requests_a_home;
    auto it = tries_.find(home);
    if (it == tries_.end()) {
        if (tries_.size() >= kMaxHomes) tries_.erase(tries_.begin());
        it = tries_.emplace(home, Tries{rate * kRequestBurst, kMissBurst, now}).first;
    }
    Tries& t = it->second;
    Fill(t.requests, rate, rate * kRequestBurst, t.filled, now);
    Fill(t.misses, kMissesASecond, kMissBurst, t.filled, now);
    t.filled = now;
    return t;
}

void Relay::Request(const Address& from, uint8_t kind, Reader r, int64_t now) {
    const uint64_t cookie = r.U64();
    const uint32_t request = r.U32();
    std::array<uint8_t, 16> version;
    r.Bytes(version.data(), version.size());
    const uint32_t build = r.U32();
    if (!r.ok()) {
        counts_.junk++;
        return;
    }
    if (!CookieOk(from, cookie, now)) {  // shorter than the request, and under the same limit as the hellos
        if (answers_.Take(kAnswersASecond, now)) Refuse(from, request, Reason::StaleCookie);
        return;
    }
    Tries& tries = TriesOf(from, now);
    if (tries.requests < 1) {
        Refuse(from, request, Reason::Limit);
        return;
    }
    tries.requests -= 1;
    if (build < settings_.oldest_build) {
        Refuse(from, request, Reason::Update);
        return;
    }
    if (kind == kLookUp) {
        char code[kCodeLength];
        r.Bytes(code, sizeof(code));
        if (!r.ok()) counts_.junk++;
        else LookUp(from, request, version, code, tries, now);
    } else if (kind == kHost) {
        Host(from, request, version, r, now);
    } else {
        Join(from, request, version, r, tries, now);
    }
}

bool Relay::MayMiss(const Tries& tries, int64_t now) const { return tries.misses >= 1 || now - started_ < kComeBack; }

void Relay::Missed(Tries& tries, int64_t now) const {
    if (now - started_ >= kComeBack) tries.misses -= 1;
}

// What a host is given with his code, and shows when he asks for that code again after this server was started anew. Knowing the
// code is not enough: everybody he invited does. Never 0
uint64_t Relay::Proof(const char* code, const std::array<uint8_t, 16>& key) const {
    uint8_t what[kCodeLength + 16];
    std::memcpy(what, code, kCodeLength);
    std::memcpy(what + kCodeLength, key.data(), key.size());
    const uint64_t proof = SipHash(settings_.secret.data(), what, sizeof(what));
    return proof ? proof : 1;
}

Relay::Room* Relay::Find(const char* code) {
    if (!ValidCode(code)) return nullptr;
    for (Room& r : rooms_)
        if (r.state != Room::Free && std::memcmp(r.code, code, kCodeLength) == 0) return &r;
    return nullptr;
}

void Relay::LookUp(const Address& from, uint32_t request, const std::array<uint8_t, 16>& version, const char* code,
                   Tries& tries, int64_t now) {
    if (settings_.paused) return Refuse(from, request, Reason::Paused);
    if (!MayMiss(tries, now)) return Refuse(from, request, Reason::Limit);  // before the look: a guesser learns nothing more
    const Room* room = Find(code);
    if (!room) {
        Missed(tries, now);
        return Refuse(from, request, Reason::NoRoom);
    }
    if (room->state == Room::Kept && !room->away) return Refuse(from, request, Reason::Closed);
    if (room->version != version) return Refuse(from, request, Reason::Version, room);
    if (room->away) return Refuse(from, request, Reason::Away);
    if (!room->takes_players) return Refuse(from, request, Reason::Started);
    int taken = 0;
    for (const Player& p : room->players) taken += p.pass != 0;
    if (taken >= room->seats) return Refuse(from, request, Reason::Full);
    Writer w(kFound);
    w.U32(request);
    w.Bytes(room->code, kCodeLength);
    w.U32(room->players[0].standin);
    w.U16(room->port);
    w.U16(room->announcement_size);
    w.Bytes(room->announcement.data(), room->announcement_size);
    Out(from, w);
}

void Relay::NewCode(char* code) {
    do {
        uint8_t chance[32];
        random_(chance, sizeof(chance));
        size_t n = 0;
        code[n++] = settings_.letter;
        for (uint8_t c : chance)  // 240 is the last multiple of 30: no letter comes more often than another
            if (c < 240 && n < kCodeLength) code[n++] = kCodeLetters[c % kCodeLetterCount];
        if (n < kCodeLength) code[0] = 0;  // 27 of 32 over 239: again
    } while (!code[0] || Find(code));
}

void Relay::Sit(Room& room, int seat, const Address& from, const std::array<uint8_t, 16>& key, uint32_t request,
                uint32_t standin, int64_t now) {
    Part(room, seat);  // the same device's old seat, perhaps: its address is another one now
    Player& p = room.players[size_t(seat)];
    uint64_t chance = 0;
    while (!(chance & 0xFFFFFFFFFFFFull)) random_(&chance, sizeof(chance));
    p = Player{};
    const uint64_t place = uint64_t(&room - rooms_.data()) << 3 | uint64_t(seat);
    p.pass = place << 48 | (chance & 0xFFFFFFFFFFFFull);
    p.at = from;
    p.home = HomeOf(from);
    p.key = key;
    p.request = request;
    p.standin = standin;
    p.heard = p.filled = now;
    p.messages = kMessagesASecond * kBurst;
    p.bytes = kBytesASecond * kBurst;
    counts_.players++;
}

void Relay::Host(const Address& from, uint32_t request, const std::array<uint8_t, 16>& version, Reader r, int64_t now) {
    std::array<uint8_t, 16> key;
    r.Bytes(key.data(), key.size());
    const uint32_t standin = r.U32();
    const int seats = r.U8();
    char wanted[kCodeLength];
    r.Bytes(wanted, sizeof(wanted));
    const uint64_t proof = r.U64();
    if (!r.ok() || !ValidStandIn(standin) || seats < 2 || seats > kMaxSeats) {
        counts_.junk++;
        return;
    }
    // his answer got lost, and he asks again with the same number: the same room
    for (Room& room : rooms_)
        if (room.state == Room::Open && room.owner == key && room.players[0].request == request &&
            room.players[0].at == from) {
            room.players[0].heard = now;
            return SendSeat(room, 0);
        }
    if (settings_.paused) return Refuse(from, request, Reason::Paused);
    // his device hosts one room: a game that restarted without a word leaves the old one
    for (Room& room : rooms_)
        if (room.state == Room::Open && room.owner == key) {
            Close(room.players[0].at, room.players[0].pass, Reason::Replaced);
            Shut(room, Reason::HostLeft, now);
        }
    const Home home = HomeOf(from);
    int rooms = 0;
    for (const Room& room : rooms_) rooms += room.state == Room::Open && room.players[0].home == home;
    if (rooms >= settings_.rooms_a_home || PlayersOf(home, nullptr) >= settings_.players_a_home)
        return Refuse(from, request, Reason::Limit);
    // the code he had, if he can prove that; else the last one his device had. A wish without a proof gets no other answer than none
    const bool his = wanted[0] == settings_.letter && ValidCode(wanted) && proof == Proof(wanted, key);
    Room* room = his ? Find(wanted) : nullptr;
    // a server that has not run for as long as it keeps a code does not know them all
    const bool before = his && !room && now - started_ < kKeepCode;
    if (room && (room->state != Room::Kept || room->owner != key)) room = nullptr;
    const bool named = room || before;
    for (Room& other : rooms_)
        if (!named && other.state == Room::Kept && other.owner == key && (!room || other.closed > room->closed)) room = &other;
    const bool same = room != nullptr;
    for (Room& other : rooms_)
        if (!room && other.state == Room::Free) room = &other;
    if (!room) {  // none free: the code that has been kept longest goes
        for (Room& other : rooms_)
            if (other.state == Room::Kept && (!room || other.closed < room->closed)) room = &other;
    }
    if (!room) return Refuse(from, request, Reason::Busy);
    char code[kCodeLength];
    if (same) std::memcpy(code, room->code, sizeof(code));
    else if (before) std::memcpy(code, wanted, sizeof(code));
    else NewCode(code);
    auto out = same ? std::move(room->out) : decltype(room->out){};
    *room = Room{};
    room->out = std::move(out);
    std::memcpy(room->code, code, sizeof(code));
    room->state = Room::Open;
    room->version = version;
    room->owner = key;
    room->seats = seats;
    if (before) room->back = now + kBackWithin;
    counts_.rooms++;
    Sit(*room, 0, from, key, request, standin, now);
    SendSeat(*room, 0);
    NewList(*room);
}

void Relay::Join(const Address& from, uint32_t request, const std::array<uint8_t, 16>& version, Reader r, Tries& tries,
                 int64_t now) {
    std::array<uint8_t, 16> key;
    r.Bytes(key.data(), key.size());
    const uint32_t standin = r.U32();
    char code[kCodeLength];
    r.Bytes(code, sizeof(code));
    if (!r.ok() || !ValidStandIn(standin)) {
        counts_.junk++;
        return;
    }
    if (!MayMiss(tries, now)) return Refuse(from, request, Reason::Limit);
    Room* room = Find(code);
    if (!room) {
        Missed(tries, now);
        return Refuse(from, request, Reason::NoRoom);
    }
    if (room->state == Room::Kept) return Refuse(from, request, room->away ? Reason::Away : Reason::Closed);
    if (room->version != version) return Refuse(from, request, Reason::Version, room);
    if (room->owner == key) return Refuse(from, request, Reason::Address);  // the host's own device
    if (std::find(room->out.begin(), room->out.end(), key) != room->out.end()) return Refuse(from, request, Reason::Removed);
    // the same device again, its game restarted or its connection lost: his seat, even in a match under way
    Player* old = nullptr;
    int seat = -1;
    for (int i = 1; i < kMaxSeats; i++) {
        Player& p = room->players[size_t(i)];
        if (!p.pass || p.key != key) continue;
        old = &p;
        seat = i;
    }
    if (old && old->request == request && old->at == from) {  // his answer got lost
        old->heard = now;
        return SendSeat(*room, seat);
    }
    if (!old && settings_.paused) return Refuse(from, request, Reason::Paused);
    if (!old && room->away) return Refuse(from, request, Reason::Away);
    if (!old && !room->takes_players && now >= room->back) return Refuse(from, request, Reason::Started);
    if (PlayersOf(HomeOf(from), old) >= settings_.players_a_home) return Refuse(from, request, Reason::Limit);
    int taken = 0;
    for (const Player& p : room->players) {
        if (!p.pass || &p == old) continue;
        taken++;
        if (p.standin == standin) return Refuse(from, request, Reason::Address);
    }
    if (taken >= room->seats) return Refuse(from, request, Reason::Full);
    for (int i = 1; seat < 0 && i < kMaxSeats; i++)
        if (!room->players[size_t(i)].pass) seat = i;
    if (seat < 0) return Refuse(from, request, Reason::Full);
    if (old) Close(old->at, old->pass, Reason::Replaced);
    Sit(*room, seat, from, key, request, standin, now);
    SendSeat(*room, seat);
    NewList(*room);
}

// ---- in a room ------------------------------------------------------------------------------------------------------

Relay::Seated Relay::Find(uint64_t pass) {
    Seated s;
    const size_t place = size_t(pass >> 48);
    if (place / kMaxSeats >= rooms_.size()) return s;
    Room& room = rooms_[place / kMaxSeats];
    Player& p = room.players[place % kMaxSeats];
    if (!pass || room.state != Room::Open || p.pass != pass) return s;
    s.room = &room;
    s.player = &p;
    s.seat = int(place % kMaxSeats);
    return s;
}

void Relay::Play(const Address& from, uint8_t* data, size_t size, int64_t now) {
    Reader r(data + kHead, size - kHead);
    const uint64_t pass = r.U64();
    if (!r.ok()) {
        counts_.junk++;
        return;
    }
    const Seated s = Find(pass);
    if (!s) {  // his room is gone or this server is new: he hears so, in fewer bytes than he sent
        counts_.strangers++;
        if (size >= kHead + kPass + 1 && unknown_.Take(kUnknownASecond, now)) Close(from, pass, Reason::Unknown);
        return;
    }
    Player& p = *s.player;
    int copies = 1;
    if ((data[3] == kToPlayer && r.left() && *r.at() == kAllSeats) || data[3] == kDirect) {  // both may go to all others
        copies = 0;
        for (const Player& q : s.room->players) copies += q.pass && &q != &p;
        copies = std::max(copies, 1);
    }
    Fill(p.messages, kMessagesASecond, kMessagesASecond * kBurst, p.filled, now);
    Fill(p.bytes, kBytesASecond, kBytesASecond * kBurst, p.filled, now);
    p.filled = now;
    if (p.messages < copies || p.bytes < double(size) * copies) {
        counts_.too_many++;
        return;
    }
    p.messages -= copies;
    p.bytes -= double(size) * copies;
    // only his proved address keeps his seat: else what is sent there could go on for ever with nobody there
    if (from == p.at) p.heard = now;
    switch (data[3]) {
    case kLife: return Life(from, s, r, now);
    case kAnnounce: return Announce(from, s, r);
    case kRemove: return Remove(s, r, now);
    case kDirect: return Direct(from, s, r);
    case kLeave:
        if (from == p.at) Close(from, pass, Reason::None);  // longer than the question: only where it is wanted
        return Stand(*s.room, s.seat, Reason::HostLeft, now);
    default: break;
    }
    // the game's own message: the kind, the pass and the seat are changed in place, the rest is as it came
    const int to = r.U8();
    r.U16();
    r.U16();
    if (!r.ok() || !r.left() || r.left() > kMaxPayload) {
        counts_.junk++;
        return;
    }
    counts_.longest = std::max<uint64_t>(counts_.longest, r.left());
    data[3] = kFromPlayer;
    data[kHead + kPass] = uint8_t(s.seat);
    for (int i = 0; i < kMaxSeats; i++) {
        const Player& q = s.room->players[size_t(i)];
        if (i == s.seat || !q.pass || (to != i && to != kAllSeats)) continue;
        for (int b = 0; b < 8; b++) data[kHead + b] = uint8_t(q.pass >> (56 - 8 * b));
        counts_.passed++;
        counts_.out++;
        counts_.out_bytes += size;
        send_(user_, q.at, data, size);
    }
}

void Relay::Life(const Address& from, Seated s, Reader r, int64_t now) {
    const uint32_t clock = r.U32();
    const uint16_t list = r.U16();
    const uint8_t flags = r.U8();
    const uint64_t cookie = r.U64();
    if (!r.ok()) {
        counts_.junk++;
        return;
    }
    const bool newer = !s.player->lives || int32_t(clock - s.player->clock) > 0;
    if (!(from == s.player->at)) {
        // Wi-Fi to mobile data, perhaps; or somebody who wants what the room says sent to an address that never asked for
        // it. So this address has to prove itself like any other, in fewer bytes than it sent
        if (!CookieOk(from, cookie, now)) {
            if (!answers_.Take(kAnswersASecond, now)) return;
            Writer w(kProve);
            w.U64(s.player->pass);
            w.U64(Cookie(from, now / kCookieEpoch));
            return Out(from, w);
        }
        if (!newer) return;  // sent earlier and come late: it does not bring the old address back
        s.player->at = from;
        s.player->heard = now;
        for (int i = 0; i < kMaxSeats; i++)  // those he plays directly with have to find him again
            if (s.room->tokens[size_t(std::min(i, s.seat))][size_t(std::max(i, s.seat))]) Meet(*s.room, i, s.seat);
    }
    if (newer) {
        s.player->lives = true;
        s.player->clock = clock;
        if (s.seat == 0) {
            s.room->takes_players = (flags & kTakesPlayers) != 0;
            s.room->away = (flags & kAway) != 0;
        }
    }
    SendLife(*s.room, s.seat, clock, list != s.room->list);
}

void Relay::Announce(const Address&, Seated s, Reader r) {
    const uint32_t number = r.U32();
    const uint16_t port = r.U16();
    const uint16_t size = r.U16();
    if (!r.ok() || !number || s.seat != 0 || size > kMaxAnnouncement || size > r.left()) {
        counts_.junk++;
        return;
    }
    if (!s.room->announcement_number || int32_t(number - s.room->announcement_number) > 0) {  // else an older one, late
        s.room->announcement_number = number;
        s.room->port = port;
        s.room->announcement_size = size;
        r.Bytes(s.room->announcement.data(), size);
    }
    Writer w(kAnnounced);
    w.U64(s.player->pass);
    w.U32(number);
    Out(s.player->at, w);
}

void Relay::Remove(Seated s, Reader r, int64_t now) {
    const int seat = r.U8();
    const uint32_t standin = r.U32();
    if (!r.ok() || s.seat != 0 || seat < 1 || seat >= kMaxSeats) {
        counts_.junk++;
        return;
    }
    Player& p = s.room->players[size_t(seat)];
    if (!p.pass || p.standin != standin) return SendLife(*s.room, 0, 0, true);  // gone already: the list says so
    if (s.room->out.size() >= kMostOut) s.room->out.erase(s.room->out.begin());
    s.room->out.push_back(p.key);
    Close(p.at, p.pass, Reason::Removed);
    Stand(*s.room, seat, Reason::Removed, now);
}

// ---- direct play: who may see whose address ---------------------------------------------------------------------------

// Nobody's address goes to anybody but a player of the same room who gives his own for it, and both have said so
void Relay::Direct(const Address& from, Seated s, Reader r) {
    const bool on = r.U8() != 0;
    const uint16_t list = r.U16();
    if (!r.ok()) {
        counts_.junk++;
        return;
    }
    if (on && list != s.room->list) return;  // somebody came whom he does not know of yet
    if (!(from == s.player->at)) return;  // not proved: the sign of life sees to that, and he says this again with the next
    s.player->direct = on;
    if (!on) return Part(*s.room, s.seat);
    for (int i = 0; i < kMaxSeats; i++) {
        const Player& q = s.room->players[size_t(i)];
        if (i == s.seat || !q.pass || !q.direct) continue;
        const uint64_t token = s.room->tokens[size_t(std::min(i, s.seat))][size_t(std::max(i, s.seat))];
        if (token) TellPeer(*s.room, s.seat, i, token);  // again each time: the first may have got lost
        else Meet(*s.room, i, s.seat);
    }
}

void Relay::TellPeer(const Room& room, int to, int about, uint64_t token) {
    const Player &p = room.players[size_t(to)], &q = room.players[size_t(about)];
    const Address at = token ? q.at : Address{};
    Writer w(kDirectPeer);
    w.U64(p.pass);
    w.U8(uint8_t(about));
    w.U32(q.standin);
    w.Bytes(at.ip.data(), at.ip.size());
    w.U16(at.port);
    w.U64(token);
    Out(p.at, w);
}

void Relay::Meet(Room& room, int a, int b) {
    uint64_t token = 0;
    while (!token) random_(&token, sizeof(token));
    room.tokens[size_t(std::min(a, b))][size_t(std::max(a, b))] = token;
    TellPeer(room, a, b, token);
    TellPeer(room, b, a, token);
}

void Relay::Part(Room& room, int seat) {
    for (int i = 0; i < kMaxSeats; i++) {
        uint64_t& token = room.tokens[size_t(std::min(i, seat))][size_t(std::max(i, seat))];
        if (!token) continue;
        token = 0;
        for (const int to : {i, seat})
            if (room.players[size_t(to)].pass) TellPeer(room, to, to == i ? seat : i, 0);
    }
}

void Relay::NewList(Room& room) {
    if (++room.list == 0) room.list = 1;  // 0 is what a player has who has none
    for (int i = 0; i < kMaxSeats; i++)
        if (room.players[size_t(i)].pass) {
            room.players[size_t(i)].direct = false;  // his yes was for the ones before; who has met already goes on
            SendLife(room, i, 0, true);
        }
}

void Relay::Stand(Room& room, int seat, Reason why, int64_t now) {
    if (seat == 0) return Shut(room, why, now);
    Part(room, seat);
    room.players[size_t(seat)] = Player{};
    NewList(room);
}

void Relay::Shut(Room& room, Reason why, int64_t now) {
    for (size_t i = 1; i < room.players.size(); i++)
        if (room.players[i].pass) Close(room.players[i].at, room.players[i].pass, why);
    Room rest;
    rest.state = Room::Kept;
    std::memcpy(rest.code, room.code, kCodeLength);
    rest.version = room.version;
    rest.owner = room.owner;
    rest.home = room.players[0].home;
    rest.away = why == Reason::Away;
    rest.closed = now;
    rest.out = std::move(room.out);
    room = rest;
    // one home keeps a few codes: its own oldest goes for a new one, never another's
    int kept = 0;
    Room* oldest = nullptr;
    for (Room& other : rooms_) {
        if (other.state != Room::Kept || other.home != rest.home) continue;
        kept++;
        if (!oldest || other.closed < oldest->closed) oldest = &other;
    }
    if (kept > settings_.rooms_a_home) *oldest = Room{};
}

void Relay::Tick(int64_t now) {
    now = last_ = std::max(now, last_);
    for (Room& room : rooms_) {
        if (room.state == Room::Kept && now - room.closed > kKeepCode) room = Room{};
        if (room.state != Room::Open) continue;
        if (now - room.players[0].heard > kSilentFor) {
            Close(room.players[0].at, room.players[0].pass, Reason::Silent);
            Shut(room, Reason::Away, now);
            continue;
        }
        for (int i = 1; i < kMaxSeats; i++) {
            Player& p = room.players[size_t(i)];
            if (!p.pass || now - p.heard <= kSilentFor) continue;
            Close(p.at, p.pass, Reason::Silent);
            Stand(room, i, Reason::Silent, now);
        }
    }
    for (auto it = tries_.begin(); it != tries_.end();)  // after two minutes all its tries are back anyway
        it = now - it->second.filled > 2 * 60 * 1000 ? tries_.erase(it) : std::next(it);
}

void Relay::Stop() {
    for (Room& room : rooms_) {
        if (room.state != Room::Open) continue;
        for (const Player& p : room.players)
            if (p.pass) Close(p.at, p.pass, Reason::Stopping);
        room = Room{};
    }
}

}  // namespace net
