// Research, test only (research/grinder-net, 2026-12-11): can Grinder be played over System Link and Online Play?
// The New Game list (Rev 1 0x93A30) skips game type 6, Grinder, unless the session is Local Xbox (mode 2). With
// XBE_TEST_GRINDER_NET=1 a [[hook]] at its check (0x93A4D, config/mechassault.toml) lets it through, so two copies
// can be started on Grinder to see what the game shares between them. Never on by default.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/input.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

// true: Grinder stays in the list (on_true jumps past the "type 6 and not Local Xbox" skip)
bool MechAssaultGrinderNetGate(X86Context&, uint8_t*) {
    static const bool on = [] {
        const bool v = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
        if (v) LOGI("grinder test: Grinder offered in System Link's New Game list (XBE_TEST_GRINDER_NET)");
        return v;
    }();
    return on;
}

// research: an AI behaviour (esi) whose 'Mech (+0x20) is not set skips its update (on_true 0x1A58C1); logged a few
// times with the behaviour's vtable and its +0x24
bool MechAssaultGrinderAiGuard(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
    if (!on || kernel::R32(ctx.esi + 0x20) != 0) return false;
    static int logged = 0;
    if (logged < 20) {
        logged++;
        LOGI("grinder test: AI behaviour %08X (vtable %08X, +0x24 %08X) has no 'Mech: update skipped", ctx.esi,
             kernel::R32(ctx.esi), kernel::R32(ctx.esi + 0x24));
    }
    return true;
}

// research: in the state message's handler, ebp is the object the state is for; one this PC runs (flags without
// 0x30000) is its own and keeps its place in the send list (on_true 0x1CF6F1 leaves the handler)
bool MechAssaultGrinderOwnState(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
    if (!on || !ctx.ebp) return false;
    if (kernel::R32(ctx.ebp + 4) & 0x30000) return false;
    static int logged = 0;
    if (logged < 10) {
        logged++;
        LOGI("grinder test: state for this PC's own object %u (flags %08X) ignored", kernel::R32(ctx.ebp + 0x28),
             kernel::R32(ctx.ebp + 4));
    }
    return true;
}

// research: the step of the host's spawner (0x12A4AD) the spawn message's handler skips: a 'Mech clone gets the
// template's paint scheme, +0x9B0 (0x14980 assigns it), which names the model the level loaded
void MechAssaultGrinderSpawnPaint(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
    const uint32_t clone = ctx.esi, tmpl = ctx.edi;
    if (!on || !clone || !tmpl) return;
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = clone;
    const bool mech = (kernel::CallGuest(ctx, 0x6EF90, {kernel::R32(0x3B3C24)}) & 0xFF) != 0;
    if (mech) {
        ctx.ecx = clone;
        kernel::CallGuest(ctx, 0x14980, {kernel::R32(tmpl + 0x9B0)});
    }
    ctx.ecx = ecx;
    static int logged = 0;
    if (logged < 10) {
        logged++;
        LOGI("grinder test: spawn %u from template %u: %s", kernel::R32(clone + 0x28), kernel::R32(tmpl + 0x28),
             mech ? "paint scheme copied" : "not a 'Mech");
    }
}

// research: XBE_MECHPOS=<ms> logs every 'Mech (every object with a position: XBE_MECHPOS_ALL) in the world (vtable 0x31FCA0, from the world's id table: the game
// object [0x3B06F8] +0xA8, buckets at +0x30..+0x34, entries {next, id, object}) every that many ms of game time: its
// id, flags (bit 17: another PC's), position and +0x2B0 (the value the state message sends next to it), so two
// copies can be compared 'Mech by 'Mech. Called each frame from NetRate (src/common/net_rate.cpp).
// research (temporary): a 'Mech's destructor; ecx the 'Mech. Logs its id and the code addresses on the stack (a rough
// call chain)
void MechAssaultGrinderTraceGone(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TRACE_STAT") != nullptr;
    const uint32_t obj = ctx.ecx;
    if (!on || !obj || kernel::R32(obj + 4) & 0x10 || kernel::R32(obj + 0x28) < 0x80000000u) return;
    static int logged = 0;
    if (logged >= 40) return;
    logged++;
    std::string chain;
    char buf[16];
    int found = 0;
    for (uint32_t sp = ctx.esp; sp < ctx.esp + 0x400 && found < 14; sp += 4) {
        if (!mem::IsCommitted(sp)) break;
        const uint32_t v = kernel::R32(sp);
        if (v > 0x11000 && v < 0x258000) {
            std::snprintf(buf, sizeof buf, " %X", v);
            chain += buf;
            found++;
        }
    }
    LOGI("grinder test: 'Mech %u (flags %08X) destroyed; stack%s", kernel::R32(obj + 0x28), kernel::R32(obj + 4),
         chain.c_str());
}

// XBE_TEST_GRINDER_NET: at 0x1D16AB in the kill message's handler (esi the net interface, edi the message, ebp the
// victim's player, ebx the killer's). Session mode at +0x35C (2 Local Xbox, where the kill report credits it itself),
// game type at +0x354 (6 Grinder); the victim's player slot is the message's word +0x20, 0 for a non-player.
void MechAssaultGrinderKillCredit(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
    if (!on || ctx.ebp || !ctx.ebx || !ctx.esi || !ctx.edi) return;
    if (kernel::R32(ctx.esi + 0x35C) == 2 || kernel::R32(ctx.esi + 0x354) != 6) return;
    if (kernel::G<uint16_t>(ctx.edi + 0x20) != 0) return;
    const uint32_t saved = ctx.ecx;
    ctx.ecx = ctx.ebx;
    kernel::CallGuest(ctx, 0xF1340, {2, 1});  // the killer's player: stat 2 (enemy kills) += 1
    ctx.ecx = saved;
    static int logged = 0;
    if (logged < 20) {
        logged++;
        LOGI("grinder test: a kill of a non-player credited to player slot %u", kernel::G<uint16_t>(ctx.edi + 0x1C));
    }
}

// research (temporary): XBE_TRACE_STAT logs each kill report (0x1CA1C0, ecx the net interface + 4)
void MechAssaultGrinderTraceKill(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TRACE_STAT") != nullptr;
    if (!on) return;
    static int logged = 0;
    if (logged >= 40) return;
    logged++;
    const uint32_t victim = kernel::R32(ctx.esp + 4), a2 = kernel::R32(ctx.esp + 8), killer = kernel::R32(ctx.esp + 12),
                   a4 = kernel::R32(ctx.esp + 16);
    auto id = [](uint32_t o) { return o >= 0x10000 && mem::IsCommitted(o + 0x28) ? kernel::R32(o + 0x28) : 0u; };
    LOGI("grinder test: kill report: victim %08X (id %u) %08X killer %08X (id %u) %08X; mode %u type %u; ret %X", victim,
         id(victim), a2, killer, id(killer), a4, kernel::R32(ctx.ecx + 0x358), kernel::R32(ctx.ecx + 0x350),
         kernel::R32(ctx.esp));
}

// research (temporary): XBE_TRACE_STAT logs each player stat that is set (kills 0-2, frags 3, deaths 4, score 17)
void MechAssaultGrinderTraceStat(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TRACE_STAT") != nullptr;
    if (!on) return;
    const uint32_t idx = kernel::R32(ctx.esp + 4), val = kernel::R32(ctx.esp + 8);
    if (idx > 24 || (idx >= 6 && idx <= 17)) return;
    static int logged = 0;
    if (logged >= 80) return;
    logged++;
    std::string chain;
    char buf[16];
    int found = 0;
    for (uint32_t sp = ctx.esp; sp < ctx.esp + 0x300 && found < 12; sp += 4) {
        if (!mem::IsCommitted(sp)) break;
        const uint32_t v = kernel::R32(sp);
        if (v > 0x11000 && v < 0x258000) {
            std::snprintf(buf, sizeof buf, " %X", v);
            chain += buf;
            found++;
        }
    }
    LOGI("grinder test: stat %08X [%u] = %u (was %u); stack%s", ctx.ecx, idx, val, kernel::R32(ctx.ecx + 4 + idx * 4),
         chain.c_str());
}

namespace mechassault {
namespace {
bool Readable(uint32_t va, uint32_t size) {
    return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1);
}
}  // namespace

// research: XBE_TEST_BOT=<seconds> makes this PC's player a simple bot from that many seconds after the first poll
// (the pad script's clock), so test copies fight without anyone at the pad. It faces the legs' heading (frame +0x74,
// degrees) plus the torso twist (+0x2B0, degrees; XBE_TEST_BOT_SIGN=-1 flips it), with the world's angle atan2(dx, dz),
// and its position is the frame's +0x48. It turns toward the nearest live enemy (a 'Mech with a local id, active, not
// dead at +0x8C0), walks to it while far and fires while roughly facing it.
namespace {
struct MechAt {
    uint32_t obj = 0;
    float x = 0, z = 0, legs = 0, twist = 0;  // radians
};
bool Locate(uint32_t obj, MechAt& m) {
    const uint32_t frame = kernel::R32(obj + 0xA0);
    if (!Readable(frame, 0x78)) return false;
    m.obj = obj;
    m.x = kernel::G<float>(frame + 0x48);
    m.z = kernel::G<float>(frame + 0x50);
    m.legs = kernel::G<float>(frame + 0x74) * 0.017453293f;
    m.twist = kernel::G<float>(obj + 0x2B0) * 0.017453293f;
    return true;
}
float Wrap(float a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}
}  // namespace

void GrinderBot(input::Pad& pad) {
    static const double start_at = [] {
        const char* e = std::getenv("XBE_TEST_BOT");
        return e ? std::atof(e) : -1.0;
    }();
    if (start_at < 0) return;
    using clock = std::chrono::steady_clock;
    static const clock::time_point t0 = clock::now();
    const double now = std::chrono::duration<double>(clock::now() - t0).count();
    if (now < start_at) return;
    const uint32_t game = kernel::R32(0x3B06F8);
    if (!Readable(game, 0xAC)) return;
    const uint32_t world = kernel::R32(game + 0xA8);
    if (!Readable(world, 0x38)) return;
    const uint32_t b0 = kernel::R32(world + 0x30), b1 = kernel::R32(world + 0x34);
    if (!b0 || b1 < b0 || b1 - b0 > 4 * 65536) return;
    MechAt me, target;
    float best = 1e30f;
    std::vector<MechAt> enemies;
    for (uint32_t b = b0; b < b1; b += 4) {
        int guard = 0;
        for (uint32_t e = kernel::R32(b); Readable(e, 12) && guard < 1024; e = kernel::R32(e), guard++) {
            const uint32_t obj = kernel::R32(e + 8);
            if (!Readable(obj, 0x8C4) || kernel::R32(obj) != 0x31FCA0) continue;
            const uint32_t flags = kernel::R32(obj + 4), id = kernel::R32(obj + 0x28);
            if (flags & 0x10) continue;  // a switched-off template
            MechAt m;
            if (!Locate(obj, m)) continue;
            if (id >= 0x80000000u) {
                if ((flags & 0x800) && !kernel::R32(obj + 0x8C0)) enemies.push_back(m);
            } else if (!(flags & 0x30000)) {
                me = m;
            }
        }
    }
    if (!me.obj) return;
    pad.connected = true;
    static const float sign = [] {
        const char* e = std::getenv("XBE_TEST_BOT_SIGN");
        return e && std::atof(e) < 0 ? -1.0f : 1.0f;
    }();

    for (const MechAt& m : enemies) {
        const float d = (m.x - me.x) * (m.x - me.x) + (m.z - me.z) * (m.z - me.z);
        if (d < best) best = d, target = m;
    }
    static double logged_at = -10;
    if (!target.obj) {
        if (now - logged_at >= 2) {
            logged_at = now;
            LOGI("bot: at (%.1f,%.1f) legs %.3f twist %.3f, no enemy", me.x, me.z, me.legs, me.twist);
        }
        return;
    }
    const float dx = target.x - me.x, dz = target.z - me.z, dist = std::sqrt(best);
    const float bearing = std::atan2(dx, dz), facing = Wrap(me.legs + sign * me.twist);
    const float diff = Wrap(bearing - facing);
    const float turn = std::fmax(-1.0f, std::fmin(1.0f, diff / 0.15f)) * sign;  // the stick turns the twist
    pad.rx = int16_t(turn * 30000);
    if (dist > 60 && std::fabs(diff) < 0.8f) pad.ly = 32767;
    const bool fire = std::fabs(diff) < 0.5f && dist < 300;
    if (fire) pad.analog[7] = 0xFF;
    if (now - logged_at >= 1) {
        logged_at = now;
        LOGI("bot: at (%.1f,%.1f) legs %.3f twist %.3f facing %.3f; enemy %u at (%.1f,%.1f) bearing %.3f diff %.3f "
             "dist %.0f: rx %d ly %d%s",
             me.x, me.z, me.legs, me.twist, facing, kernel::R32(target.obj + 0x28), target.x, target.z, bearing, diff, dist, pad.rx,
             pad.ly, fire ? " fire" : "");
    }
}

void GrinderCensus(uint32_t clock_ms) {
    static const uint32_t every = [] {
        const char* e = std::getenv("XBE_MECHPOS");
        return e ? uint32_t(std::strtoul(e, nullptr, 10)) : 0u;
    }();
    if (!every) return;
    static uint32_t last = 0xFFFFFFFF;
    const uint32_t slot = clock_ms / every;
    if (slot == last) return;
    last = slot;
    const uint32_t game = kernel::R32(0x3B06F8);
    if (!Readable(game, 0xAC)) return;
    const uint32_t world = kernel::R32(game + 0xA8);
    if (!Readable(world, 0x38)) return;
    const uint32_t b0 = kernel::R32(world + 0x30), b1 = kernel::R32(world + 0x34);
    if (!b0 || b1 < b0 || b1 - b0 > 4 * 65536) return;
    int n = 0;
    for (uint32_t b = b0; b < b1; b += 4) {
        int guard = 0;
        for (uint32_t e = kernel::R32(b); Readable(e, 12) && guard < 1024; e = kernel::R32(e), guard++) {
            const uint32_t obj = kernel::R32(e + 8);
            if (!Readable(obj, 0x2B4)) continue;
            const uint32_t vt = kernel::R32(obj);
            static const bool all = std::getenv("XBE_MECHPOS_ALL") != nullptr;
            if (!all && vt != 0x31FCA0) continue;
            uint32_t p = kernel::R32(obj + 0xA4);
            if (!Readable(p, 12)) {
                const uint32_t frame = kernel::R32(obj + 0xA0);
                if (!Readable(frame, 0x54)) continue;
                p = frame + 0x48;
            }
            float xyz[3];
            for (int i = 0; i < 3; i++) {
                const uint32_t bits = kernel::R32(p + 4 * i);
                std::memcpy(&xyz[i], &bits, 4);
            }
            LOGR("mechpos %u %08X %.1f %.1f %.1f v %08X vt %08X ms %u", kernel::R32(obj + 0x28), kernel::R32(obj + 4),
                 xyz[0], xyz[1], xyz[2], kernel::R32(obj + 0x2B0), vt, clock_ms);
            // a player's 'Mech: its player's stats (owner +8, stats +0xEC, vtable 0x31C630, value i at +4+4i):
            // 1 friendly kills, 2 enemy kills, 5 deaths, 18 score
            if (vt == 0x31FCA0 && kernel::R32(obj + 0x28) < 0x80000000u && !(kernel::R32(obj + 4) & 0x10)) {
                const uint32_t owner = kernel::R32(obj + 8);
                const uint32_t stats = Readable(owner, 0xF0) ? kernel::R32(owner + 0xEC) : 0;
                if (Readable(stats, 0x70) && kernel::R32(stats) == 0x31C630)
                    LOGR("mechstats %u kills %d friendly %d deaths %d score %d ms %u", kernel::R32(obj + 0x28),
                         kernel::R32(stats + 4 + 2 * 4), kernel::R32(stats + 4 + 1 * 4), kernel::R32(stats + 4 + 5 * 4),
                         kernel::R32(stats + 4 + 18 * 4), clock_ms);
            }
            // a spawned enemy (local id): the parts a clone may lack (model +0xA8, +0xAC, ankles +0x4D0/+0x4D4,
            // behaviours +0x5A4, owner +8, team +0x90, spawner +0x148)
            if (vt == 0x31FCA0 && kernel::R32(obj + 0x28) >= 0x80000000u && slot % 4 == 1)
                LOGR("mechparts %u a8 %08X ac %08X 4d0 %08X 4d4 %08X 5a4 %08X 8 %08X 90 %08X 148 %08X 9b0 %08X",
                     kernel::R32(obj + 0x28), kernel::R32(obj + 0xA8), kernel::R32(obj + 0xAC), kernel::R32(obj + 0x4D0),
                     kernel::R32(obj + 0x4D4), kernel::R32(obj + 0x5A4), kernel::R32(obj + 8), kernel::R32(obj + 0x90),
                     kernel::R32(obj + 0x148), kernel::R32(obj + 0x9B0));
            // XBE_MECHDUMP: the first 0xA00 bytes of each 'Mech in play (not a switched-off template), to find which
            // fields change when it is hit, on each PC
            static const bool dump = std::getenv("XBE_MECHDUMP") != nullptr;
            if (dump && vt == 0x31FCA0 && !(kernel::R32(obj + 4) & 0x10) && Readable(obj, 0xA00)) {
                static const char* d = "0123456789ABCDEF";
                for (uint32_t half = 0; half < 0xA00; half += 0x500) {  // a log line holds 4 KB
                    std::string hex;
                    hex.reserve(0x500 * 2);
                    for (uint32_t i = half; i < half + 0x500; i++) {
                        const uint8_t c = kernel::G<uint8_t>(obj + i);
                        hex += d[c >> 4];
                        hex += d[c & 15];
                    }
                    LOGR("mechdump %u ms %u at %X %s", kernel::R32(obj + 0x28), clock_ms, half, hex.c_str());
                }
            }
            n++;
        }
    }
    LOGR("mechpos count %d ms %u", n, clock_ms);

    // the session's holders (objects this PC sends: session 0x3B5770, vector at +0x614/+0x618; holder +0 id, +4
    // object), and the peer count the builder loops over ([0x3C9BF0])
    const uint32_t session = kernel::R32(0x3B5770);
    if (!Readable(session, 0x61C) || kernel::R32(session) != 0x337100) return;
    const uint32_t h0 = kernel::R32(session + 0x614), h1 = kernel::R32(session + 0x618);
    if (!h0 || h1 < h0 || h1 - h0 > 4 * 1024) return;
    std::string line;
    char buf[64];
    for (uint32_t h = h0; h < h1; h += 4) {
        const uint32_t holder = kernel::R32(h);
        if (!Readable(holder, 0x148)) continue;
        const uint32_t obj = kernel::R32(holder + 4);
        const uint32_t oid = Readable(obj, 0x2C) ? kernel::R32(obj + 0x28) : 0;
        const uint32_t fl = Readable(obj, 0x2C) ? kernel::R32(obj + 4) : 0;
        std::snprintf(buf, sizeof(buf), " %u/%u/%X", kernel::R32(holder), oid, fl);
        line += buf;
    }
    LOGR("holders %u peers %u mode %u ms %u:%s", (h1 - h0) / 4, kernel::R32(0x3C9BF0), kernel::R32(session + 0x35C),
         clock_ms, line.c_str());
}
}  // namespace mechassault
