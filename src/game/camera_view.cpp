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
// Over the shoulder (F1 > Camera; first_person.cpp says who looks from it): the same way, with the point beside the
// 'Mech's head instead of above it, by the camera's own x (+0x130, which the game leaves at 0), and the camera closer and
// lower. The rays go from that point and from the 'Mech, so walls and ground work beside it as behind it. The place comes
// from the 'Mech's own size, and all of it moves over 0.3 s when a player changes view or shoulder.
//
// Shake: explosions, big footfalls, landings and collapsing buildings carry a "Camera Shake" modifier
// (MAModSubObjectCamShake, vtable 0x32B608) whose update, 0x15C480, moves every player camera by a random offset of up
// to its "Max Offset" (+0xF8, metres) on each axis while it runs, and starts the rumble. The setting scales that offset;
// the random numbers drawn, the rumble and everything else stay the same, so nothing in play changes.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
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
uint32_t g_shoulder_distance = 100, g_shoulder_distance_2 = 100;  // over the shoulder, of that view's own
uint32_t g_camera_shake = 100;
uint32_t g_shoulder_left = 0, g_shoulder_left_2 = 0;  // over the shoulder (first_person.cpp): 1 the left one
void FirstPersonCamera(X86Context& ctx, uint32_t cam);  // first_person.cpp
uint32_t ShoulderMech(uint32_t cam, bool second);       // first_person.cpp: the 'Mech it looks over the shoulder of, or 0
}  // namespace mechassault

namespace {

constexpr uint32_t kFocusSide = 0x130, kFocusUp = 0x134, kFocusAhead = 0x138, kElevation = 0x150, kElevationTo = 0x154,
                   kDistance = 0x158, kShakeOffset = 0xF8;
constexpr uint32_t kTall = 0xE0;                       // 'Mech: its height, metres
#define kWide (mechassault::ByRelease(0x608, 0x604))  // 'Mech: half its width
// over the shoulder, metres: the point the camera looks past is this far outside the 'Mech's side and at this much of its
// height, and the camera this far behind it, raised by degrees that leave the crosshair level when the stick's pitch is 0
constexpr float kBeside = 1.3f, kUp = 0.88f, kBackLeast = 14.0f, kBackTall = 0.55f, kOverShoulder = 5.5f;
constexpr float kBlend = 0.3f;  // seconds from one view to the other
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
constexpr uint32_t kFields[] = {kFocusSide, kFocusUp, kFocusAhead, kElevation, kElevationTo, kDistance};
struct Saved {
    uint32_t camera = 0, field[std::size(kFields)] = {}, look_up = 0;
    bool elevation = false;  // changed too
} g_saved;

// over the shoulder, for each player: how far the camera has come from the original's place (0) to the shoulder's (1),
// and from the left (-1) to the right (1)
struct Shoulder {
    uint32_t camera = 0;
    float in = 0, side = 1, tall = 0, wide = 0;
    std::chrono::steady_clock::time_point at{};
} g_shoulder[2];

float Toward(float v, float to, float step) { return v < to ? std::min(v + step, to) : std::max(v - step, to); }
float Smooth(float t) { return t * t * (3 - 2 * t); }

struct SavedShake {
    uint32_t modifier = 0, offset = 0;
} g_shake;

}  // namespace

// 0xEE7E0, the third-person camera's update begins: ecx the camera
void MechAssaultCameraBegin(X86Context& ctx, uint8_t*) {
    using namespace mechassault;
    g_saved.camera = 0;
    const uint32_t cam = ctx.ecx;
    const bool second = kernel::R32(cam + 8) != LocalPilot(0);  // a LAN guest's own player is not the match's first
    auto percent = [](uint32_t v, uint32_t most) { return float(std::clamp(v, 50u, most)) / 100.0f; };
    const float d = percent(second ? g_camera_distance_2 : g_camera_distance, 200);
    const float over_d = percent(second ? g_shoulder_distance_2 : g_shoulder_distance, 200);
    const float h = percent(second ? g_camera_height_2 : g_camera_height, 150);

    Shoulder& s = g_shoulder[second];
    const uint32_t mech = ShoulderMech(cam, second);
    const float over = mech ? 1.0f : 0.0f;
    const float left = (second ? g_shoulder_left_2 : g_shoulder_left) ? -1.0f : 1.0f;
    const auto now = std::chrono::steady_clock::now();
    const float passed = std::chrono::duration<float>(now - s.at).count();
    if (s.camera != cam || passed > 0.5f) s = {cam, over, left};
    s.at = now;
    if (s.in == 0) s.side = left;  // comes in at the side picked, not across from the last one
    s.in = Toward(s.in, over, passed / kBlend);
    s.side = Toward(s.side, left, 2 * passed / kBlend);
    if (mech) {
        s.tall = ReadF(mech + kTall), s.wide = ReadF(mech + kWide);
        if (!(s.tall > 1 && s.tall < 40)) s.tall = 11;
        if (!(s.wide > 0.2f && s.wide < 12)) s.wide = 4;  // a pilot on foot 0.35
    }
    if (d == 1.0f && h == 1.0f && s.in == 0) return;

    g_saved.camera = cam;
    for (size_t i = 0; i < std::size(kFields); i++) g_saved.field[i] = kernel::R32(cam + kFields[i]);
    g_saved.look_up = kernel::R32(kLookUpDistance);
    g_saved.elevation = s.in > 0;
    const float own = ReadF(cam + kDistance);
    auto blend = [&](uint32_t field, float to, float scale = 1.0f) {  // scale: of the original's own
        const float from = ReadF(cam + field) * scale;
        WriteF(cam + field, from + (to - from) * Smooth(s.in));
    };
    blend(kDistance, (kBackLeast + s.tall * kBackTall) * over_d, d);
    blend(kFocusUp, s.tall * kUp * h, h);
    if (s.in > 0) {
        blend(kFocusSide, (s.wide + kBeside) * std::sin(s.side * 1.5707963f));
        blend(kFocusAhead, 0);
        blend(kElevation, kOverShoulder);
        WriteF(cam + kElevationTo, ReadF(cam + kElevation));
    }
    // looking up from closer in must not push the camera out again
    const float closer = own > 0 ? ReadF(cam + kDistance) / own : 1.0f;
    if (closer < 1.0f) WriteF(kLookUpDistance, ReadF(kLookUpDistance) * closer);
}

// 0xEF26B, its one way out: esi the camera
void MechAssaultCameraEnd(X86Context& ctx, uint8_t*) {
    if (g_saved.camera) {
        for (size_t i = 0; i < std::size(kFields); i++)
            if (g_saved.elevation || (kFields[i] != kElevation && kFields[i] != kElevationTo))
                kernel::W32(g_saved.camera + kFields[i], g_saved.field[i]);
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
