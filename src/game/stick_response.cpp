// The controller's sticks (F1 > Controls): the dead zone of each, how fast the right one turns and tilts, and the shape
// of its response. All of it at the game's own unless changed.
//
// The game reads a controller once a frame (Rev 1 0x28940): each stick axis is scaled to -1..1, zeroed inside a dead
// zone of 0.30 (0x3634E4) and the rest stretched back to 0..1, every axis by itself, and stored for the menus and the
// pilot alike. A [[hook]] just before that dead zone (0x28A17) does the whole step for a stick whose dead zone was
// changed, and the game's own is then skipped, so there is only ever one: a round dead zone, the travel outside it
// stretched to the full range in the direction the stick points. At 30%, the original, the game's code runs untouched.
//
// The right stick then goes through the game's curve, x^2 + max(0, |x| - 0.5)^2, and a ramp:
// - up and down (0x19DAC0): the result, turned over when Invert Y is Off, tilts the camera at up to 65 degrees a second
//   (0xEE5D0, its one call at 0x19DCE7). The hook before that call (0x19DCDF) scales it.
// - left and right (0x19DFB0): the player's control (0x19E1A0) hands it to the 'Mech (0xFC2A0), which turns at the
//   'Mech's own rate times that and allows no more than that rate. The hook in 0xFC2A0 scales the rate, limit included,
//   for the 'Mech the hook at 0x19E233 named, so computer players and other machines' 'Mechs keep theirs. The game's
//   slowing of the turn over a target is in the value already and stays in proportion.
// Both are integrated with the game's own time step, so a turn takes the same time at any frame rate.
//
// Response: the game carries a switch for each direction (0x3B5281, 0x3B5280, never set) that leaves the curve out;
// "Linear" sets both.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

namespace mechassault {
// settings.toml
uint32_t g_left_deadzone = 30, g_right_deadzone = 30;             // percent of the stick's travel, 0-40; 30 the game's
uint32_t g_stick_sensitivity_x = 100, g_stick_sensitivity_y = 100;  // percent, 25-300
uint32_t g_stick_invert_y = 0;                                    // 0 as the profile's Invert Y Axis, 1 off, 2 on
uint32_t g_stick_response = 0;                                    // 0 the game's curve, 1 linear

constexpr uint32_t kGameDeadzone = 30;

// a stick (x, y each -1..1) past a round dead zone, stretched to the full range; also what F1 > Controls draws. An
// axis keeps its own full travel (a keyboard's diagonal is 1, 1)
void ShapeStick(uint32_t percent, float& x, float& y) {
    const float zone = float(std::min(percent, 40u)) / 100.0f;
    if (percent == kGameDeadzone) {  // the game's own: each axis by itself
        auto axis = [&](float v) { return std::fabs(v) <= zone ? 0.0f : std::copysign((std::fabs(v) - zone) / (1 - zone), v); };
        x = axis(x);
        y = axis(y);
        return;
    }
    const float size = std::sqrt(x * x + y * y);
    if (size <= zone) {
        x = y = 0;
        return;
    }
    if (size >= 1.0f) return;
    const float scale = (size - zone) / (1.0f - zone) / size;
    x *= scale;
    y *= scale;
}

// how far the mouse's stand-in for the right stick must push it to get past its dead zone (mouse_aim.cpp)
float RightDeadzone() { return float(std::min(g_right_deadzone, 40u)) / 100.0f; }
}  // namespace mechassault

namespace {

// the 'Mech player control is steering just now, and its turn's scale
uint32_t g_turning = 0;
float g_turn_scale = 1.0f;

float Percent(uint32_t p) { return float(std::clamp(p, 25u, 300u)) / 100.0f; }

float ReadF(uint32_t va) {
    const uint32_t bits = kernel::R32(va);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}
void WriteF(uint32_t va, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    kernel::W32(va, bits);
}

}  // namespace

// 0x28A17: esi the axis (left x, y, right x, y), edi + 0xA its controller's four as int16; true: [esp + 0x10] holds the
// finished value
bool MechAssaultStickDeadzone(X86Context& ctx, uint8_t*) {
    using namespace mechassault;
    if (ctx.esi > 3) return false;
    const uint32_t percent = ctx.esi < 2 ? g_left_deadzone : g_right_deadzone;
    if (percent == kGameDeadzone) return false;
    const uint32_t stick = ctx.edi + 0xA + (ctx.esi & 2) * 2;
    float x = float(int16_t(kernel::R16(stick))) / 32767.0f, y = float(int16_t(kernel::R16(stick + 2))) / 32767.0f;
    ShapeStick(percent, x, y);
    WriteF(ctx.esp + 0x10, std::clamp((ctx.esi & 1) ? y : x, -1.0f, 1.0f));
    return true;
}

// 0x19DCDF: [esp + 4] the tilt about to be added, esi the pilot's input (its +0x39C the profile's Invert Y Axis)
void MechAssaultStickPitch(X86Context& ctx, uint8_t*) {
    using namespace mechassault;
    // the curve's switches follow the setting here, once a frame while a 'Mech is driven
    const uint8_t linear = g_stick_response == 1 ? 1 : 0;
    kernel::G<uint8_t>(ByRelease(0x3B5280, 0x389410)) = linear;
    kernel::G<uint8_t>(ByRelease(0x3B5281, 0x389411)) = linear;
    float scale = Percent(g_stick_sensitivity_y);
    if (g_stick_invert_y) {
        const bool inverted = kernel::G<uint8_t>(ctx.esi + 0x39C) != 0;
        if (inverted != (g_stick_invert_y == 2)) scale = -scale;
    }
    if (scale != 1.0f) WriteF(ctx.esp + 4, ReadF(ctx.esp + 4) * scale);
}

// 0x19E233: esi the pilot's input, its +0xC the 'Mech it drives
void MechAssaultStickTurn(X86Context& ctx, uint8_t*) {
    g_turn_scale = Percent(mechassault::g_stick_sensitivity_x);
    g_turning = g_turn_scale != 1.0f ? kernel::R32(ctx.esi + 0xC) : 0;
}

// 0xFC2DB: esi the 'Mech, [esp + 0x10] the rate it may turn at, degrees a second (its limit, then times the stick)
void MechAssaultStickTurnRate(X86Context& ctx, uint8_t*) {
    if (!g_turning || ctx.esi != g_turning) return;
    g_turning = 0;
    WriteF(ctx.esp + 0x10, ReadF(ctx.esp + 0x10) * g_turn_scale);
}
