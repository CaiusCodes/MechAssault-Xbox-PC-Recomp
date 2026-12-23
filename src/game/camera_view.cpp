// The third-person camera's distance and height, and the camera shake (F1 > Camera), each a percent of the game's own.
//
// The camera behind a 'Mech is a MACameraThird (Rev 1 vtable 0x31E5A0, made by 0xEF5A0), the "controller" that
// src/common/mouse_aim.cpp tilts. As a 'Mech gets its camera, 0xEF280 gives it the 'Mech's own view: the point it looks
// at, relative to the 'Mech (+0x130 x, +0x134 up, +0x138 forward, metres), the distance back from it (+0x158) and how
// far the view may tilt up (+0x170), from a table by 'Mech (0x11C140), and half the distance in a half-width split
// screen. Every frame 0xEE7E0 puts the camera there: the elevation (+0x150) and the distance give the place behind the
// 'Mech, the pitch (+0x178) moves it up and down around the point, looking up draws it in toward 12 m (0x374A54), then a
// ray from the point (and one from the 'Mech) to that place stops it short of terrain and buildings, moving in and out at
// the "terrain push speed" (+0x168), and it is kept 2 m above the ground.
//
// So the settings scale the game's own numbers for the length of that update, and put them back after it: collision,
// the easing and the ground all work on the new place, the view keeps its direction (no field of view involved), and at
// 100% nothing is written. Only this camera does it: cutscenes, scripted cameras (MACameraPan, MACameraSpiral) and the
// menus' previews are other classes. Each split screen player has a camera, with a distance and height of its own.
//
// Shake: explosions, big footfalls, landings and collapsing buildings carry a "Camera Shake" modifier
// (MAModSubObjectCamShake, vtable 0x32B608) whose update, 0x15C480, moves every player camera by a random offset of up
// to its "Max Offset" (+0xF8, metres) on each axis while it runs, and starts the rumble. The setting scales that offset;
// the random numbers drawn, the rumble and everything else stay the same, so nothing in play changes.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

namespace mechassault {
// settings.toml, percent of the game's own; player 2's are the second split screen player's
uint32_t g_camera_distance = 100, g_camera_height = 100;
uint32_t g_camera_distance_2 = 100, g_camera_height_2 = 100;
uint32_t g_camera_shake = 100;
void FirstPersonCamera(X86Context& ctx, uint32_t cam);  // first_person.cpp
}  // namespace mechassault

namespace {

constexpr uint32_t kFocusUp = 0x134, kDistance = 0x158, kShakeOffset = 0xF8;
// the distance looking up draws the camera in to, metres (12)
#define kLookUpDistance (mechassault::ByRelease(0x374A54, 0x34BE28))

float ReadF(uint32_t va) {
    uint32_t bits = kernel::R32(va);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}
void WriteF(uint32_t va, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    kernel::W32(va, bits);
}

// the game's own numbers while an update runs on the changed ones
struct Saved {
    uint32_t camera = 0, distance = 0, up = 0, look_up = 0;
} g_saved;

struct SavedShake {
    uint32_t modifier = 0, offset = 0;
} g_shake;

}  // namespace

// 0xEE7E0, the third-person camera's update begins: ecx the camera
void MechAssaultCameraBegin(X86Context& ctx, uint8_t*) {
    using namespace mechassault;
    g_saved.camera = 0;
    const uint32_t cam = ctx.ecx;
    const bool second = kernel::R32(cam + 8) != kernel::R32(Current().pilot);
    const float d = float(std::clamp(second ? g_camera_distance_2 : g_camera_distance, 50u, 200u)) / 100.0f;
    const float h = float(std::clamp(second ? g_camera_height_2 : g_camera_height, 50u, 150u)) / 100.0f;
    if (d == 1.0f && h == 1.0f) return;
    g_saved = {cam, kernel::R32(cam + kDistance), kernel::R32(cam + kFocusUp), kernel::R32(kLookUpDistance)};
    WriteF(cam + kDistance, ReadF(cam + kDistance) * d);
    WriteF(cam + kFocusUp, ReadF(cam + kFocusUp) * h);
    // looking up from closer in must not push the camera out again
    if (d < 1.0f) WriteF(kLookUpDistance, ReadF(kLookUpDistance) * d);
}

// 0xEF26B, its one way out: esi the camera
void MechAssaultCameraEnd(X86Context& ctx, uint8_t*) {
    if (g_saved.camera) {
        kernel::W32(g_saved.camera + kDistance, g_saved.distance);
        kernel::W32(g_saved.camera + kFocusUp, g_saved.up);
        kernel::W32(kLookUpDistance, g_saved.look_up);
        g_saved.camera = 0;
    }
    mechassault::FirstPersonCamera(ctx, ctx.esi);
}

// 0x15C4CE, a camera shake that is running: esi the modifier
void MechAssaultShakeBegin(X86Context& ctx, uint8_t*) {
    g_shake.modifier = 0;
    static const bool log = std::getenv("XBE_SHAKELOG") != nullptr;
    if (log) {
        static uint32_t last = 0;
        if (last != ctx.esi) LOGR("shake: modifier %08X, up to %.3f m, at %u%%", ctx.esi, ReadF(ctx.esi + kShakeOffset),
                              std::min(mechassault::g_camera_shake, 100u));
        last = ctx.esi;
    }
    const uint32_t percent = std::min(mechassault::g_camera_shake, 100u);
    if (percent == 100) return;
    g_shake = {ctx.esi, kernel::R32(ctx.esi + kShakeOffset)};
    WriteF(ctx.esi + kShakeOffset, ReadF(ctx.esi + kShakeOffset) * float(percent) / 100.0f);
}

// 0x15C5AB and 0x15C746, its ways out
void MechAssaultShakeEnd(X86Context&, uint8_t*) {
    if (g_shake.modifier) kernel::W32(g_shake.modifier + kShakeOffset, g_shake.offset);
    g_shake.modifier = 0;
}
