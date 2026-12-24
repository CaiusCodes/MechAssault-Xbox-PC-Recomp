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
#include <atomic>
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
void W(uint32_t at, float v) { kernel::W32(at, std::bit_cast<uint32_t>(v)); }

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

// The end of a leg turn (0xFF551, the 'Mech in esi, the turn's target in edx): the game puts the twist on the target
// and hands what the twist had left to the legs (the body, 'Mech +0xA0) as a turn rate (+0x84 and +0xC8, the rest over
// the frame's step plus the turn's own rate, +0x22C, 0 in every turn logged) that the body turns through over the next
// frame. So for the frame in between the view (legs + twist) is off by the rest: the camera, placed from it, swings
// round the 'Mech and back, 41 m behind it up to 2 m sideways (j 2026-12-24, keyboard and mouse: "jitter" pressing W+A
// and W+D quickly, or W, A, S, D in turn; Mission 1, 100 fps, a scripted W/A/S/D run: 193 one-frame jumps of the camera
// in 25 s, up to 1.9 m, at the end of each turn). The keys make many short turns at the full 720 degrees a second, so
// the last step leaves up to a frame's worth (7.2 degrees at 100 fps); a stick swept round turns slower and leaves less.
// The legs also come out turned more or less than the rest (the frame times differ), so the view kept a little of it
// (j 2026-12-07, F8 with the mouse still, W+A and W+D on a slope: 0.1 to 0.8 degrees at the end of each turn, 1.4 once,
// and 4 degrees over 12 s of them), and the game ran the end again on the following frames for what was left.
// Now the legs take the rest at once (+0x74, degrees) and the handed rate goes back to the turn's own, so the view does
// not move at all and the turn ends in one frame: the same run had no camera jump and the view stayed on -2.00 at every
// poll. For every 'Mech, so a controller's view and split screen players' cameras keep still too; the legs end where
// the game's way put them a frame later. XBE_SEAMLESS_TURN_END=0 (tests) keeps the game's way, and then, with mouse
// aim, player 1's next poll (src/common/mouse_aim.cpp) gives the twist back what the end turned the view;
// XBE_TURN_END_FIX=0 keeps the game's for both.
namespace mechassault {
uint32_t DirectLookMech();  // src/common/mouse_aim.cpp
}

namespace {
std::atomic<uint32_t> g_end_mech{0};
std::atomic<float> g_end_view{0};
}  // namespace

namespace mechassault {
// player 1's 'Mech's view (legs + twist, degrees) as it was before the end of a leg turn that came since the last
// call, for the mouse to keep; false when none came
bool TakeTurnEnd(uint32_t mech, float& view) {
    if (g_end_mech.load(std::memory_order_acquire) != mech || !mech) return false;
    view = g_end_view.load(std::memory_order_relaxed);
    g_end_mech.store(0, std::memory_order_release);
    return true;
}
}  // namespace mechassault

void MechAssaultTwistSnap(X86Context& ctx, uint8_t*) {
    static const bool all = Env("XBE_TWISTLOG", false), fix = Env("XBE_TURN_END_FIX", true);
    const uint32_t mech = ctx.esi, body = kernel::R32(mech + 0xA0);
    if (!body) return;
    const float twist = F(mech + 0x2B0), target = std::bit_cast<float>(ctx.edx);
    const float rest = Wrap180(twist - target), legs = F(body + 0x74);
    static const bool seam = Env("XBE_SEAMLESS_TURN_END", true);
    const float handed = F(body + 0x84), base = F(mech + 0x22C);
    if (seam && std::fabs(rest) <= 90.0f) {
        W(body + 0x74, Wrap180(legs + rest));
        W(body + 0x84, base);
        W(body + 0xC8, base);
    } else if (fix && mech == mechassault::DirectLookMech()) {
        g_end_view.store(legs + twist, std::memory_order_relaxed);
        g_end_mech.store(mech, std::memory_order_release);
    }
    if (!all && !(app::Get().diagnostics_log && std::fabs(rest) > 20.0f)) return;
    static int lines = 0;
    if (!all && ++lines > 100) return;
    LOGR("twist: the leg turn ends with the twist %.2f set to %.2f (%.2f), legs %.2f (turning %.1f, base %.1f), 'Mech %08X",
         twist, target, rest, legs, handed, base, mech);
}
