// A player's side of the relay (client.h, net/README.md).
#include "client.h"

#include <algorithm>

namespace net {
namespace {

constexpr int64_t kNoAnswer = 8000;      // the server not answering by then: unreachable
constexpr int64_t kCookieGood = 25000;   // it lasts 32 seconds at least
constexpr int64_t kFirstWait = 400, kLongestWait = 2000;  // a request again after 0.4, 0.8, 1.6, 2, 2... seconds
constexpr int64_t kStoodStill = 3000;    // no Tick for so long: nobody asked and nobody listened meanwhile

}  // namespace

Client::Client(const Identity& identity, Send send, Data data, Random random)
    : id_(identity), send_(std::move(send)), data_(std::move(data)), random_(random) {}

void Client::Out(const Writer& w) {
    if (w.ok()) send_(w.data(), w.size());
}

void Client::Ask(Asked& a, uint8_t kind) {
    a = Asked{};
    a.kind = kind;
    random_(&a.number, sizeof(a.number));
    a.first = a.last = -1;
}

void Client::Greet() { greet_ = true; }

void Client::NotFound(Reason reason) {
    look_asked_ = Asked{};
    match_ = Match{};
    look_ = Look::No;
    look_reason_ = reason;
}

void Client::LookUp(const std::string& code) {
    if (!code.empty() && code == look_code_ && look_ == Look::Found) return Ask(look_asked_, kLookUp);
    look_code_ = code;
    if (code.size() != kCodeLength || !ValidCode(code.c_str())) {
        NotFound(code.empty() ? Reason::None : Reason::NoRoom);
        if (code.empty()) look_ = Look::None;
        return;
    }
    match_ = Match{};
    look_reason_ = Reason::None;
    look_ = Look::Waiting;
    Ask(look_asked_, kLookUp);
}

void Client::Host(int seats, const std::string& wanted, uint64_t proof) {
    Leave();
    seats_ = std::clamp(seats, 2, kMaxSeats);
    wanted_ = wanted.size() == kCodeLength && ValidCode(wanted.c_str()) ? wanted : "";
    shown_ = wanted_.empty() ? 0 : proof;
    code_.clear();
    proof_ = 0;
    place_ = Place::Asking;
    place_reason_ = Reason::None;
    takes_players_ = true;
    Ask(place_asked_, kHost);
}

void Client::Join(const std::string& code) {
    Leave();
    code_ = code;
    if (code.size() != kCodeLength || !ValidCode(code.c_str())) return End(Reason::NoRoom);
    place_ = Place::Asking;
    place_reason_ = Reason::None;
    Ask(place_asked_, kJoin);
}

void Client::Leave() {
    if (pass_) {  // the server's answer is not waited for: three times is enough on any network one can play on
        Writer w(kLeave);
        w.U64(pass_);
        for (int i = 0; i < 3; i++) Out(w);
    }
    End(Reason::None);
    place_ = Place::None;
}

void Client::End(Reason reason) {
    place_ = Place::Over;
    place_reason_ = reason;
    place_asked_ = Asked{};
    pass_ = 0;
    list_ = 0;
    seat_ = 0;
    players_.clear();
    life_at_ = -1;
    round_trip_ = -1;
    announcement_.clear();
    announced_ = true;
    proved_at_ = -1;
    removing_.clear();
    direct_at_ = -1;
    no_direct_ = 0;
}

void Client::Away(bool yes) {
    if (away_ == yes) return;
    away_ = yes;
    life_at_ = -1;
}

void Client::Direct(bool on) {
    if (direct_ == on) return;
    direct_ = on;
    direct_at_ = -1;
    no_direct_ = on || place_ != Place::In ? 0 : 3;  // no answer tells whether it came; a new seat begins without it anyway
}

void Client::Announce(uint16_t port, const uint8_t* data, size_t size) {
    if (place_ != Place::In || seat_ != 0 || size > kMaxAnnouncement) return;
    if (port == announcement_port_ && announcement_.size() == size && std::equal(announcement_.begin(), announcement_.end(), data))
        return;
    announcement_port_ = port;
    announcement_.assign(data, data + size);
    announcement_number_++;
    announced_ = false;
    announced_at_ = -1;
}

void Client::Remove(uint32_t standin) {
    if (place_ != Place::In || seat_ != 0 || SeatOf(standin) < 1) return;
    if (std::find(removing_.begin(), removing_.end(), standin) == removing_.end()) removing_.push_back(standin);
    removed_at_ = -1;
}

bool Client::Play(int seat, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size) {
    if (place_ != Place::In || !size || size > kMaxPayload) return false;
    Writer w(kToPlayer);
    w.U64(pass_);
    w.U8(uint8_t(seat));
    w.U16(from_port);
    w.U16(to_port);
    w.Bytes(data, size);
    Out(w);
    return true;
}

int Client::SeatOf(uint32_t standin) const {
    for (const Seat& s : players_)
        if (s.standin == standin) return s.seat;
    return -1;
}

// ---- what is sent ---------------------------------------------------------------------------------------------------

void Client::SendHello() {
    Writer w(kHello);
    w.Bytes(number_, sizeof(number_));
    w.U32(id_.build);
    w.FillTo(kHelloSize);
    Out(w);
}

void Client::SendRequest(const Asked& a) {
    Writer w{Kind(a.kind)};
    w.U64(cookie_);
    w.U32(a.number);
    for (const uint32_t part : {id_.version.game, id_.version.network, id_.version.packs, id_.version.spare}) w.U32(part);
    w.U32(id_.build);
    if (a.kind == kLookUp) {
        w.Bytes(look_code_.data(), kCodeLength);
    } else {
        w.Bytes(id_.key.data(), id_.key.size());
        w.U32(id_.standin);
        if (a.kind == kHost) {
            char wanted[kCodeLength]{};
            std::copy(wanted_.begin(), wanted_.end(), wanted);
            w.U8(uint8_t(seats_));
            w.Bytes(wanted, kCodeLength);
            w.U64(shown_);
        } else {
            w.Bytes(code_.data(), kCodeLength);
        }
    }
    Out(w);
}

void Client::SendLife(int64_t now) {
    Writer w(kLife);
    w.U64(pass_);
    w.U32(uint32_t(now));
    w.U16(list_);
    w.U8(uint8_t((takes_players_ ? kTakesPlayers : 0) | (away_ ? kAway : 0)));
    w.U64(cookie_);  // looked at only when it comes from a new address
    Out(w);
    life_at_ = now;
}

void Client::SendAnnouncement() {
    Writer w(kAnnounce);
    w.U64(pass_);
    w.U32(announcement_number_);
    w.U16(announcement_port_);
    w.U16(uint16_t(announcement_.size()));
    w.Bytes(announcement_.data(), announcement_.size());
    Out(w);
}

bool Client::Due(Asked& a, int64_t now) {
    if (!a.kind) return false;
    if (a.first < 0) {
        a.first = a.last = now;
        a.wait = kFirstWait;
        return true;
    }
    if (now - a.last < a.wait) return false;
    a.last = now;
    a.wait = std::min(a.wait * 2, kLongestWait);
    return true;
}

void Client::Tick(int64_t now) {
    // the whole app stood still, or online play was not chosen for a while: what waits for an answer waits anew
    if (ticked_ >= 0 && now - ticked_ > kStoodStill) {
        hello_first_ = -1;
        for (Asked* a : {&look_asked_, &place_asked_}) a->first = -1;
    }
    ticked_ = now;
    const bool asks = look_asked_.kind || place_asked_.kind;
    const bool cookie = cookie_at_ >= 0 && now - cookie_at_ < kCookieGood;
    if ((asks && !cookie) || greet_) {
        if (hello_first_ < 0) {
            hello_first_ = now;
            hello_last_ = -1;
            random_(number_, sizeof(number_));
        }
        if (now - hello_first_ > kNoAnswer) {
            service_ = Service::Unreachable;
            greet_ = false;
            hello_first_ = -1;
            if (look_asked_.kind) NotFound(Reason::Unreachable);
            if (place_asked_.kind) End(Reason::Unreachable);
        } else if (hello_last_ < 0 || now - hello_last_ >= 500) {
            hello_last_ = now;
            SendHello();
        }
    } else {
        for (Asked* a : {&look_asked_, &place_asked_}) {
            if (!Due(*a, now)) continue;
            if (now - a->first > kNoAnswer) {
                service_ = Service::Unreachable;
                if (a == &look_asked_) NotFound(Reason::Unreachable);
                else End(Reason::Unreachable);
                continue;
            }
            SendRequest(*a);
        }
    }
    if (place_ != Place::In) return;
    if (now - heard_ > kSilentFor) return End(Reason::Silent);
    if (life_at_ < 0 || now - life_at_ >= kLifeEvery) SendLife(now);
    if (direct_ ? may_meet_ && list_ && (direct_at_ < 0 || now - direct_at_ >= kLifeEvery) : no_direct_ && (direct_at_ < 0 || now - direct_at_ >= 500)) {
        direct_at_ = now;
        if (!direct_) no_direct_--;
        Writer w(kDirect);
        w.U64(pass_);
        w.U8(direct_);
        w.U16(list_);
        Out(w);
    }
    if (!announced_ && (announced_at_ < 0 || now - announced_at_ >= 1000)) {
        announced_at_ = now;
        SendAnnouncement();
    }
    removing_.erase(std::remove_if(removing_.begin(), removing_.end(), [&](uint32_t s) { return SeatOf(s) < 1; }), removing_.end());
    if (!removing_.empty() && (removed_at_ < 0 || now - removed_at_ >= 500)) {
        removed_at_ = now;
        for (const uint32_t s : removing_) {
            Writer w(kRemove);
            w.U64(pass_);
            w.U8(uint8_t(SeatOf(s)));
            w.U32(s);
            Out(w);
        }
    }
}

// ---- what arrives ---------------------------------------------------------------------------------------------------

void Client::TakeInfo(Reader r, uint8_t version, int64_t now) {
    uint8_t number[8];
    r.Bytes(number, sizeof(number));
    const uint64_t cookie = r.U64();
    const State state = State(r.U8());
    r.U32();
    r.U8();
    const size_t size = r.U8();
    if (!r.ok() || hello_first_ < 0 || std::memcmp(number, number_, sizeof(number)) != 0) return;
    notice_.clear();
    if (size <= kMaxNotice && size <= r.left())
        for (size_t i = 0; i < size; i++) {
            const char c = char(r.U8());
            if (c >= 0x20 && c <= 0x7E) notice_ += c;
        }
    greet_ = false;
    hello_first_ = -1;
    cookie_ = cookie;
    cookie_at_ = now;
    service_ = version != kVersion || state == State::Update ? Service::Update
               : state == State::Paused ? Service::Paused : Service::Ready;
    if (service_ != Service::Update) return;
    if (look_asked_.kind) NotFound(Reason::Update);
    if (place_asked_.kind) End(Reason::Update);
}

void Client::TakeRefused(uint32_t number, Reason reason, Reader r) {
    const bool look = look_asked_.kind && number == look_asked_.number;
    if (!look && !(place_asked_.kind && number == place_asked_.number)) return;
    if (reason == Reason::StaleCookie) {  // a new one, then the same request again
        cookie_at_ = -1;
        (look ? look_asked_ : place_asked_).last = -kLongestWait;
        return;
    }
    if (reason == Reason::Paused) service_ = Service::Paused;
    if (reason == Reason::Update) service_ = Service::Update;
    if (reason == Reason::Version) {
        Version v;
        for (uint32_t* part : {&v.game, &v.network, &v.packs, &v.spare}) *part = r.U32();
        theirs_ = r.ok() ? v : Version{};
    }
    if (look) NotFound(reason);
    else End(reason);
}

void Client::TakeList(Reader r, int64_t now) {
    const uint32_t clock = r.U32();
    const uint16_t number = r.U16();
    const int count = r.U8();
    if (!r.ok()) return;
    if (clock) {
        const uint32_t took = uint32_t(now) - clock;
        if (took < uint32_t(kSilentFor)) round_trip_ = int64_t(took);
    }
    // an older list that comes late is passed over (the numbers go round after 65,535)
    if (count == kListKnown || (list_ && int16_t(number - list_) <= 0)) return;
    std::vector<Seat> players;
    for (int i = 0; i < count && i < kMaxSeats; i++) {
        Seat s;
        s.seat = r.U8();
        s.standin = r.U32();
        if (!r.ok() || s.seat >= kMaxSeats) return;
        players.push_back(s);
    }
    list_ = number;
    lists_++;
    direct_at_ = -1;  // a yes is for those on the list
    players_ = std::move(players);
}

void Client::Receive(const uint8_t* data, size_t size, int64_t now) {
    uint8_t version = 0;
    const uint8_t kind = KindOf(data, size, version);
    Reader r(data + (kind ? kHead : 0), kind ? size - kHead : 0);
    if (kind == kInfo) return TakeInfo(r, version, now);
    if (!kind || version != kVersion) return;
    if (kind == kFound || kind == kSeat || kind == kRefused) {
        const uint32_t number = r.U32();
        if (kind == kRefused) {
            const Reason reason = Reason(r.U8());
            if (r.ok()) TakeRefused(number, reason, r);
        } else if (kind == kFound && look_asked_.kind && number == look_asked_.number) {
            Match m;
            char code[kCodeLength];
            r.Bytes(code, sizeof(code));
            m.code.assign(code, sizeof(code));
            m.standin = r.U32();
            m.port = r.U16();
            const size_t length = r.U16();
            // more behind it is a later server's, and passed over
            if (!r.ok() || length > r.left() || length > kMaxAnnouncement || m.code != look_code_) return;
            m.announcement.assign(r.at(), r.at() + length);
            look_asked_ = Asked{};
            look_ = length ? Look::Found : Look::NotReady;
            match_ = std::move(m);
        } else if (kind == kSeat && place_asked_.kind && number == place_asked_.number) {
            const uint64_t pass = r.U64();
            const uint8_t seat = r.U8(), seats = r.U8();
            char code[kCodeLength];
            r.Bytes(code, sizeof(code));
            const uint64_t proof = r.U64();
            if (!r.ok() || !pass || seat >= kMaxSeats || seats > kMaxSeats || !ValidCode(code)) return;
            pass_ = pass;
            proof_ = proof;
            seat_ = seat;
            seats_ = seats;
            code_.assign(code, sizeof(code));
            list_ = 0;
            players_.clear();
            place_asked_ = Asked{};
            place_ = Place::In;
            heard_ = now;
            life_at_ = -1;
            announcement_.clear();
            announced_ = true;
        }
        return;
    }
    const uint64_t pass = r.U64();
    if (!r.ok() || !pass || pass != pass_) return;
    heard_ = now;
    if (kind == kLifeBack) {
        TakeList(r, now);
    } else if (kind == kProve) {  // this device has a new address: the sign of life again, with the cookie for it
        const uint64_t cookie = r.U64();
        if (!r.ok() || (proved_at_ >= 0 && now - proved_at_ < 200)) return;
        proved_at_ = now;
        cookie_ = cookie;
        cookie_at_ = now;
        SendLife(now);
    } else if (kind == kAnnounced) {
        if (r.U32() == announcement_number_ && r.ok()) announced_ = true;
    } else if (kind == kDirectPeer) {
        Meeting m;
        m.seat = r.U8();
        m.standin = r.U32();
        r.Bytes(m.at.ip.data(), m.at.ip.size());
        m.at.port = r.U16();
        m.token = r.U64();
        if (!r.ok() || m.seat >= kMaxSeats || m.seat == seat_ || !meet_) return;
        if (m.at == Address{}) m.token = 0;
        if (!m.token || direct_) meet_(m);
    } else if (kind == kClosed) {
        const Reason reason = Reason(r.U8());
        if (r.ok()) End(reason);
    } else if (kind == kFromPlayer) {
        const int seat = r.U8();
        const uint16_t from_port = r.U16(), to_port = r.U16();
        if (!r.ok() || !r.left() || r.left() > kMaxPayload) return;
        for (const Seat& s : players_)
            if (s.seat == seat) return data_(seat, s.standin, from_port, to_port, r.at(), r.left());
        if (now - life_at_ > 250) life_at_ = -1;  // somebody new, and the list that names him got lost: asked for now
    }
}

}  // namespace net
