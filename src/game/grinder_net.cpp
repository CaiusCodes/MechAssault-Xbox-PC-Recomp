// mechassault-recomp: Grinder (game type 6, co-op against waves of enemy 'Mechs) over System Link and Online Play,
// up to 4 players (Rev 1). The game's own netcode almost covers it: the host runs the waves and every enemy, sends
// each new one to the other PCs (spawn message 21) and its movement (state message 17), and decides hits and deaths.
// It only offered Grinder on one console (Local Xbox), and a few things kept it from working over the network; the
// hooks below (config/mechassault.toml) put them right, and src/common/net_rate.cpp sends the enemies at their own
// rates. Tested with 2 and 4 copies on one PC (docs/GRINDER_NETWORK.md). Everything that changes what the game does
// is for Grinder only, except two fixes that only take steps the game takes elsewhere.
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
#include "cpu/x86_ops.h"
#include "game/bots.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault {
// a networked Grinder: the network session ([0x3B5770], vtable 0x337100, also the "net interface") is in game type 6
// (+0x354) in a mode that isn't Local Xbox (+0x35C, 2)
bool GrinderNetGame() {
    const uint32_t session = kernel::R32(0x3B5770);
    if (!session || !mem::IsCommitted(session + 0x35F) || kernel::R32(session) != 0x337100) return false;
    return kernel::R32(session + 0x354) == 6 && kernel::R32(session + 0x35C) != 2;
}
}  // namespace mechassault

// the New Game list (0x93A30) skips Grinder unless the session is Local Xbox (mode 2); true goes past the skip
// (on_true 0x93A52), so System Link's and Online Play's New Game lists offer it too, as their first entry
bool MechAssaultGrinderNetGate(X86Context&, uint8_t*) {
    return true;
}

// the AI behaviours' shared update (0x1A57D0) reads its 'Mech (+0x20) without a check: a behaviour (esi) without one
// skips its update (on_true 0x1A58C1), as the update does for a 'Mech it passes over. A safety net: with the paint
// fix below every behaviour has its 'Mech, but a half-made clone used to crash the joining PCs here.
bool MechAssaultGrinderAiGuard(X86Context& ctx, uint8_t*) {
    if (kernel::R32(ctx.esi + 0x20) != 0) return false;
    static int logged = 0;
    if (logged < 5) {
        logged++;
        LOGW("grinder: an AI behaviour (vtable %08X) has no 'Mech: its update skipped", kernel::R32(ctx.esi));
    }
    return true;
}

// the state message's handler (0x1CF1D0) takes an object that is no player's 'Mech by its id and first drops it from
// this PC's send list (0x1CF310 -> 0xCE820). The host gets its own state messages back, so in Grinder it stopped
// sending each enemy after its first update and the other PCs saw them stand still. In a networked Grinder a state
// for an object this PC runs (ebp; neither a puppet, 0x10000, nor another PC's, 0x20000) is left alone (on_true
// 0x1CF6F1 leaves the handler)
//
// (2026-12-19, every game) The handler then reads the object's scene node (0xF1950: +0xA0) without a check (0x1CF441):
// a state for an object without one (a forged message naming any object by its id: the one crash of a 1-hour fuzz run
// after the per-message checks) left the game. Such a state is dropped here too, as one for an object the handler
// doesn't find is; nothing between here and there gives the object a node, and a real game sends none, or the Xbox
// would stop as well.
bool MechAssaultGrinderOwnState(X86Context& ctx, uint8_t*) {
    if (!ctx.ebp) return false;
    if (kernel::R32(ctx.ebp + 0xA0) == 0) {
        static int logged = 0;
        if (logged < 5) {
            logged++;
            LOGW("net: a state message for an object without a scene node (vtable %08X): dropped", kernel::R32(ctx.ebp));
        }
        return true;
    }
    if (kernel::R32(ctx.ebp + 4) & 0x30000) return false;
    // and in a match with AI bots, a bot's 'Mech the host drives (src/game/bots.cpp)
    return mechassault::GrinderNetGame() || mechassault::bots::Drives(ctx.ebp);
}

// what an enemy's state message (17) also carries to the other PCs, in its byte +0x31. The game fills that byte only for
// a dying 'Mech (one of the bits 0x78 in the status byte +0x2E) and reads it only then. The defense message (13) and
// the damage message name a player's slot, so an enemy's shield never showed on a guest and its legs never limped
// (2026-12-31, from a player's report: issue #8)
constexpr uint8_t kEnemyState = 0x80;     // the byte holds the bits below
constexpr uint8_t kEnemyDefense = 0x01;   // its defense is on ('Mech +0x188 bit 3)
constexpr uint8_t kEnemyLeg = 0x02;       // the first leg is destroyed (+0x8A8)
constexpr uint8_t kEnemyOtherLeg = 0x04;  // and the other (+0x8A9)

// the host's side, at 0x1CD46C in the builder (0x1CD260): esi the 'Mech, the message at esp+0x0C
void MechAssaultEnemyStateSend(X86Context& ctx, uint8_t*) {
    const uint32_t mech = ctx.esi, msg = ctx.esp + 0x0C;
    if (kernel::G<uint8_t>(msg + 0x2E) & 0x78) return;  // dying: the byte is the game's
    uint8_t v = 0;
    if (kernel::G<uint16_t>(msg + 0x34) == 0) {  // not a player's (nor a bot's, which has a slot)
        v = kEnemyState;
        if (kernel::R32(mech + 0x188) & 0x08) v |= kEnemyDefense;
        if (kernel::G<uint8_t>(mech + 0x8A8)) v |= kEnemyLeg;
        if (kernel::G<uint8_t>(mech + 0x8A9)) v |= kEnemyOtherLeg;
    }
    kernel::G<uint8_t>(msg + 0x31) = v;
}

// a guest's side, at 0x1CF6CF in the handler (0x1CF1D0), past its test for a late message: esi the message, ebp the
// 'Mech. The defense goes through the game's own switch ('Mech vtable +0xAC, 0xFB090) as the defense message's handler
// does it, with "from the network" set so nothing is sent back; not while this PC's copy still recharges (+0x188 bit
// 2), when the switch only plays the refusal sound
void MechAssaultEnemyStateTake(X86Context& ctx, uint8_t*) {
    const uint32_t msg = ctx.esi, mech = ctx.ebp;
    const uint8_t v = kernel::G<uint8_t>(msg + 0x31);
    if ((kernel::G<uint8_t>(msg + 0x2E) & 0x78) || !(v & kEnemyState) || kernel::G<uint16_t>(msg + 0x34) != 0) return;
    if (!(kernel::R32(mech + 4) & 0x30000)) return;  // this PC runs it
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    ctx.ecx = mech;
    if ((kernel::CallGuest(ctx, 0x6EF90, {kernel::R32(0x3B3C24)}) & 0xFF) != 0 && kernel::R32(mech + 0x8C0) == 0) {
        kernel::G<uint8_t>(mech + 0x8A8) = (v & kEnemyLeg) != 0;
        kernel::G<uint8_t>(mech + 0x8A9) = (v & kEnemyOtherLeg) != 0;
        const uint32_t own = kernel::R32(mech + 0x188);
        const bool on = (v & kEnemyDefense) != 0;
        // type 0x16 has no defense: its switch is the self-destruct
        if (on != ((own & 0x08) != 0) && !(own & 0x04) && kernel::R32(mech + 0x4C0) != 0x16) {
            ctx.ecx = mech;
            kernel::CallGuest(ctx, kernel::R32(kernel::R32(mech) + 0xAC), {uint32_t(on), 1});
        }
    }
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
}

// the spawn message's handler clones the host's new enemy from the same template but skips one step of the host's
// spawner (0x12A4AD): a 'Mech clone (IsExactly 0x6EF90, MAMech [0x3B3C24]) gets the template's paint scheme (+0x9B0,
// e.g. "MP08", assigned with 0x14980), which names the model the level loaded. Without it the clone asks for a model
// that isn't there ("uller.node" for "uller_low_MP08.node"), its init fails and it stays hidden and half made. Taken
// here before the clone's init (0x1D0F14: esi the clone, edi the template)
void MechAssaultGrinderSpawnPaint(X86Context& ctx, uint8_t*) {
    const uint32_t clone = ctx.esi, tmpl = ctx.edi;
    if (!clone || !tmpl) return;
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = clone;
    const bool mech = (kernel::CallGuest(ctx, 0x6EF90, {kernel::R32(0x3B3C24)}) & 0xFF) != 0;
    if (mech) {
        ctx.ecx = clone;
        kernel::CallGuest(ctx, 0x14980, {kernel::R32(tmpl + 0x9B0)});
    }
    ctx.ecx = ecx;
}

// a kill report (net interface +0x28, 0x1CA1C0) credits a Grinder enemy's kill to the killer only on one console
// (0x1CA244, session mode 2); otherwise it only sends the kill message (24), and its handler (0x1D1660) does nothing
// when the one killed isn't a player. At 0x1D16AB (esi the session, edi the message, ebp the victim's player, ebx the
// killer's) the killer gets the enemy kill (stat 2, added with 0xF1340) on every PC the message reaches, the sender
// included; the host's score message (11) keeps the copies equal every 10 s anyway. The victim's player slot is the
// message's word +0x20, 0 for an enemy.
void MechAssaultGrinderKillCredit(X86Context& ctx, uint8_t*) {
    if (ctx.ebp || !ctx.ebx || !ctx.esi || !ctx.edi) return;
    if (kernel::R32(ctx.esi + 0x35C) == 2 || kernel::R32(ctx.esi + 0x354) != 6) return;
    if (kernel::G<uint16_t>(ctx.edi + 0x20) != 0) return;
    const uint32_t saved = ctx.ecx;
    ctx.ecx = ctx.ebx;
    kernel::CallGuest(ctx, 0xF1340, {2, 1});
    ctx.ecx = saved;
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

namespace dispatch {
uint32_t HostThunk(X86Func* fn);  // cpu/dispatch.cpp: a guest address that calls host code
X86Func* Find(uint32_t guest);
}

namespace {

// (2026-12-19) the message handler 0x1C9BE0 (handler table entry 6, 0x377078) takes the object its message names by
// id (+0x1C, the game's object table: 0xD4B80 ->+0xA8, 0x6D5E0) and then sets that object's +0x84 (0x18EE20) and
// more without checking it was found: a message naming an object this PC doesn't have (a forged one: the one stop of a
// 1-hour fuzz run after the checks above) wrote through a null pointer. The table entry is pointed at this guard,
// which runs the game's handler only when the object is there and otherwise drops the message (thiscall, one argument:
// the message; the handler always returns 0). Which objects exist is only known here, on the game's own thread, not
// where datagrams arrive.
constexpr uint32_t kHandler6 = 0x1C9BE0, kHandler6Entry = 0x377078;

void Handler6Guard(X86Context& ctx, uint8_t* base) {
    const uint32_t msg = kernel::R32(ctx.esp + 4);
    const uint32_t ecx = ctx.ecx, edx = ctx.edx;
    const uint32_t world = kernel::CallGuest(ctx, 0xD4B80, {});
    uint32_t object = 0;
    if (world && mem::IsCommitted(world + 0xAC) && kernel::R32(world + 0xA8) && mem::IsCommitted(msg + 0x2C)) {
        ctx.ecx = kernel::R32(world + 0xA8);
        object = kernel::CallGuest(ctx, 0x6D5E0, {kernel::R32(msg + 0x1C), 1});
    }
    ctx.ecx = ecx;
    ctx.edx = edx;
    if (!object) {
        static int logged = 0;
        if (logged < 5) {
            logged++;
            LOGW("net: a message (handler %08X) for object %08X, which this PC doesn't have: dropped", kHandler6,
                 mem::IsCommitted(msg + 0x20) ? kernel::R32(msg + 0x1C) : 0);
        }
        kernel::Return(ctx, 0, 1);
        return;
    }
    X86Func* f = dispatch::Find(kHandler6);
    X86_CALL_IN(kernel::R32(ctx.esp));
    f(ctx, base);
    X86_CALL_OUT();
}

}  // namespace

namespace mechassault {
// the guards above that sit in the game's message handler table, put in place once (from Staging, which every
// networked game passes through before its first in-game message)
void NetHandlerGuards() {
    if (kernel::R32(kHandler6Entry) != kHandler6 || !dispatch::Find(kHandler6)) return;
    kernel::W32(kHandler6Entry, dispatch::HostThunk(&Handler6Guard));
    LOGI("net: message handler %08X guarded (an object it names must exist)", kHandler6);
}
}  // namespace mechassault
