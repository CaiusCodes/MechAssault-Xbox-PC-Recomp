// The 'Mech walks and turns at the same speed at every frame rate (overnight audit, 2026-12-07).
//
// The frame clock (Rev 1 0x20400 and 0x204D0) keeps the frame's step in seconds (a double, 0x38D748 in Rev 1) and the
// game's time (0x38D758), and with them each in whole milliseconds, cut by the CRT's __ftol (0x1ED8CC): the step's
// (0x38D740) and the time's (0x38D750). The 'Mech's update (0xFEAD0 advances two of its animation players by it before
// reading the heading back) and a few others (0xEE650, 0xFC070, 0x161FB1, ...) step by the whole-millisecond number,
// so every frame drops its fraction of a millisecond: at the console's 30 fps 33 of 33.3 ms (1%), at 60 fps 16 of 16.7
// (4%), at 144 fps 6 of 6.94 (14%), at 240 4 of 4.17, uncapped 1 of 1.1-1.5. The step in seconds itself was exact at
// every rate (logged with the pad script's logd), but the walk and the stick's turn were not. Mission 1, Rev 1, a full
// right stick held 1 s from rest (tools-overnight/pads/turn_caps.txt, twice each) and a 3 s walk (walk_caps.txt):
//   fps cap            30     60    120    144    165    240   uncapped
//   turn before     122.4  116.2  115.0  103.4  115.9  110.4  93-104 degrees (165: 6.06 ms, 6 kept)
//   turn after      123.7  121.1  119.8  119.6  120.2  119.0  118.8
//   walk before      61.4   60.3   60.9   54.0   62.0   56.5   58.1
//   walk after       62.0   62.8   64.0   62.9-63.2  62.7-63.2  62.9  63.5
// (what is left of the spread is the 1 s hold seen as whole frames: at 30 fps up to 33 ms more of it).
//
// A [[hook]] (config/mechassault.toml) after each path of the clock, once both whole numbers are stored, makes the
// frame's whole milliseconds the change in the time's whole milliseconds instead: the fractions carry into the next
// frame, so the steps add up to the time that passed at any rate (the console's 30 fps had lost 0.3 ms a frame too).
// A change that does not fit (the time set back for a new level) keeps the game's own step. XBE_MS_CARRY=0 (tests)
// turns it off.
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "common/release.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

namespace mechassault { void GrinderPlusFrame(X86Context& ctx); }  // src/game/grinder_plus.cpp
namespace mechassault { void BotsFrame(X86Context& ctx); }        // src/game/bots.cpp

void MechAssaultWholeMs(X86Context& ctx, uint8_t*) {
    mechassault::GrinderPlusFrame(ctx);
    mechassault::BotsFrame(ctx);
    static const bool off = [] {
        const char* v = std::getenv("XBE_MS_CARRY");
        return v && std::strcmp(v, "0") == 0;
    }();
    if (off) return;
    static bool have = false;
    static int32_t last = 0;
    const mechassault::GameRelease& r = mechassault::Current();
    int32_t now = int32_t(kernel::R32(r.clock_ms));
    int32_t d = now - last;
    if (have && d >= 0 && d <= 250) kernel::W32(r.frame_ms, uint32_t(d));  // the clock caps a step at 0.2 s
    last = now;
    have = true;
}
