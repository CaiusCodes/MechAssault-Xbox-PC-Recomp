// mechassault-recomp patch (j, 2026-12-18): the ping of each game in the LAN / Virtual LAN games list. The title's
// search (17 bytes to port 1001: magic, 0x2A, its 8-byte id, its 32-bit millisecond clock) is answered by each host's
// announcement, which echoes the search's id (bytes 5-12) and clock (bytes 14-17) and carries the game's session key
// (bytes 70-77). xnet notes when each of this PC's searches went out (Searched) and, for an answer to one of them,
// the time it took (Answered), kept per game by its session key and smoothed. Answers to another copy's searches (a
// host broadcasts every answer) carry an id that is not ours and are left out. Not thread safe: xnet keeps its copy
// under its lock. Times are milliseconds of a steady clock, passed in.
// It also keeps each game's most players (the announcement's field 6), from this PC's own announcements and the ones
// it hears, for Staging's "2 / 6 players" (MaxPlayers).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace xnet {

class LanPing {
public:
    static constexpr int kSearchSize = 17;
    static constexpr int kKeyAt = 70;
    static constexpr size_t kSearchesKept = 16;
    static constexpr size_t kGamesKept = 32;
    static constexpr uint64_t kForgetAfterMs = 10'000;  // a game not heard from for this long has no ping

    static bool IsSearch(const uint8_t* d, int n) {
        return n == kSearchSize && d[0] == 0x88 && d[1] == 0xE1 && d[2] == 0x64 && d[3] == 0xC8 && d[4] == 0x2A;
    }
    static bool IsAnnouncement(const uint8_t* d, int n) {
        return n >= kKeyAt + 8 && d[0] == 0x88 && d[1] == 0xE1 && d[2] == 0x64 && d[3] == 0xC8 && d[4] == 0x2B;
    }

    // one of this PC's searches went out
    void Searched(const uint8_t* d, int n, uint64_t now_ms) {
        if (!IsSearch(d, n)) return;
        std::memcpy(id_.data(), d + 5, 8);
        has_id_ = true;
        Sent s;
        std::memcpy(&s.clock, d + 13, 4);
        s.at_ms = now_ms;
        for (Sent& o : sent_)
            if (o.clock == s.clock) {
                o = s;
                return;
            }
        if (sent_.size() == kSearchesKept) sent_.erase(sent_.begin());
        sent_.push_back(s);
    }

    // an announcement arrived (already checked to be in the game's shape)
    void Answered(const uint8_t* d, int n, uint64_t now_ms) {
        if (!IsAnnouncement(d, n) || !has_id_ || std::memcmp(d + 5, id_.data(), 8) != 0) return;
        uint32_t clock;
        std::memcpy(&clock, d + 14, 4);
        const Sent* s = nullptr;
        for (const Sent& o : sent_)
            if (o.clock == clock) s = &o;
        if (!s || now_ms < s->at_ms || now_ms - s->at_ms > 5000) return;
        const double ms = double(now_ms - s->at_ms);
        Game& g = Find(d + kKeyAt, now_ms);
        g.ms = g.ms < 0 ? ms : g.ms * 0.7 + ms * 0.3;
        g.heard_ms = now_ms;
    }

    // field 6 (the game's most players) of an announcement in the game's shape (checked before: datagram_check.cpp),
    // or -1: the fields from byte 94, each tag u16, type u16, then a 7-bit number (type 0) or a text (type 0x10: a
    // 32-bit byte count, then its bytes)
    static int MaxPlayersOf(const uint8_t* d, int n) {
        if (!IsAnnouncement(d, n)) return -1;
        int at = 94;
        while (at + 4 <= n) {
            const int tag = d[at] | d[at + 1] << 8, type = d[at + 2] | d[at + 3] << 8;
            at += 4;
            if (type == 0) {
                uint32_t v = 0;
                int shift = 0, k = 0;
                for (; at + k < n && k < 5; k++) {
                    v |= uint32_t(d[at + k] & 0x7F) << shift;
                    shift += 7;
                    if (!(d[at + k] & 0x80)) break;
                }
                if (k == 5 || at + k >= n) return -1;
                if (tag == 6) return v >= 1 && v <= 16 ? int(v) : -1;
                at += k + 1;
            } else if (type == 0x10) {
                if (at + 4 > n) return -1;
                const uint32_t bytes = uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 |
                                       uint32_t(d[at + 3]) << 24;
                if (bytes > uint32_t(n - at - 4)) return -1;
                at += 4 + int(bytes);
            } else {
                return -1;
            }
        }
        return -1;
    }
    // an announcement this PC sent or heard: its game's most players, by its session key
    void Noted(const uint8_t* d, int n, uint64_t now_ms) {
        const int most = MaxPlayersOf(d, n);
        if (most < 0) return;
        Find(d + kKeyAt, now_ms).most = most;
    }
    int MaxPlayers(const uint8_t* key) const {
        for (const Game& g : games_)
            if (std::memcmp(g.key.data(), key, 8) == 0) return g.most;
        return -1;
    }

    // mechassault-recomp patch (j, 2026-12-29: a friend joined j's LAN game from another version): the port's version
    // after each announcement this PC sends, kVersionMagic, the version's text (ASCII, 1 to kMaxVersion bytes) and its
    // byte count, read from the end. A copy without this (v0.8.8 and before) checks an announcement field by field
    // (datagram_check.cpp) and, after the game's twelve fields, takes "MA" for a field tag above any it allows: it drops
    // the announcement, so an older copy never lists a newer copy's game. A newer copy lists an older one's (no
    // version), and another version's, as a game to update for, which it does not join (src/game/lan_menu.cpp).
    static constexpr uint8_t kVersionMagic[4] = {'M', 'A', 'P', 'V'};
    static constexpr size_t kMaxVersion = 40;
    static std::vector<uint8_t> WithVersion(const uint8_t* d, int n, const char* version) {
        std::vector<uint8_t> out(d, d + n);
        const size_t len = std::min(std::strlen(version), kMaxVersion);
        out.insert(out.end(), kVersionMagic, kVersionMagic + 4);
        out.insert(out.end(), version, version + len);
        out.push_back(uint8_t(len));
        return out;
    }
    // an announcement ending in a version: its size without it, and the version; -1 (version empty) if it has none
    static int StripVersion(const uint8_t* d, int n, std::string& version) {
        version.clear();
        if (!IsAnnouncement(d, n) || n < kKeyAt + 8 + 6) return -1;
        const size_t len = d[n - 1];
        if (len < 1 || len > kMaxVersion || size_t(n) < kKeyAt + 8 + 5 + len) return -1;
        const int at = n - 1 - int(len);
        if (std::memcmp(d + at - 4, kVersionMagic, 4) != 0) return -1;
        for (size_t i = 0; i < len; i++)
            if (d[at + int(i)] < 0x20 || d[at + int(i)] > 0x7E) return -1;
        version.assign(reinterpret_cast<const char*>(d + at), len);
        return at - 4;
    }
    // an announcement heard (after its checks), by its session key: the version it carried, empty for none
    void Versioned(const uint8_t* d, int n, const std::string& version, uint64_t now_ms) {
        if (!IsAnnouncement(d, n)) return;
        Game& g = Find(d + kKeyAt, now_ms);
        g.version = version;
        g.version_heard = true;
    }
    // a listed game's version: 1 and the version when it said one, 0 for a copy too old to say, -1 when not heard
    int VersionOf(const uint8_t* key, std::string& version) const {
        for (const Game& g : games_)
            if (std::memcmp(g.key.data(), key, 8) == 0 && g.version_heard) {
                version = g.version;
                return version.empty() ? 0 : 1;
            }
        return -1;
    }

    // the game's ping in milliseconds (rounded), or -1 if not known
    int Ms(const uint8_t* key, uint64_t now_ms) const {
        for (const Game& g : games_)
            if (std::memcmp(g.key.data(), key, 8) == 0)
                return g.ms < 0 || now_ms - g.heard_ms > kForgetAfterMs ? -1 : int(g.ms + 0.5);
        return -1;
    }
    void Clear() {
        sent_.clear();
        games_.clear();
        has_id_ = false;
    }

private:
    struct Sent {
        uint32_t clock = 0;
        uint64_t at_ms = 0;
    };
    struct Game {
        std::array<uint8_t, 8> key{};
        double ms = -1;
        uint64_t heard_ms = 0;
        int most = -1;
        std::string version;
        bool version_heard = false;
    };
    Game& Find(const uint8_t* key, uint64_t now_ms) {
        for (Game& g : games_)
            if (std::memcmp(g.key.data(), key, 8) == 0) return g;
        if (games_.size() == kGamesKept) {
            size_t oldest = 0;
            for (size_t i = 1; i < games_.size(); i++)
                if (games_[i].heard_ms < games_[oldest].heard_ms) oldest = i;
            games_.erase(games_.begin() + ptrdiff_t(oldest));
        }
        Game g;
        std::memcpy(g.key.data(), key, 8);
        g.heard_ms = now_ms;
        games_.push_back(g);
        return games_.back();
    }
    std::array<uint8_t, 8> id_{};
    bool has_id_ = false;
    std::vector<Sent> sent_;
    std::vector<Game> games_;
};

}  // namespace xnet
