// mechassault-recomp: System Link (and online games, which are System Link over the internet) send each 'Mech's state
// 20 times a second instead of the game's 5, always (j 2026-12-08: a fix, not an option; docs/MULTIPLAYER_PLAN.md,
// part 1).
//
// How the game does it (Rev 1; measured with two copies, XBE_NETLOG=2 and XBE_ICALL_TRACE): the network session is a
// singleton (0x3B5770, made by 0x1CB280; its first vtable 0x337100). Each networked object this PC sends has a
// holder, 0x148 bytes from AddNetObject (0x1CB4D0), in a vector at session +0x614 (begin) and +0x618 (end; another
// PC's object gets one too, dropped the next frame when 0x1CD260 turns it away): the holder keeps
// the object's id (+0), the object (+4) and, from +8, a record for each of up to 16 peers, 0x14 bytes each: the send
// interval in seconds at +8 (holder +0x10 + peer * 0x14), the time it last went to that peer at +0xC, the time the
// peer last had it in range at +0x10 and that flag at +0x14. AddNetObject sets every interval to 0.2. Every frame
// the session (0x1CD180) calls 0x1CD260 for each holder, which builds the object's state message (type 0x11 of the
// game's 45: position, heading, movement flags, weapons) and, for each peer, asks 0x1CD060 whether now (the game's
// time, the double at 0x38D758) is more than the interval past the last send; then it is sent, the messaging layer
// (0x3C9BE8) flushing it at once. So the interval alone sets the beat: each PC sends its own objects at its own rate,
// and a PC at the original 5 a second plays with one at 20 (the receiving side takes each state as it comes).
//
// Each frame (from the pad poll, on the game's thread) the holders' intervals that are still the game's 0.2, or one
// this set earlier, become 1/20 s. The 2002 release has the same code and layout at its own addresses
// (session 0x389830, vtable 0x313664, holders at +0x60C).
//
// Tests: XBE_NETPOS=1 logs the position of every object a holder has held (another PC's 'Mech too) every frame, to
// compare how closely and smoothly a remote 'Mech follows; XBE_NET_UPDATES=<rate>[,<rate>...] sets another rate (5-30),
// one for each --instance (1, 2, ...), so two copies can run at different rates.
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "app/app.h"
#include "common/release.h"
#include "core/log.h"
#include "kernel/kernel.h"

namespace mechassault {

namespace {

constexpr uint32_t kUpdates = 20;  // a second, for each 'Mech this PC sends (5 is the game's own)

constexpr uint32_t kPeers = 16, kPeerStride = 0x14, kIntervalAt = 0x10, kMaxHolders = 512;
constexpr float kGameInterval = 0.2f;
// the intervals this may have written (the rate, or a test's)
constexpr float kIntervals[] = {1.0f / 5, 1.0f / 10, 1.0f / 20, 1.0f / 30, 10.0f};

// a networked Grinder (src/game/grinder_net.cpp): the host also sends its enemies. The level's 60 templates (flag
// 0x10, switched off: the spawners clone them and they never move) go every 10 s instead of 20 times a second, and the
// enemies the spawners made (local ids, from 0x80000000) 10 times a second, twice the game's own beat: about 1.4 KB/s
// to each player instead of 36
constexpr float kIdleInterval = 10.0f, kEnemyInterval = 1.0f / 10;

float F32(uint32_t va) {
    uint32_t bits = kernel::R32(va);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

void WF32(uint32_t va, float f) {
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    kernel::W32(va, bits);
}

bool Ours(float v) {
    if (v == kGameInterval) return true;
    for (float i : kIntervals)
        if (v == i) return true;
    return false;
}

// an object's position, as the state message takes it (0xF2EA0): its own vector at +0xA4, else its frame's (+0xA0) +0x48
bool Position(uint32_t obj, float* xyz) {
    uint32_t p = kernel::R32(obj + 0xA4);
    if (!p) {
        uint32_t frame = kernel::R32(obj + 0xA0);
        if (!frame) return false;
        p = frame + 0x48;
    }
    for (int i = 0; i < 3; i++) xyz[i] = F32(p + 4 * i);
    return true;
}

// XBE_NETPOS: each object a holder has held, kept after the session drops it (a holder whose object is another PC's
// lasts one frame: 0x1CD260 turns it away), so the other player's 'Mech can be followed
struct Followed {
    uint32_t obj, vtable;
};
// 128 (Grinder's enemies are networked objects too), logged every XBE_NETPOS_EVERY ms of game time when set
constexpr int kMaxFollowed = 128;
Followed g_followed[kMaxFollowed];
int g_follow_count = 0;

void Seen(uint32_t obj) {
    if (!obj) return;
    for (int i = 0; i < g_follow_count; i++)
        if (g_followed[i].obj == obj) return;
    if (g_follow_count < kMaxFollowed) g_followed[g_follow_count++] = {obj, kernel::R32(obj)};
}

// each followed object still of its class: its id, its flags (bit 17: another PC's), its position, the game's ms
void LogPositions(const GameRelease& r) {
    static const uint32_t every = [] {
        const char* e = std::getenv("XBE_NETPOS_EVERY");
        return e ? uint32_t(std::strtoul(e, nullptr, 10)) : 0u;
    }();
    static uint32_t last_slot = 0xFFFFFFFF;
    if (every) {
        const uint32_t slot = kernel::R32(r.clock_ms) / every;
        if (slot == last_slot) return;
        last_slot = slot;
    }
    for (int i = 0; i < g_follow_count; i++) {
        const Followed& f = g_followed[i];
        float p[3];
        if (kernel::R32(f.obj) != f.vtable || !Position(f.obj, p)) continue;
        LOGR("netpos %u %08X %.3f %.3f %.3f ms %u", kernel::R32(f.obj + 0x28), kernel::R32(f.obj + 4), p[0], p[1], p[2],
             kernel::R32(r.clock_ms));
    }
}

// the rate a second: 20, or the test override for this instance
uint32_t Rate() {
    static const int forced = [] {
        const char* e = std::getenv("XBE_NET_UPDATES");
        if (!e) return 0;
        int instance = app::Instance() > 0 ? app::Instance() : 1, n = 0;
        for (const char* p = e; *p;) {
            char* end = nullptr;
            long v = std::strtol(p, &end, 10);
            if (end == p) break;
            n = int(v);
            if (--instance == 0) break;
            p = *end == ',' ? end + 1 : end;
        }
        return n;
    }();
    const uint32_t hz = forced > 0 ? uint32_t(forced) : kUpdates;
    return hz < 5 ? 5 : hz > 30 ? 30 : hz;
}

}  // namespace

void GrinderCensus(uint32_t clock_ms);  // XBE_MECHPOS, src/game/grinder_net.cpp
bool GrinderNetGame();                  // src/game/grinder_net.cpp

void NetRate() {
    const GameRelease& r = Current();
    GrinderCensus(kernel::R32(r.clock_ms));
    const uint32_t session = kernel::R32(r.net_session);
    if (!session || kernel::R32(session) != r.net_session_vtable) return;
    const uint32_t begin = kernel::R32(session + r.net_holders), end = kernel::R32(session + r.net_holders + 4);
    if (!begin || end < begin || end - begin > 4 * kMaxHolders) return;
    const uint32_t hz = Rate();
    const float want = 1.0f / float(hz);
    static const bool log_pos = std::getenv("XBE_NETPOS") != nullptr;
    static uint32_t logged_hz = 0;
    const bool grinder = Rev1() && GrinderNetGame();
    for (uint32_t at = begin; at < end; at += 4) {
        const uint32_t holder = kernel::R32(at);
        if (!holder) continue;
        float wanted = want;
        if (grinder) {
            const uint32_t obj = kernel::R32(holder + 4);
            if (obj && (kernel::R32(obj + 4) & 0x10)) wanted = kIdleInterval;
            else if (kernel::R32(holder) >= 0x80000000u) wanted = kEnemyInterval;
        }
        for (uint32_t peer = 0; peer < kPeers; peer++) {
            const uint32_t va = holder + kIntervalAt + peer * kPeerStride;
            const float v = F32(va);
            if (v != wanted && Ours(v)) WF32(va, wanted);
        }
        if (log_pos) Seen(kernel::R32(holder + 4));
    }
    if (log_pos) LogPositions(r);
    if (logged_hz != hz && end > begin) {
        logged_hz = hz;
        LOGR("net updates: %u a second for %u networked objects", hz, (end - begin) / 4);
    }
}

}  // namespace mechassault
