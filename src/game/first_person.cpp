// The views (F1 > Camera > View; the original by default), for each split screen player by itself: which one a player
// looks from, and the first-person one, the camera at the 'Mech's head. V or a controller's D-pad up (nothing in the
// game's own play) goes through them. The one over the shoulder is in src/game/camera_view.cpp; C or D-pad left and
// right, unused in play as well, picks its shoulder.
//
// First person stays the game's own MACameraThird (src/game/camera_view.cpp): its update (0xEE7E0) runs as always, with its
// distance, walls and ground, and at its end the camera is put at the 'Mech's cockpit window, looking where the 'Mech
// aims. So everything that asks the camera keeps working: the crosshair's ray, the targeting, the HUD, the sound (at the
// 'Mech), and going back at any moment. Cutscenes, menus and scripted cameras are other classes and never change. A
// 'Mech going down is seen from outside, as ever.
//
// The eye: every 'Mech's model has its cockpit glass as a node of its own ("atl_glass", "mad_glass", "Own_glass" ...),
// whose bounding sphere the game keeps up to date with the skeleton. The eye is the front of that sphere, so it turns
// with the torso and moves with the walk; the horizon stays level. The Elemental has none: its eye is at the top of the
// front of its "Torso" (not of the whole model, whose sphere takes in the dust of its steps and grows to 20 m as it
// walks). first_person_sway is how much of the walk's sway shows: 100 all of it (an Atlas's head goes
// up and down by a metre), 0 none.
//
// Aim: the targeting computer (vtable 0x334F50, update 0x1A02A0) casts a ray from the camera through the crosshair's
// place on the screen (half the width, 0.35 of the height) and the weapons fire at what it hits, so shots go where the
// crosshair is from any camera (measured: within 3 m of it from 60 to 250 m, in both views). The view is tilted so that
// the crosshair looks level when the stick's pitch is 0. The ray starts as far ahead of the camera as the 'Mech is from
// it, to pass the 'Mech by; from the head that would pass by what stands right in front, so there it starts at the eye.
//
// The own 'Mech: the scene is drawn by walking its nodes once for each camera (0x50090: a node, the camera). The
// player's own model is passed by in that walk, for their own first-person camera only: the other player and the
// shadows keep it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "app/app.h"
#include "common/app_build.h"
#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "core/input.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault {
bool OriginalOn();  // src/game/original.cpp
uint32_t g_view = 0, g_view_2 = 0;  // view, view_2, each player's: 0 the original, 1 the cockpit, 2 over the shoulder
uint32_t g_first_person_sway = 50;  // first_person_sway, percent
extern uint32_t g_shoulder_left, g_shoulder_left_2;  // camera_view.cpp
bool InPlay();                                       // campaign.cpp
}  // namespace mechassault

namespace {

using kernel::R32;
using mechassault::ByRelease;
using Clock = std::chrono::steady_clock;

#define kLookAt ByRelease(0x57D10, 0x56850)       // thiscall (scene camera; point)
#define kSession ByRelease(0x1CB280, 0x1B0600)    // cdecl () -> the network session
#define kSessionPad ByRelease(0x368, 0x364)       // session: player 1's pad
#define kPlayMenu ByRelease(0x311D68, 0x2F0778)   // the vtable of the menu that is up in play
#define kDown ByRelease(0x8C0, 0x8BC)             // 'Mech: it is going down (0xFB7C0 sets it; 2002: 0xEFBF0)

constexpr float kRad = 0.0174532925f;
constexpr float kCrosshairUp = 5.5f;  // degrees the crosshair is above the picture's middle
// How far ahead of the 'Mech's middle the eye goes at most, metres. A 'Mech stops with its middle 4.7 m (Cougar) to 7.8 m
// (Atlas) from a wall, and the picture starts 1 m ahead of the eye, so no eye looks through a wall it stands at. Some
// windows are further out (Catapult 6.6 m); the own 'Mech is not in the picture, so nothing shows the difference.
constexpr float kMostAhead = 3.3f;
constexpr float kSettle = 0.7f;  // seconds the eye's steady place takes to follow the skeleton (the walk's sway is around it)

float F(uint32_t va) {
    const uint32_t bits = R32(va);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}
uint32_t B(float v) {
    uint32_t b;
    std::memcpy(&b, &v, 4);
    return b;
}
bool Ok(uint32_t va, uint32_t size) {
    return va >= 0x10000 && !(va & 3) && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1);
}

struct V3 {
    float x = 0, y = 0, z = 0;
};
V3 Read(uint32_t va) { return {F(va), F(va + 4), F(va + 8)}; }
uint32_t Put(uint32_t va, const V3& p) {
    kernel::W32(va, B(p.x));
    kernel::W32(va + 4, B(p.y));
    kernel::W32(va + 8, B(p.z));
    return va;
}

uint32_t CallThis(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}

// scene nodes (vtable 0x30C028 and its kin): the children's vector, the name, the bounding sphere (world), the matrix
constexpr uint32_t kChildren = 0x08, kName = 0x20, kSphere = 0xD8, kPlace = 0x140, kNodeSize = 0x150;

// the node's name ends in this, or (whole) is this, in any case
bool Named(uint32_t node, std::string_view name, bool whole) {
    const uint32_t at = R32(node + kName), end = R32(node + kName + 4), size = uint32_t(name.size());
    if (at < 0x10000 || end < at + size || end - at > 64 || !mem::IsCommitted(at) || !mem::IsCommitted(end - 1)) return false;
    if (whole && end - at != size) return false;
    for (uint32_t i = 0; i < size; i++)
        if ((kernel::G<uint8_t>(end - size + i) | 0x20) != (name[i] | 0x20)) return false;
    return true;
}

uint32_t Find(uint32_t node, std::string_view name, bool whole, int depth = 0) {
    if (!Ok(node, kNodeSize)) return 0;
    if (Named(node, name, whole)) return node;
    const uint32_t first = R32(node + kChildren), last = R32(node + kChildren + 4);
    if (depth >= 16 || last <= first || last - first > 4096 || !Ok(first, last - first)) return 0;
    for (uint32_t c = first; c < last; c += 4)
        if (const uint32_t found = Find(R32(c), name, whole, depth + 1)) return found;
    return 0;
}

struct View {
    uint32_t camera = 0, scene_camera = 0;  // the MACameraThird and the camera of the scene it moves; 0 the original view
    uint32_t mech = 0, model = 0;
    uint32_t part = 0, part_name = 0;  // the node the eye is at, and its name's place (another there: look again)
    bool glass = false;                // it is the cockpit's glass
    float yaw = 0;  // of the last update, degrees: the view the skeleton was last posed for
    V3 steady;      // the eye from the 'Mech's place without the walk's sway: right, up, ahead
    Clock::time_point at{};  // of the last update; none yet: steady is not set
};
View g_views[2];
bool g_any = false;              // one of them is on
Clock::time_point g_moved[2]{};  // when each player's camera last moved: not in a cutscene
int g_first_pad = 0;             // player 1's pad, while there is a second player
Clock::time_point g_menu_up{};   // when a menu last had its update
std::atomic<long long> g_menu_up_ms{0};  // the same, for the input threads (steady clock, milliseconds)

long long Since(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}

// the 'Mech a camera follows, or 0 while it is going down
uint32_t MechOf(uint32_t cam) {
    const uint32_t pilot = R32(cam + 8);
    if (!Ok(pilot, 0x14)) return 0;
    const uint32_t mech = R32(pilot + 0x10);
    if (!Ok(mech, 0x8C4) || R32(mech) != mechassault::Current().mech_vtable) return 0;
    return R32(mech + kDown) ? 0 : mech;
}

uint32_t ViewNow(bool second) {
    using namespace mechassault;
    const uint32_t view = second ? g_view_2 : g_view;
    return view <= 2 ? view : 0;
}

}  // namespace

namespace mechassault {

// the 'Mech whose shoulder that player's camera looks over, or 0: another view, or it is going down
uint32_t ShoulderMech(uint32_t cam, bool second) { return ViewNow(second) == 2 ? MechOf(cam) : 0; }

// the end of a MACameraThird's update (src/game/camera_view.cpp)
void FirstPersonCamera(X86Context& ctx, uint32_t cam) {
    const bool second = R32(cam + 8) != LocalPilot(0);  // a LAN guest's own player is not the match's first
    if (second && Since(g_moved[1]) > 1000) g_first_pad = int(R32(kernel::CallGuest(ctx, kSession, {}) + kSessionPad) & 3);
    g_moved[second] = Clock::now();
    View& v = g_views[second];
    const uint32_t mech = ViewNow(second) == 1 ? MechOf(cam) : 0;
    const uint32_t scene_camera = R32(cam + 0x9C), model = mech ? R32(mech + 0xA8) : 0;
    const uint32_t mover = mech ? R32(mech + 0xA4) : 0, body = mech ? R32(mech + 0xA0) : 0;
    if (!mech || !Ok(scene_camera, 0x170) || !Ok(model, kNodeSize) || !(mover ? Ok(mover, 0x2C) : Ok(body, 0x78))) {
        v = {};
        g_any = g_views[0].scene_camera || g_views[1].scene_camera;
        return;
    }
    const float yaw = F(cam + 0x160), pitch = F(cam + 0x178);
    if (v.mech != mech || v.camera != cam || v.model != model || (v.part && R32(v.part + kName) != v.part_name)) {
        v = {};
        v.camera = cam;
        v.mech = mech;
        v.model = model;
        v.part = Find(model, "_glass", false);
        v.glass = v.part != 0;
        if (!v.part) v.part = Find(model, "torso", true);
        v.part_name = v.part ? R32(v.part + kName) : 0;
        v.yaw = yaw;
        LOGR("first-person view: player %d, 'Mech %u%s", second ? 2 : 1, R32(mech + 0x2C), v.glass ? "" : v.part ? ", no cockpit glass: its torso" : ", no part to look from");
    }
    v.scene_camera = scene_camera;
    g_any = true;

    // the eye from the 'Mech's place, in the axes of the view its skeleton was posed for
    const uint32_t seen = v.part ? v.part : model;
    const V3 middle = Read(seen + kSphere), root = Read(model + kPlace);
    const float r = F(seen + kSphere + 0xC);
    const float s = std::sin(v.yaw * kRad), c = std::cos(v.yaw * kRad), dx = middle.x - root.x, dz = middle.z - root.z;
    float right = dx * c - dz * s, up = middle.y - root.y, ahead = dx * s + dz * c + (v.glass ? r : r * 0.5f);
    if (!v.glass) up += r * 0.3f;
    if (!v.part || !(std::fabs(right) < 20 && up > 0 && up < 40 && std::fabs(ahead) < 20)) right = 0, up = 11, ahead = 2;
    v.yaw = yaw;
    const auto now = Clock::now();
    const float passed = std::min(std::chrono::duration<float>(now - v.at).count(), 0.25f);
    const float follow = v.at == Clock::time_point{} ? 1.0f : 1.0f - std::exp(-passed / kSettle);
    const float sway = float(std::min(g_first_person_sway, 100u)) / 100.0f;
    auto settle = [&](float& steady, float& place) {
        steady += (place - steady) * follow;
        place = steady + (place - steady) * sway;
    };
    settle(v.steady.x, right);
    settle(v.steady.y, up);
    settle(v.steady.z, ahead);
    v.at = now;
    ahead = std::min(ahead, kMostAhead);

    const float sy = std::sin(yaw * kRad), cy = std::cos(yaw * kRad);
    V3 eye = Read(mover ? mover : body + 0x48);
    eye.x += right * cy + ahead * sy;
    eye.y += up;
    eye.z += ahead * cy - right * sy;

    const float tilt = (pitch + kCrosshairUp) * kRad, level = std::cos(tilt) * 10;
    const uint32_t esp = ctx.esp;
    ctx.esp = (ctx.esp - 0x20) & ~0xFu;
    const uint32_t point = ctx.esp;
    CallThis(ctx, scene_camera, R32(R32(scene_camera) + 0x30), {Put(point, eye)});
    CallThis(ctx, scene_camera, kLookAt, {Put(point, {eye.x + sy * level, eye.y - std::sin(tilt) * 10, eye.z + cy * level})});
    ctx.esp = esp;
}

// a menu had its update: over a multiplayer game too, whose pause menu leaves it in play. The empty one that is there
// through all of a game's play does not count
void ViewMenuUp(uint32_t menu) {
    if (menu && R32(menu) != kPlayMenu) {
        g_menu_up = Clock::now();
        g_menu_up_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(g_menu_up.time_since_epoch()).count(),
                           std::memory_order_relaxed);
    }
}

// A menu is up over a game that goes on under it: a multiplayer game's pause menu leaves the game in play (InPlay), so
// the mouse kept turning the 'Mech and the clicks fired (j 2026-12-28). Its update comes every frame while it is up;
// from the input threads (src/common/keyboard_pad.cpp, mouse_aim.cpp), so the menus get the mouse and the clicks
bool MenuOverPlay() {
    const long long at = g_menu_up_ms.load(std::memory_order_relaxed);
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    return at && now - at < 150 && InPlay();
}

// the view of the player on that port changed for the next one (the key, the D-pad), in play, in the order of F1's View
// row: the original, over the right shoulder, over the left, the cockpit
void SwitchView(int port) {
    if (OriginalOn()) return;  // F1 > Display > Original mode: the game's own view only (src/game/original.cpp)
    const bool second = Since(g_moved[1]) < 1000 && port != g_first_pad;
    if (!InPlay() || Since(g_moved[second]) > 200 || Since(g_menu_up) < 200) return;
    uint32_t& left = second ? g_shoulder_left_2 : g_shoulder_left;
    const uint32_t from = ViewNow(second), next = from == 0 || (from == 2 && !left) ? 2 : from == 2 ? 1 : 0;
    if (next == 2) left = from == 2;
    (second ? g_view_2 : g_view) = next;
    LOGR("view: player %d looks from %s", second ? 2 : 1,
         next == 1 ? "the head" : next == 0 ? "behind" : left ? "the left shoulder" : "the right shoulder");
#ifdef MECHASSAULT_APP
    app::Save();
#endif
}

// the shoulder the player on that port looks over, in that view: -1 the left, 1 the right, 0 the other one
void PickShoulder(int port, int side) {
    const bool second = Since(g_moved[1]) < 1000 && port != g_first_pad;
    if (ViewNow(second) != 2 || !InPlay() || Since(g_moved[second]) > 200 || Since(g_menu_up) < 200) return;
    uint32_t& left = second ? g_shoulder_left_2 : g_shoulder_left;
    const uint32_t to = side ? side < 0 : !left;
    if (left == to) return;
    left = to;
#ifdef MECHASSAULT_APP
    app::Save();
#endif
}

// a controller's D-pad, in play: up the next view, left and right the shoulder. The report comes here before F1's menu
// takes it, whose own choices the D-pad moves through
void FirstPersonPad(int port, const input::Pad& pad) {
    static uint32_t held[4] = {};
    if (port < 0 || port > 3) return;
    const uint32_t now = pad.connected ? pad.buttons & 0xD : 0, pressed = now & ~held[port];
    held[port] = now;
#ifdef MECHASSAULT_APP
    if (app::MenuOpen()) return;
#endif
    if (pressed & 1) SwitchView(port);
    if (pressed & 4) PickShoulder(port, -1);
    if (pressed & 8) PickShoulder(port, 1);
}

}  // namespace mechassault

// 0x500A3 (2002: 0x4EC83), the scene's walk about to look at a node: esi the node, the camera the second argument.
// True: this camera passes the node and all under it by
bool MechAssaultSkipNode(X86Context& ctx, uint8_t*) {
    if (!g_any) return false;
    for (const View& v : g_views)
        if (v.scene_camera && ctx.esi == v.model && R32(ctx.esp + 0x14) == v.scene_camera) return true;
    return false;
}

// 0x19ECCD (2002: 0x1855CD), the crosshair's ray from the camera: esi the targeting computer, [esp] how far ahead of
// the camera it starts
void MechAssaultAimStart(X86Context& ctx, uint8_t*) {
    if (!g_any) return;
    for (const View& v : g_views)
        if (v.scene_camera && R32(ctx.esi + 0x10) == v.scene_camera) kernel::W32(ctx.esp, 0);
}
