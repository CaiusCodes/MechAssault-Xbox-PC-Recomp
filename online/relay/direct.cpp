// Direct play between two players (direct.h).
#include "direct.h"

#include <algorithm>
#include <cstring>

namespace net {
namespace {

constexpr int64_t kTryFor = 3000, kTryEvery = 150;  // how long a try lasts, and how often it asks
constexpr int64_t kTryAgain = 30000;                // from one try to the next
constexpr int64_t kAskEvery = 250, kQuiet = 2000;   // an open way: asked again, and given up
constexpr uint8_t kLockedMessage = 2;               // secret.h: the only kind of a message that goes this way
constexpr uint8_t k4[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};

// one that a single computer can have
bool Usable(const Address& a) {
    if (!a.port) return false;
    if (std::memcmp(a.ip.data(), k4, sizeof(k4)) == 0) return a.ip[12] != 0 && a.ip[12] < 224;
    return a.ip[0] != 0xFF && a.ip != std::array<uint8_t, 16>{};
}

}  // namespace

bool Direct::IsOpen(const Peer& p, int64_t now) const { return p.answered >= 0 && now - p.answered < kQuiet; }

int Direct::Open(int64_t now) const {
    return int(std::count_if(peers_.begin(), peers_.end(), [&](const Peer& p) { return IsOpen(p, now); }));
}

void Direct::Meet(const Client::Meeting& m, int64_t now) {
    const auto old = std::find_if(peers_.begin(), peers_.end(), [&](const Peer& p) { return p.seat == m.seat; });
    if (old != peers_.end()) {
        if (m.token && old->token == m.token && old->told == m.at && old->standin == m.standin) return;  // said again
        peers_.erase(old);
    }
    if (!m.token || !Usable(m.at) || peers_.size() >= size_t(kMaxSeats)) return;
    Peer p;
    p.seat = m.seat;
    p.standin = m.standin;
    p.told = p.at = m.at;
    p.token = m.token;
    p.tries = now;
    peers_.push_back(p);
}

void Direct::Reach(const Peer& p, const Address& to, bool answer) {
    Writer w(kReach);
    w.U64(p.token);
    w.U8(answer);
    send_(to, w.data(), w.size());
}

bool Direct::Play(int seat, const uint8_t* data, size_t size, int64_t now) {
    if (!size || data[0] != kLockedMessage) return false;
    for (const Peer& p : peers_) {
        if (p.seat != seat || !IsOpen(p, now)) continue;
        Writer w(kDirectPlay);
        w.U64(p.token);
        w.Bytes(data, size);
        if (!w.ok()) return false;
        send_(p.at, w.data(), w.size());
        return true;
    }
    return false;
}

void Direct::Tick(const std::vector<Client::Seat>& players, int64_t now) {
    peers_.erase(std::remove_if(peers_.begin(), peers_.end(), [&](const Peer& p) {
        return std::none_of(players.begin(), players.end(),
                            [&](const Client::Seat& s) { return s.seat == p.seat && s.standin == p.standin; });
    }), peers_.end());
    for (Peer& p : peers_) {
        if (p.answered >= 0 && !IsOpen(p, now)) p.answered = -1, p.tries = now;  // the other side noticed it now too
        const bool open = p.answered >= 0;
        if (!open && now - p.tries >= kTryAgain) p.tries = now;
        if (!open && now - p.tries >= kTryFor) continue;
        if (p.asked >= 0 && now - p.asked < (open ? kAskEvery : kTryEvery)) continue;
        p.asked = now;
        Reach(p, p.at, false);
        if (!open && !(p.at == p.told)) Reach(p, p.told, false);
    }
}

void Direct::Receive(const Address& from, const uint8_t* data, size_t size, int64_t now) {
    uint8_t version = 0;
    const uint8_t kind = KindOf(data, size, version);
    if ((kind != kReach && kind != kDirectPlay) || version != kVersion) return;
    Reader r(data + kHead, size - kHead);
    const uint64_t token = r.U64();
    if (!r.ok() || !token) return;
    for (Peer& p : peers_) {
        if (p.token != token || p.told.ip != from.ip) continue;
        if (kind == kDirectPlay) {
            if (r.left() && r.left() <= kMaxPayload && *r.at() == kLockedMessage) data_(p.seat, p.standin, r.at(), r.left());
            return;  // data_ may have changed the list
        }
        const uint8_t answer = r.U8();
        if (!r.ok() || answer > 1) return;
        if (answer) {
            p.at = from;
            p.answered = now;
            return;
        }
        Reach(p, from, true);
        if (IsOpen(p, now)) return;
        p.at = from;
        if (now - p.tries >= kTryFor) p.tries = now, p.asked = -1;  // his try, and ours was over
        return;
    }
}

}  // namespace net
