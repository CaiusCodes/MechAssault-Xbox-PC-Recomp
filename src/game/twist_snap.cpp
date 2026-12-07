// A log of the end of the 'Mech's leg turn, for the "snap back 180 degrees" j saw once at the start of Mission 1 (his
// test of 5744a53, 2026-12-07: the view turned 164 degrees in one frame, the twist 180, the legs 16, the mouse still).
//
// While a 'Mech walks, its leg turn (Rev 1 0xFF3B0) brings the legs round under the torso: the torso's twist from the
// legs ('Mech +0x2B0) runs to the turn's target (+0x230: 0 walking forward, 180 backward, -90 and 90 sideways) as the
// legs come round, the view holding still, and once it gets there the function stores the target in the twist (0xFF551,
// mov [esi+0x2B0], edx) and sets the legs to match. Scripted runs (walking, backing, strafing, with the torso turned up
// to 180 degrees by the mouse, during and after Mission 1's opening) never moved the view there or anywhere else; this
// store is the one place the game sets the twist outright while walking, so it is logged: with diagnostics_log, each
// store that moves the twist more than 20 degrees; with XBE_TWISTLOG=1 (tests), every one.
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
