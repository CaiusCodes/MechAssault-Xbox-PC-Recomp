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
constexpr size_t kMostWaiting = 64, kMostPeers = 32, kMostBefore = 16;
constexpr char kName[] = "MechAssault relay 1";

void Nonce(uint64_t number, uint8_t (&out)[24]) {
    std::memset(out, 0, sizeof(out));
    for (int i = 0; i < 8; i++) out[i] = uint8_t(number >> (56 - 8 * i));
}

}  // namespace

Secret::Secret(Out out, Open open, Random random) : out_(std::move(out)), open_(std::move(open)), random_(random) { Reset(); }

Secret::~Secret() { Wipe(); }

void Secret::Wipe() {
    for (Peer& p : peers_) {
        crypto_wipe(p.lock.data(), p.lock.size());
        crypto_wipe(p.unlock.data(), p.unlock.size());
    }
    peers_.clear();
    crypto_wipe(secret_.data(), secret_.size());
}

void Secret::Reset() {
    Wipe();
    peers_.reserve(kMostPeers);  // they never move, or a copy of a key would stay behind
    random_(secret_.data(), secret_.size());
    crypto_x25519_public_key(public_.data(), secret_.data());
}

Secret::Peer* Secret::Find(uint32_t standin) {
    for (Peer& p : peers_)
        if (p.standin == standin) return &p;
    if (peers_.size() >= kMostPeers) return nullptr;
    peers_.emplace_back();
    peers_.back().standin = standin;
    return &peers_.back();
}

bool Secret::Ready(uint32_t standin) const {
    for (const Peer& p : peers_)
        if (p.standin == standin) return p.known && p.has_mine;
    return false;
}

void Secret::Tell(Peer& p, int64_t now) {
    if (p.seat < 0) return;
    uint8_t m[kKeySize]{kKey, kLayer, uint8_t(p.known && p.has_mine ? 0 : 1)};
    std::memcpy(m + 3, public_.data(), 32);
    if (p.known) std::memcpy(m + 35, p.key.data(), 8);
    p.told = now;
    out_(p.seat, m, sizeof(m));
}

void Secret::Tick(const std::vector<Client::Seat>& players, int self, int64_t now) {
    for (Peer& p : peers_) p.seat = -1;
    for (const Client::Seat& s : players) {
        if (s.seat == self) continue;
        if (Peer* p = Find(s.standin)) p->seat = s.seat;
    }
    for (Peer& p : peers_) {
        p.waiting.erase(std::remove_if(p.waiting.begin(), p.waiting.end(), [&](const Waiting& w) { return now - w.at > kHold; }),
                        p.waiting.end());
        if (p.seat < 0 || (p.known && p.has_mine) || (p.told >= 0 && now - p.told < p.wait)) continue;
        p.wait = std::clamp(p.wait * 2, kFirstWait, kLongestWait);
        Tell(p, now);
    }
}

void Secret::Send(int seat, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now) {
    if (!size || size > kMaxPayload) return;
    for (Peer& p : peers_) {
        if (p.seat < 0 || (seat != kAllSeats && p.seat != seat)) continue;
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
    for (const Waiting& w : p.waiting)
        if (now - w.at <= kHold) Lock(p, w.from_port, w.to_port, w.data.data(), w.data.size());
    p.waiting.clear();
}

void Secret::Receive(int seat, uint32_t standin, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size, int64_t now) {
    Peer* p = Find(standin);
    if (!p) return;
    p->seat = seat;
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
        if (key == public_ || std::find(p.before.begin(), p.before.end(), key) != p.before.end() || p.before.size() >= kMostBefore ||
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
        if (p.proved) p.before.push_back(p.key);  // his game was started again
        p.key = key;
        p.known = true;
        p.has_mine = p.proved = false;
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
    if (!p.has_mine) {  // only somebody with our key can have locked it
        p.has_mine = true;
        Flush(p, now);
    }
    const uint8_t part = in[0];
    const uint16_t from_port = uint16_t(in[1] << 8 | in[2]), to_port = uint16_t(in[3] << 8 | in[4]);
    const uint8_t* bytes = in + kInside;
    const size_t n = inside - kInside;
    if (part == 0) return open_(p.seat, p.standin, from_port, to_port, bytes, n);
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
    if (whole.size() <= kMaxPayload) open_(p.seat, p.standin, from_port, to_port, whole.data(), whole.size());
}

}  // namespace net
