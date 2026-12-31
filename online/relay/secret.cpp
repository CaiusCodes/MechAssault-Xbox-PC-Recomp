// The game's messages, locked between players (secret.h).
#include "secret.h"

#include <algorithm>
#include <cstring>

#include "monocypher/monocypher.h"

namespace net {
namespace {

constexpr uint8_t kKey = 1, kLocked = 2, kLayer = 1;
constexpr size_t kKeySize = 3 + 32 + 8, kFront = 1 + 8, kTag = 16, kInside = 1 + 2 + 2;
constexpr size_t kMostInOne = 1300;      // the game's bytes; more goes in two, so that no network has to cut a message up
constexpr int64_t kFirstWait = 300, kLongestWait = 2000, kAnswerEvery = 100, kChangeEvery = 200;
constexpr int64_t kHold = 5000;
constexpr size_t kMostWaiting = 64, kMostPeers = 64, kMostBefore = 2048;
constexpr int64_t kForget = 30000;       // one who left comes back with the same keys within ten seconds or not at all (session.cpp)
constexpr int64_t kSettled = 1000;       // a message that came sooner after a list may have been sent before it
constexpr int64_t kSayWithin = 40000;    // longer than the server keeps the seat of an app that stands still (kSilentFor)
constexpr int64_t kLongestTick = 250;    // more between two ticks: this side stood still itself
constexpr char kName[] = "MechAssault relay 1", kPlayer[] = "MechAssault player 1";
constexpr size_t kWhoSize = 32 + 16;

void Proof(uint8_t (&out)[16], const uint8_t shared[32], const uint8_t who[32], const uint8_t his[32], const uint8_t hosts[32]) {
    crypto_blake2b_ctx h;
    crypto_blake2b_keyed_init(&h, sizeof(out), shared, 32);
    crypto_blake2b_update(&h, reinterpret_cast<const uint8_t*>(kPlayer), sizeof(kPlayer) - 1);
    for (const uint8_t* key : {who, his, hosts}) crypto_blake2b_update(&h, key, 32);
    crypto_blake2b_final(&h, out);
}

void Nonce(uint64_t number, uint8_t (&out)[24]) {
    std::memset(out, 0, sizeof(out));
    for (int i = 0; i < 8; i++) out[i] = uint8_t(number >> (56 - 8 * i));
}

}  // namespace

Secret::Secret(const std::array<uint8_t, 16>& own, Out out, Open open, Allow allow, Random random)
    : out_(std::move(out)), open_(std::move(open)), allow_(std::move(allow)), random_(random) {
    crypto_blake2b_keyed(lasting_secret_.data(), lasting_secret_.size(), own.data(), own.size(),
                         reinterpret_cast<const uint8_t*>(kPlayer), sizeof(kPlayer) - 1);
    crypto_x25519_public_key(lasting_.data(), lasting_secret_.data());
    Reset();
}

Secret::~Secret() {
    Wipe();
    crypto_wipe(lasting_secret_.data(), lasting_secret_.size());
}

void Secret::Wipe() {
    for (Peer& p : peers_) {
        crypto_wipe(p.lock.data(), p.lock.size());
        crypto_wipe(p.unlock.data(), p.unlock.size());
    }
    peers_.clear();
    before_.clear();
    places_ = 0;
    full_ = false;
    crypto_wipe(secret_.data(), secret_.size());
}

void Secret::Reset() {
    Wipe();
    peers_.reserve(kMostPeers);  // they never move, or a copy of a key would stay behind
    random_(secret_.data(), secret_.size());
    crypto_x25519_public_key(public_.data(), secret_.data());
}

// A player's place, a new one if he has none. When all are taken he gets that of whoever has been gone the longest: a lobby can
// see many players in an evening, and one who comes back again and again under other addresses must not fill it for the others
Secret::Peer* Secret::Find(uint32_t standin, int64_t now) {
    Peer* free = nullptr;
    for (Peer& p : peers_) {
        if (p.standin == standin) return &p;
        if (p.seat < 0 && (!p.proved || now - p.gone >= kForget) && (!free || p.gone < free->gone)) free = &p;
    }
    if (peers_.size() < kMostPeers) {
        free = &peers_.emplace_back();
    } else {
        if (!free || (free->proved && before_.size() >= kMostBefore)) return nullptr;
        if (free->proved) before_.push_back(free->key);
        crypto_wipe(free->lock.data(), free->lock.size());
        crypto_wipe(free->unlock.data(), free->unlock.size());
        *free = Peer{};
    }
    free->standin = standin;
    free->gone = now;
    free->sent = places_++ << 40;  // each place counts from a number of its own: he may come back with the key of an earlier one
    return free;
}

void Secret::Seat(Peer& p, int seat, int64_t now) {
    if (p.seat == seat) return;
    (seat < 0 ? p.gone : p.sat) = now;
    p.awaited = 0;
    p.seat = seat;
    // whoever comes with a barred one's stand-in address next may be somebody else: he has to say who he is, with whatever key
    if (seat < 0 && p.barred) p.known = p.has_mine = p.named = p.heard_me = p.barred = false;
}

bool Secret::Ready(uint32_t standin) const {
    for (const Peer& p : peers_)
        if (p.standin == standin) return p.known && p.has_mine;
    return false;
}

bool Secret::Who(uint32_t standin, Key& who) const {
    for (const Peer& p : peers_)
        if (p.standin == standin && p.named) return who = p.who, true;
    return false;
}

bool Secret::AllKnown() const {
    return !full_ && std::all_of(peers_.begin(), peers_.end(), [this](const Peer& p) {
        return p.seat < 0 || (p.named && !p.barred && p.spoke >= listed_ + kSettled);
    });
}

std::vector<uint32_t> Secret::Silent() const {
    std::vector<uint32_t> s;
    for (const Peer& p : peers_)
        if (p.seat > 0 && !p.barred && p.awaited >= kSayWithin && !(p.named && p.spoke >= p.sat)) s.push_back(p.standin);
    return s;
}

void Secret::Bar(uint32_t standin) {
    for (Peer& p : peers_) {
        if (p.standin != standin) continue;
        p.barred = true;
        p.early.clear();
        p.waiting.clear();
    }
}

void Secret::SayWho(Peer& p, int64_t now) {
    uint8_t m[kWhoSize], shared[32], proof[16];
    crypto_x25519(shared, lasting_secret_.data(), p.key.data());
    Proof(proof, shared, lasting_.data(), public_.data(), p.key.data());
    crypto_wipe(shared, sizeof(shared));
    std::memcpy(m, lasting_.data(), 32);
    std::memcpy(m + 32, proof, 16);
    p.said = now;
    Part(p, 3, 0, 0, m, sizeof(m));
}

void Secret::TakeWho(Peer& p, const uint8_t* data, size_t size, int64_t now) {
    if (self_ != 0 || size != kWhoSize) return;
    if (!p.named) {
        uint8_t shared[32], proof[16];
        crypto_x25519(shared, secret_.data(), data);
        Proof(proof, shared, data, p.key.data(), public_.data());
        crypto_wipe(shared, sizeof(shared));
        if (crypto_verify16(proof, data + 32) != 0) {
            refused_++;
            return;
        }
        std::memcpy(p.who.data(), data, 32);
        p.named = true;
        if (allow_ && !allow_(p.standin, p.who)) p.barred = true;
        if (p.barred) p.early.clear();
    }
    const uint8_t yes = 0;
    Part(p, 4, 0, 0, &yes, 1);
    const std::vector<Waiting> early = std::move(p.early);
    p.early.clear();
    for (const Waiting& w : early)
        if (now - w.at <= kHold) open_(p.seat, p.standin, w.from_port, w.to_port, w.data.data(), w.data.size());
}

void Secret::Give(Peer& p, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now) {
    if (self_ == 0 && !p.named) {
        if (p.early.size() < kMostWaiting) p.early.push_back({from_port, to_port, {data, data + size}, now});
        return;
    }
    open_(p.seat, p.standin, from_port, to_port, data, size);
}

void Secret::Tell(Peer& p, int64_t now) {
    if (p.seat < 0) return;
    uint8_t m[kKeySize]{kKey, kLayer, uint8_t(p.known && p.has_mine ? 0 : 1)};
    std::memcpy(m + 3, public_.data(), 32);
    if (p.known) std::memcpy(m + 35, p.key.data(), 8);
    p.told = now;
    out_(p.seat, m, sizeof(m));
}

void Secret::Tick(const std::vector<Client::Seat>& players, uint32_t lists, int self, int64_t now) {
    self_ = self;
    if (lists_ != lists) lists_ = lists, listed_ = now;
    const int64_t passed = std::clamp<int64_t>(now - ticked_, 0, kLongestTick);
    ticked_ = now;
    for (Peer& p : peers_)
        if (std::none_of(players.begin(), players.end(), [&](const Client::Seat& s) { return s.standin == p.standin && s.seat != self; }))
            Seat(p, -1, now);
    full_ = false;
    for (const Client::Seat& s : players) {
        if (s.seat == self) continue;
        if (Peer* p = Find(s.standin, now)) Seat(*p, s.seat, now), p->awaited += passed;
        else full_ = true;
    }
    for (Peer& p : peers_) {
        p.waiting.erase(std::remove_if(p.waiting.begin(), p.waiting.end(), [&](const Waiting& w) { return now - w.at > kHold; }),
                        p.waiting.end());
        if (p.seat == 0 && p.known && p.has_mine && !p.heard_me && (p.said < 0 || now - p.said >= kFirstWait)) SayWho(p, now);
        if (p.seat < 0 || (p.known && p.has_mine) || (p.told >= 0 && now - p.told < p.wait)) continue;
        p.wait = std::clamp(p.wait * 2, kFirstWait, kLongestWait);
        Tell(p, now);
    }
}

void Secret::Send(int seat, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now) {
    if (!size || size > kMaxPayload) return;
    for (Peer& p : peers_) {
        if (p.seat < 0 || p.barred || (seat != kAllSeats && p.seat != seat)) continue;
        if (p.known && p.has_mine) Lock(p, from_port, to_port, data, size);
        else if (p.waiting.size() < kMostWaiting) p.waiting.push_back({from_port, to_port, {data, data + size}, now});
    }
}

void Secret::Lock(Peer& p, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size) {
    if (size <= kMostInOne) return Part(p, 0, from_port, to_port, data, size);
    const size_t first = size / 2;
    Part(p, 1, from_port, to_port, data, first);
    Part(p, 2, from_port, to_port, data + first, size - first);
}

void Secret::Part(Peer& p, uint8_t part, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size) {
    uint8_t m[kFront + kTag + kInside + kMostInOne], nonce[24];
    const uint64_t number = ++p.sent;
    Nonce(number, nonce);
    m[0] = kLocked;
    std::memcpy(m + 1, nonce, 8);
    uint8_t* in = m + kFront + kTag;
    in[0] = part;
    in[1] = uint8_t(from_port >> 8), in[2] = uint8_t(from_port);
    in[3] = uint8_t(to_port >> 8), in[4] = uint8_t(to_port);
    std::memcpy(in + kInside, data, size);
    crypto_aead_lock(in, m + kFront, p.lock.data(), nonce, m, kFront, in, kInside + size);
    out_(p.seat, m, kFront + kTag + kInside + size);
}

void Secret::Flush(Peer& p, int64_t now) {
    if (p.seat == 0 && !p.heard_me) SayWho(p, now);  // the host opens nothing before it
    for (const Waiting& w : p.waiting)
        if (now - w.at <= kHold) Lock(p, w.from_port, w.to_port, w.data.data(), w.data.size());
    p.waiting.clear();
}

void Secret::Receive(int seat, uint32_t standin, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now) {
    Peer* p = Find(standin, now);
    if (!p) return;
    Seat(*p, seat, now);
    if (from_port || to_port || !size) {  // not locked: never taken, whoever sends it
        refused_++;
    } else if (data[0] == kKey) {
        TakeKey(*p, data, size, now);
    } else if (data[0] == kLocked) {
        TakeLocked(*p, data, size, now);
    } else {
        refused_++;
    }
}

void Secret::TakeKey(Peer& p, const uint8_t* data, size_t size, int64_t now) {
    if (size < kKeySize || data[1] != kLayer) {
        refused_++;
        return;
    }
    Key key;
    std::memcpy(key.data(), data + 3, key.size());
    if (!p.known || key != p.key) {
        if (key == public_ || std::find(before_.begin(), before_.end(), key) != before_.end() || (p.proved && before_.size() >= kMostBefore) ||
            (p.changed >= 0 && now - p.changed < kChangeEvery)) {
            refused_++;
            return;
        }
        static constexpr uint8_t kZero[32]{};
        uint8_t shared[32], keys[64];
        crypto_x25519(shared, secret_.data(), key.data());
        if (crypto_verify32(shared, kZero) == 0) {  // a key made so that everybody knows the secret
            refused_++;
            return;
        }
        const bool lower = std::memcmp(public_.data(), key.data(), 32) < 0;
        crypto_blake2b_ctx h;
        crypto_blake2b_keyed_init(&h, sizeof(keys), shared, sizeof(shared));
        crypto_blake2b_update(&h, reinterpret_cast<const uint8_t*>(kName), sizeof(kName) - 1);
        crypto_blake2b_update(&h, lower ? public_.data() : key.data(), 32);
        crypto_blake2b_update(&h, lower ? key.data() : public_.data(), 32);
        crypto_blake2b_final(&h, keys);
        std::memcpy(p.lock.data(), keys + (lower ? 0 : 32), 32);
        std::memcpy(p.unlock.data(), keys + (lower ? 32 : 0), 32);
        crypto_wipe(shared, sizeof(shared));
        crypto_wipe(keys, sizeof(keys));
        if (p.proved) before_.push_back(p.key);  // his game was started again
        p.key = key;
        p.known = true;
        p.has_mine = p.proved = p.named = p.heard_me = false;
        p.said = -1;
        p.early.clear();
        p.changed = now;
        p.newest = p.seen = p.half_number = 0;
        p.wait = 0;
        p.told = -1;
    }
    const bool his = std::memcmp(data + 35, public_.data(), 8) == 0, first = his && !p.has_mine;
    if (first) p.has_mine = true;
    if ((!his || data[2]) && (p.told < 0 || now - p.told >= kAnswerEvery)) Tell(p, now);
    if (first) Flush(p, now);  // behind the answer: he can open nothing before it
}

void Secret::TakeLocked(Peer& p, const uint8_t* data, size_t size, int64_t now) {
    if (size <= kFront + kTag + kInside || size > kFront + kTag + kInside + kMostInOne) {
        refused_++;
        return;
    }
    uint64_t number = 0;
    for (int i = 0; i < 8; i++) number = number << 8 | data[1 + i];
    if (p.known && (!number || (number <= p.newest && (p.newest - number >= 64 || (p.seen >> (p.newest - number) & 1))))) {
        refused_++;  // it was here before, or is far too late
        return;
    }
    uint8_t nonce[24], in[kInside + kMostInOne];
    Nonce(number, nonce);
    const size_t inside = size - kFront - kTag;
    if (!p.known || crypto_aead_unlock(in, data + kFront, p.unlock.data(), nonce, data, kFront, data + kFront + kTag, inside) != 0) {
        refused_++;
        // his key got lost, or he has an older one of ours: he hears ours again, and answers with his
        if (p.told < 0 || now - p.told >= kFirstWait) Tell(p, now);
        return;
    }
    if (number > p.newest) {
        const uint64_t on = number - p.newest;
        p.seen = on >= 64 ? 0 : p.seen << on;
        p.newest = number;
    }
    p.seen |= uint64_t(1) << (p.newest - number);
    p.proved = true;
    p.spoke = now;
    if (!p.has_mine) {  // only somebody with our key can have locked it
        p.has_mine = true;
        Flush(p, now);
    }
    if (p.barred) return;
    const uint8_t part = in[0];
    const uint16_t from_port = uint16_t(in[1] << 8 | in[2]), to_port = uint16_t(in[3] << 8 | in[4]);
    const uint8_t* bytes = in + kInside;
    const size_t n = inside - kInside;
    if (part == 0) return Give(p, from_port, to_port, bytes, n, now);
    if (part == 3) return TakeWho(p, bytes, n, now);
    if (part == 4 && p.seat == 0) p.heard_me = true;
    if (part > 2) return;
    const uint64_t first = part == 1 ? number : number - 1;
    if (!p.half_number || p.half_number != first || p.half_second == (part == 2)) {
        p.half = {from_port, to_port, {bytes, bytes + n}, now};
        p.half_number = first;
        p.half_second = part == 2;
        return;
    }
    std::vector<uint8_t> whole;
    const std::vector<uint8_t> other = std::move(p.half.data);
    p.half_number = 0;
    if (part == 2) whole = other;
    whole.insert(whole.end(), bytes, bytes + n);
    if (part == 1) whole.insert(whole.end(), other.begin(), other.end());
    if (whole.size() <= kMaxPayload) Give(p, from_port, to_port, whole.data(), whole.size(), now);
}

}  // namespace net
