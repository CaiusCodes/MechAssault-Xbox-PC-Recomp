// The torso no longer flips round 180 degrees when the 'Mech is told to walk the opposite way (j's report, v0.7.1: "my
// character will randomly whip around 180 degrees"; caught with F8 in j's test of 28f3d3d, 2026-12-07, three times).
//
// While a 'Mech walks, its leg turn (Rev 1 0xFF3B0) brings the legs round under the torso: the torso's twist from the
// legs ('Mech +0x2B0) runs to the turn's target (+0x230: 0 walking forward, 180 backward, -90 and 90 sideways; the last
// one +0x234) as the legs come round, the view holding still. It ends the turn once the twist has reached the target:
// (previous target - twist) * wrap(target - twist) <= 0 (0xFF488-0xFF49B, then a second test to 0xFF4C6), after which
// it stores the target in the twist (0xFF551). When the new target is the opposite of the last one (forward to back,
// left to right) and the twist is a hair off the last target, wrap(target - twist) is -179.x on one side, the product
// is negative and the turn reads as done before it began: the twist jumps 180 degrees in one frame, the legs stay, and
// the view whips round (j's log: twist -0.45, S pressed, twist 180.00 the next frame, view +172). With a controller at
// rest the twist sits exactly on the target (the product is 0 and the test fails), so it shows mostly with mouse look,
// which moves the twist a fraction of a degree every frame; a right stick held while reversing does it too.
//
// A [[hook]] on the first test's jump (0xFF49B, jp to the turn's going-on path at 0xFF55C, the 'Mech in esi): when the
// twist is more than 90 degrees from the target the turn cannot have ended, so the jump is taken and the legs come
// round at the game's own rate, as for any other turn. XBE_LEG_TURN_FIX=0 (tests) keeps the game's test. With
// diagnostics_log each one is logged (and with XBE_TWISTLOG=1, every end of a turn: 0xFF551).
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "app/app.h"  // diagnostics_log
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

namespace {

bool Env(const char* name, bool otherwise) {
    const char* v = std::getenv(name);
    return v ? std::strcmp(v, "0") != 0 : otherwise;
}

float F(uint32_t at) { return std::bit_cast<float>(kernel::R32(at)); }

float Wrap180(float a) {
    a = std::fmod(a, 360.0f);
    if (a > 180.0f) a -= 360.0f;
    if (a <= -180.0f) a += 360.0f;
    return a;
}

}  // namespace

void MechAssaultLegTurnDone(X86Context& ctx, uint8_t*) {
    static const bool on = Env("XBE_LEG_TURN_FIX", true);
    if (ctx.pf) return;  // the game goes on turning anyway
    const uint32_t mech = ctx.esi;
    const float twist = F(mech + 0x2B0), target = F(mech + 0x230);
    const float rest = Wrap180(twist - target);
    if (std::fabs(rest) <= 90.0f) return;  // a turn that has got there
    if (on) ctx.pf = 1;
    static int lines = 0;
    if (app::Get().diagnostics_log && lines < 100) {
        lines++;
        LOGR("twist: the leg turn misread as done (twist %.2f, target %.2f, before %.2f)%s", twist, target,
             F(mech + 0x234), on ? ": it goes on" : "");
    }
}

void MechAssaultTwistSnap(X86Context& ctx, uint8_t*) {
    static const bool all = Env("XBE_TWISTLOG", false);
    const uint32_t mech = ctx.esi, body = kernel::R32(mech + 0xA0);
    const float twist = F(mech + 0x2B0), target = std::bit_cast<float>(ctx.edx);
    const float rest = Wrap180(twist - target);
    if (!all && !(app::Get().diagnostics_log && std::fabs(rest) > 20.0f)) return;
    static int lines = 0;
    if (!all && ++lines > 100) return;
    LOGR("twist: the leg turn ends with the twist %.2f set to %.2f (%.2f), legs %.2f, 'Mech %08X", twist, target, rest,
         body ? F(body + 0x74) : 0.0f, mech);
}
