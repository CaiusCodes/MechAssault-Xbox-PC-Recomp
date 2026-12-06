// Jump jets lift a 'Mech as high at any frame rate as at the console's 30 fps (overnight audit, 2026-12-07).
//
// While a 'Mech's jets burn, its update (Rev 1 0xFF080, 2002 0xF3490) adds the jets' thrust times the frame's step to
// the body's vertical speed (+0x554 * +0x51C, 112 units/s^2 on Mission 1's 'Mech, against the physics' gravity of 100).
// On the first frame of a burn the 'Mech still stands on the ground, which takes that frame's gravity, so the burn
// starts with the thrust's whole step as a kick: 3.7 units/s at the console's 30 fps, 1.9 at 60, 0.5 at 240. Everything
// after it gains 12 units/s^2 whatever the rate, so the kick alone set how high a hop went (a 1.5 s hold on Mission 1,
// with the whole-ms clock fix, tools-overnight/pads/hop_caps.txt): 15.6 at 30 fps, 13.9 at 60, 12.9 at 144, 12.7 at
// 240 and uncapped. (Before that fix the physics' gravity ran on the frame's whole milliseconds and the thrust on the
// exact step, so the truncation added lift instead: 16.5 at 30, 17.5 at 60, 18.7 at 165, 20 to 25.5 at 144 and 240.)
//
// A [[hook]] on the fadd that adds the thrust (config/mechassault.toml), with thrust * dt in st0, the frame's step as a
// float at [esp+0x0C] and the old vertical speed at [esp+0x18]: on a burn's first frame from standing (the speed exactly
// 0, as the ground leaves it; a 'Mech the ceiling holds at 0 in the air is in a burn already) the frame adds the kick a
// 30 fps frame would have, thrust / 30. Frames slower than 30 fps keep their own. XBE_JET_KICK=0 (tests) turns it off,
// XBE_JETLOG=1 logs each burning frame.
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

namespace {
constexpr float kConsoleStep = 1.0f / 30;  // the console's frame: CreateDevice asks for a present every second blank

bool Env(const char* name, bool otherwise) {
    const char* v = std::getenv(name);
    return v ? std::strcmp(v, "0") != 0 : otherwise;
}

// the 'Mechs burning in the last frames: a burn whose 'Mech did not burn the frame before is new
struct Burn {
    uint32_t mech = 0;
    int32_t ms = 0;  // the game's time, whole milliseconds, of the last burning frame
};
Burn g_burns[16];
}  // namespace

void MechAssaultJetKick(X86Context& ctx, uint8_t*) {
    static const bool on = Env("XBE_JET_KICK", true), log = Env("XBE_JETLOG", false);
    const mechassault::GameRelease& r = mechassault::Current();
    int32_t now = int32_t(kernel::R32(r.clock_ms)), step = int32_t(kernel::R32(r.frame_ms));
    Burn* b = nullptr;
    for (Burn& e : g_burns)
        if (e.mech == ctx.esi) b = &e;
    if (!b) {  // the oldest goes
        b = &g_burns[0];
        for (Burn& e : g_burns)
            if (e.ms < b->ms || !e.mech) b = &e;
        b->mech = ctx.esi;
        b->ms = now - 1000000;
    }
    int32_t gap = now - b->ms;
    bool fresh = gap < 0 || gap > step + 1;
    b->ms = now;
    float dt = std::bit_cast<float>(kernel::R32(ctx.esp + 0x0C));
    float vy = std::bit_cast<float>(kernel::R32(ctx.esp + 0x18));
    double kick = ctx.st[ctx.top & 7];  // thrust * dt
    float add = 0;
    if (on && fresh && vy == 0.0f && dt > 0 && dt < kConsoleStep) add = float(kick * (kConsoleStep / dt - 1));
    if (add != 0) kernel::W32(ctx.esp + 0x18, std::bit_cast<uint32_t>(vy + add));
    if (log)
        LOGR("jets %08X: time %d step %d dt %.5f vy %.4f thrust*dt %.4f%s%s", ctx.esi, now, step, dt, vy, kick,
             fresh ? " new burn" : "", add != 0 ? " +30 fps kick" : "");
}
