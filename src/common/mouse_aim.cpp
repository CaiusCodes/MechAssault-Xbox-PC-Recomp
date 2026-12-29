// Mouse aiming for MechAssault. True mouse look: in play, the mouse's counts since the last poll turn player 1's
// 'Mech and tilt the view directly, in the game's own state (found by memory diffs and pokes, Mission 1):
//   0x387C8C          player 1's pilot (vtable 0x2FA4C0); its +0x10 is the 'Mech it drives (vtable 0x2FDA50)
//   'Mech +0x2B0      the heading the right stick turns, degrees, never wrapped; the upper body (+0x26C) and the
//                     camera follow it the same frame (setting it 90 degrees on turned the body there by the next
//                     frame). It is the torso's twist from the legs (the legs' own yaw is the body's +0x74, 'Mech
//                     +0xA0): standing, the stick and the mouse turn the torso only. While the 'Mech walks the game
//                     turns the legs back under the torso at up to 720 degrees a second, the shorter way, and the
//                     twist with them to 0 (0xFF3B0, Rev 1), the view and aim holding still; so starting to walk with
//                     the torso turned far round swings the legs round at once, up to 180 degrees, as it does with
//                     the stick (Rev 1, Mission 1, 2026-12-07: twist 185 then walking, the legs -2 -> -177 in 0.2 s;
//                     stick turn 234 then walking, the legs -2 -> -128)
//   'Mech +0xC        its controller (vtable 0x2FC358, Rev 1 0x31E5A0); controller +0x178 is the view's pitch,
//                     degrees, 0 level, positive down, held between -35 and 50 by the stick. In Mission 1 the
//                     controller sits 0x300 after the pilot, so pilot +0x478 was the same value; Mission 2 allocates
//                     them apart, and writing pilot +0x478 there tilted nothing (issue #3). Mission 4 puts another
//                     object between ('Mech +0xC, then its +0xC); the controller's +8 is the pilot
// Both are integrated state the game keeps, so the mouse adds its turn to them once and nothing undoes it: a turn is
// exact at any speed, with no stick dead zone, rate cap or ramp in between (the MechAssault 2 recomp, LegendaryXP/
// Mechassault2-recomp, found the stick path cannot feel right for the same engine and hooked heading and pitch).
// When those objects are not there (anything but a 'Mech in play) the mouse falls back to the stick emulation below:
// the counts become the right stick deflection that would turn that far, past the dead zone, the rest carried into
// the next polls. A real pad's right stick still works alongside. The window, raw input, cursor capture and the menu
// come from the Breakdown port's mouse look.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "common/release.h"
#include "core/input.h"
#include "core/log.h"
#include "kernel/kernel.h"

#include "common/app_build.h"  // MECHASSAULT_APP
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <imgui.h>
#include "app/app.h"
#include "app/overlay.h"
#elif defined(XBE_NATIVE_LINUX)
#include <windows.h>  // mechassault-recomp patch (native Linux build): the runtime's Win32 stand-ins on SDL3
#include <imgui.h>
#include "app/app.h"
#include "app/overlay.h"
#include "platform/linux/linux_host.h"
#endif

namespace mechassault {
bool InPlay();  // src/game/campaign.cpp
bool MenuOverPlay();  // src/game/first_person.cpp: a menu is up over a game that goes on (a multiplayer pause menu)
bool TakeTurnEnd(uint32_t mech, float& view);  // src/game/twist_snap.cpp
}

namespace mechassault {

void OnWheel(int delta);  // keyboard_pad.cpp: the wheel as d-pad presses
void OnChar(uint32_t c);  // keyboard_pad.cpp: a typed character, while the game's keyboard asks for a pass code

// settings.toml: mouse_aim, mouse_sensitivity (left and right, percent; 100 = 0.05 degrees per count),
// mouse_sensitivity_y (up and down; a settings file from before it had its own takes mouse_sensitivity's), mouse_invert_y
bool g_mouse_aim = true;
uint32_t g_mouse_sensitivity = 100, g_mouse_sensitivity_y = 100;
float RightDeadzone();  // src/game/stick_response.cpp: the right stick's dead zone, of its travel
extern uint32_t g_stick_sensitivity_x, g_stick_sensitivity_y;  // percent: the stick's rates
bool g_mouse_invert_y = false;
// settings.toml: stick_up_looks_up, earlier builds' F1 option (a controller's right stick up looks up); now the
// game's own Invert Y Axis does it, and src/game/invert_y.cpp carries a player's "on" over to their profile
bool g_stick_up_looks_up = false;

namespace {

std::atomic<int32_t> g_dx{0}, g_dy{0};  // raw counts the game has not taken yet

// Spike guard. One raw report (a WM_INPUT, an SDL motion event) that would turn the view more than kMaxReportTurn
// degrees on either axis is dropped. At 100% sensitivity (0.05 degrees a count) that is 1,500 counts, and a 180-degree
// turn is 3,600. A hand does not make that in one report: at 1,000 reports a second it is 1.5 million counts a second
// (12 m/s at 3,200 DPI); at a slow mouse's 125 a second, 3 m/s at 1,600 DPI or 1.5 m/s at 3,200 DPI, the top of a fast
// flick. In degrees rather than counts so a high-DPI mouse at a low sensitivity, whose flicks are many counts, keeps
// them. A sensor lifted off the desk, a wireless dropout or a driver's or tool's jump can make one. Each drop is logged
// (rate-limited), with the device that sent it.
constexpr float kMaxReportTurn = 75.0f;
// counts and reports since the last poll, the largest report and the device that sent it (diagnostics)
std::atomic<int32_t> g_reports{0}, g_max_report{0};
std::atomic<uintptr_t> g_max_device{0};

// logs the first motion of each mouse device (a touchpad, tablet, Steam's virtual mouse... all reach raw input)
void NoteDevice(uintptr_t device) {
#ifdef _WIN32
    static uintptr_t seen[8] = {};
    static int count = 0;
    for (int i = 0; i < count; i++)
        if (seen[i] == device) return;
    if (count == 8) return;
    seen[count++] = device;
    wchar_t name[256] = L"";
    UINT size = 256;
    if (device) GetRawInputDeviceInfoW(reinterpret_cast<HANDLE>(device), RIDI_DEVICENAME, name, &size);
    char narrow[256];
    std::snprintf(narrow, sizeof(narrow), "%ls", name);
    LOGR("mouse: motion from device %d, %p (%s)", count, reinterpret_cast<void*>(device), narrow);
#else
    (void)device;
#endif
}

void AddCounts(int32_t dx, int32_t dy, uintptr_t device) {
    NoteDevice(device);
    float turn = std::max(float(std::abs(dx)) * float(g_mouse_sensitivity), float(std::abs(dy)) * float(g_mouse_sensitivity_y)) *
                 0.05f / 100.0f;
    if (turn > kMaxReportTurn) {
        static std::atomic<int> dropped{0};
        int n = ++dropped;
        if (n <= 20 || n % 100 == 0)
            LOGR("mouse: dropped a jump of %d, %d counts (%.0f degrees) in one report from device %p (%d so far)", dx,
                 dy, turn, reinterpret_cast<void*>(device), n);
        return;
    }
    g_dx += dx;
    g_dy += dy;
    g_reports++;
    int32_t m = std::max(std::abs(dx), std::abs(dy));
    if (m > g_max_report) {
        g_max_report = m;
        g_max_device = device;
    }
}

// Rate guard: in direct look the mouse turns the torso at most kMaxTurnRate degrees a second, times the time since
// the last poll (at least 1/240 s, at most 0.1 s, so a hitch's movement still comes through); more is dropped and
// logged. 7,200 degrees a second (two turns a second, 50 degrees in a 144 fps frame) is beyond a hand's flick at
// sensible settings: at 100% and 1,600 DPI it is 2.3 m/s of mouse travel. What a frame takes past it is a pile-up a
// hand did not make, such as a burst of reports under the limit above.
constexpr float kMaxTurnRate = 7200.0f;

// 2002: 0x387C8C, 0x2FA4C0, 0x2FDA50 (the release in memory: common/release.h)
#define kPilot (mechassault::Current().pilot)
#define kPilotVtable (mechassault::Current().pilot_vtable)
#define kMechVtable (mechassault::Current().mech_vtable)
#define kControlVtable (mechassault::Current().control_vtable)
constexpr uint32_t kMechOfPilot = 0x10, kHeadingAt = 0x2B0, kControlOfMech = 0xC, kPitchAt = 0x178;
constexpr float kPitchUp = -35.0f, kPitchDown = 50.0f;  // the stick's limits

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

// turns player 1's 'Mech and tilts the view by these degrees; false when there is no 'Mech in play to turn
// why the last Look() could not turn the 'Mech directly, logged when it changes (problem reports)
const char* g_look_state = "";
bool LookState(const char* why) {
    if (std::strcmp(why, g_look_state) != 0) {
        g_look_state = why;
        LOGR("mouse: %s", why);
    }
    return *why == 'd';  // "direct ..."
}

// player 1's 'Mech in play and its controller, or why not (logged when it changes)
struct Target {
    uint32_t mech = 0, control = 0;
};
// the pilot's 'Mech and its controller, or a layer in front of it (Mission 4 has one, vtable 0x32A640 in Rev 1) whose
// +0xC leads on; 0 when the 'Mech isn't driven from this PC (another PC's player has no controller here)
uint32_t ControlOf(uint32_t pilot, uint32_t mech) {
    uint32_t control = kernel::R32(mech + kControlOfMech);
    for (int hop = 0; hop < 4 && control && kernel::R32(control) != kControlVtable; hop++)
        control = kernel::R32(control + kControlOfMech);
    return control && kernel::R32(control) == kControlVtable && kernel::R32(control + 8) == pilot ? control : 0;
}

}  // namespace

// This PC's player n (0; 1 is split screen's second): the n-th of the match's players driven from this PC. The pilot
// pointer (Current().pilot) is the match's first player, the host's in a System Link match, and the players follow it
// every 8 bytes in the order they were made (people first, bots after); on a guest's PC the host's 'Mech has no
// controller (v0.8.8 logs: a guest got no direct look, no views and the camera settings of split screen's second
// player). While none is driven from here (an ejected pilot), the last one found while it is still one of the match's
// pilots; else the match's first, as before, for player 1.
uint32_t LocalPilot(int n) {
    static std::atomic<uint32_t> last[2] = {};
    if (n < 0 || n > 1) return 0;
    int seen = 0;
    bool last_there = false;
    for (uint32_t i = 0; i < 8; i++) {
        const uint32_t p = kernel::R32(kPilot + 8 * i);
        if (!p || kernel::R32(p) != kPilotVtable) continue;
        if (p == last[n].load()) last_there = true;
        const uint32_t m = kernel::R32(p + kMechOfPilot);
        if (!m || kernel::R32(m) != kMechVtable || !ControlOf(p, m)) continue;
        if (seen++ == n) {
            last[n] = p;
            return p;
        }
    }
    if (last_there) return last[n];
    return n == 0 ? kernel::R32(kPilot) : 0;
}

namespace {

bool Find(Target& t) {
    if (!InPlay()) return LookState("not in play, the mouse drives the right stick");
    if (MenuOverPlay()) return LookState("a menu over the game, the mouse is the menu's");
    const uint32_t first = kernel::R32(kPilot);
    if (!first || kernel::R32(first) != kPilotVtable) return LookState("no pilot, the mouse drives the right stick");
    const uint32_t pilot = LocalPilot(0);  // the guest's own player in a System Link match, not the host's
    const uint32_t mech = kernel::R32(pilot + kMechOfPilot);
    if (!mech || kernel::R32(mech) != kMechVtable) return LookState("pilot not in a 'Mech, the mouse drives the right stick");
    const uint32_t control = ControlOf(pilot, mech);
    if (!control) return LookState("'Mech without its controller, the mouse drives the right stick");
    LookState(pilot == first ? "direct look" : "direct look (this PC's player is not the match's first)");
    t.mech = mech;
    t.control = control;
    return true;
}

// the 'Mech's facing: its legs' yaw (the body, 'Mech +0xA0, +0x74) plus the torso's twist
float Facing(uint32_t mech) {
    uint32_t body = kernel::R32(mech + 0xA0);
    return (body ? ReadF(body + 0x74) : 0.0f) + ReadF(mech + kHeadingAt);
}

float Wrap180(float a) {
    a = std::fmod(a, 360.0f);
    if (a > 180.0f) a -= 360.0f;
    if (a <= -180.0f) a += 360.0f;
    return a;
}

// The stick model, from measurements: the game's pad code (0x276C0) scales each axis by 1/32768, zeroes it inside a
// dead zone of 0.30 (0x33D90C) and stretches the rest back to 0..1 ((|v| - 0.3) / 0.7). The torso then turns at the
// stick's share of a top rate, reached through a ramp: holding the right stick fully right from rest turned it about
// 45 degrees in 0.5 s and 120-125 in 1 s (HUD compass, Mission 1, 60 fps), which fits a top rate of 150 degrees a
// second reached after 0.4 s (375 deg/s^2), and it stopped when the stick was let go. Mouse turns of 45 and 90
// degrees driven without the ramp came out at about 20 and 60, so the model below follows it.
// Look up/down is only roughly modelled: the stick held fully from rest moved the view about 7 degrees in 0.25 s
// (vertical image shift in frame captures; the third-person camera also moves, so the shift is not a pure angle),
// so pitch uses 60% of the torso's rates; mouse moves of 15 degrees came out at about 9-10 by the same measure. The
// stick's up (positive) tilts the view down with the game's default Y axis, so the mouse sends the opposite.
struct Response {
    float full;  // degrees a second at full deflection
    float ramp;  // degrees a second, per second
};
constexpr Response kYaw{150.0f, 375.0f};
constexpr Response kPitch{90.0f, 225.0f};
constexpr float kMaxPending = 180.0f;  // degrees the mouse may run ahead of the torso

struct Axis {
    float pending = 0;  // degrees the mouse asked for that the torso has not turned yet
    float rate = 0;     // the torso's rate as the model predicts it, degrees a second, signed
};

// the deflection (signed) for this poll. The game ramps the torso's rate toward the stick's share of the top rate by
// itself, so the stick asks for the rate wanted now (all of the pending turn this poll, at most the top rate) and the
// model follows the game's ramp to know how much it really turns; letting go stops it at once, as measured.
int16_t Deflection(Axis& a, const Response& r, float dt) {
    if (std::fabs(a.pending) < 0.05f || dt <= 0) {
        a.rate = 0;
        return 0;
    }
    float want = std::min(std::fabs(a.pending) / dt, r.full);
    float from = (a.rate > 0) == (a.pending > 0) ? std::fabs(a.rate) : 0.0f;
    float rate = std::min(want, from + r.ramp * dt);  // what the torso turns at this poll
    a.rate = std::copysign(rate, a.pending);
    a.pending -= a.rate * dt;
    float share = want / r.full;
    const float kDeadZone = RightDeadzone() + 0.002f;  // the player's (F1 > Controls), 0.30 the game's
    return int16_t(std::copysign((kDeadZone + share * (1.0f - kDeadZone)) * 32767.0f, a.rate));
}

#ifdef _WIN32
bool g_captured = false;
// mechassault-recomp patch (from Breakdown 7a13ff3): the window is being moved or sized (title bar or border held):
// the cursor is Windows' until it lets go
bool g_moving = false;
bool g_nc_down = false;  // a button went down on the title bar or a border and may not have come up yet

// the cursor is over the window's client area (not its title bar or borders)
bool CursorInClient(HWND hwnd) {
    POINT p;
    RECT r;
    if (!GetCursorPos(&p) || !GetClientRect(hwnd, &r)) return false;
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&r), 2);
    return PtInRect(&r, p) != 0;
}

void Capture(HWND hwnd) {
    if (g_captured) return;
    RECT r;
    GetClientRect(hwnd, &r);
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&r), 2);
    ClipCursor(&r);
    while (ShowCursor(FALSE) >= 0) {
    }
    g_captured = true;
}

void Release() {
    if (!g_captured) return;
    ClipCursor(nullptr);
    while (ShowCursor(TRUE) < 0) {
    }
    g_captured = false;
    g_dx = 0;
    g_dy = 0;
}
#elif defined(XBE_NATIVE_LINUX)
// mechassault-recomp patch (from Breakdown, native Linux build): SDL's relative mouse mode holds and hides the cursor
bool g_captured = false;

void Capture(SDL_Window* w) {
    if (g_captured) return;
    SDL_SetWindowRelativeMouseMode(w, true);
    g_captured = true;
}

void Release() {
    if (!g_captured) return;
    if (SDL_Window* w = static_cast<SDL_Window*>(app::Window())) SDL_SetWindowRelativeMouseMode(w, false);
    g_captured = false;
    g_dx = 0;
    g_dy = 0;
}
#endif

}  // namespace

// test aid (pad script "mouse <dx> <dy>"): one raw report from the mouse, through the spike guard
void MouseReport(int dx, int dy) { AddCounts(dx, dy, 0); }

// player 1's 'Mech while the mouse turns it directly (mouse aim on, a 'Mech in play), else 0: set on every poll, read
// on the game thread by the leg turn's end (src/game/twist_snap.cpp), which then keeps the view where the mouse left it
std::atomic<uint32_t> g_direct_mech{0};
uint32_t DirectLookMech() { return g_direct_mech.load(std::memory_order_relaxed); }

// pad 1, after the keyboard: the mouse's share of the right stick
void MouseAimPad(int port, input::Pad& pad) {
    if (port != 0) return;
    using clock = std::chrono::steady_clock;
    static clock::time_point last = clock::now();
    static Axis ax, ay;
    auto now = clock::now();
    float dt = std::clamp(std::chrono::duration<float>(now - last).count(), 0.0f, 0.1f);
    last = now;
    int32_t dx = g_dx.exchange(0), dy = g_dy.exchange(0);
    int32_t reports = g_reports.exchange(0), max_report = g_max_report.exchange(0);
    uintptr_t max_device = g_max_device.exchange(0);
    // test aid: XBE_MOUSE_TEST="dx,dy,from,to" adds those counts at every poll from second from to second to (since
    // the first poll), as if the mouse moved, for unattended runs (no real mouse movement is made)
    static const char* test = std::getenv("XBE_MOUSE_TEST");
    static float t_args[4] = {};
    static bool t_on = test && std::sscanf(test, "%f,%f,%f,%f", &t_args[0], &t_args[1], &t_args[2], &t_args[3]) == 4;
    static const clock::time_point t0 = now;
    if (t_on) {
        float t = std::chrono::duration<float>(now - t0).count();
        if (t >= t_args[2] && t < t_args[3]) {
            dx += int32_t(t_args[0]);
            dy += int32_t(t_args[1]);
        }
    }
    g_direct_mech.store(0, std::memory_order_relaxed);
    if (!g_mouse_aim) {
        ax = ay = {};
        return;
    }
    float k = 0.05f * float(g_mouse_sensitivity) / 100.0f, ky = 0.05f * float(g_mouse_sensitivity_y) / 100.0f;
    // mouse down (positive counts) looks down, the view's positive pitch, unless inverted
    float yaw = float(dx) * k, pitch = float(dy) * ky * (g_mouse_invert_y ? -1.0f : 1.0f);
    Target t;
    if (Find(t)) {
        g_direct_mech.store(t.mech, std::memory_order_relaxed);
        ax = ay = {};
        float limit = kMaxTurnRate * std::clamp(dt, 1.0f / 240.0f, 0.1f);
        if (std::fabs(yaw) > limit) {
            static int held = 0;
            if (++held <= 20 || held % 100 == 0)
                LOGR("mouse: a turn of %.0f degrees in %.1f ms held to %.0f (%d counts in %d reports, largest %d; %d so "
                     "far)", yaw, dt * 1000.0f, limit, dx, reports, max_report, held);
            yaw = std::copysign(limit, yaw);
        }
        // the end of a leg turn since the last poll turned the view a little by itself (src/game/twist_snap.cpp): the
        // twist takes it back, so the view stays where the mouse left it
        if (float kept; TakeTurnEnd(t.mech, kept)) {
            const float drift = Wrap180(Facing(t.mech) - kept);
            if (std::fabs(drift) < 5.0f) WriteF(t.mech + kHeadingAt, ReadF(t.mech + kHeadingAt) - drift);
            static const bool twistlog = std::getenv("XBE_TWISTLOG") != nullptr;
            if (twistlog) LOGR("twist: the end of the leg turn moved the view %.2f degrees%s", drift,
                               std::fabs(drift) < 5.0f ? ", taken back" : "");
        }
        // diagnostics_log: any poll where the view (facing) or the torso's twist moved more than 45 degrees, and why
        static uint32_t last_mech = 0;
        static float last_facing = 0, last_twist = 0;
        float facing = Facing(t.mech), twist = ReadF(t.mech + kHeadingAt);
        // the last polls, for a big turn's line: when, the facing, twist and legs as found, the mouse's turn, the left
        // stick (WASD), the pitch
        struct Poll {
            float ms, facing, twist, legs, mouse, pitch;
            int16_t lx, ly;
        };
        static Poll history[8];
        static int polls = 0;
        static const clock::time_point start = now;
        history[polls++ % 8] = {std::chrono::duration<float, std::milli>(now - start).count(), Wrap180(facing), twist,
                                Wrap180(facing - twist), yaw, ReadF(t.control + kPitchAt), pad.lx, pad.ly};
        if (app::Get().diagnostics_log && t.mech == last_mech) {
            // the game's own change since the last poll (stick, leg turn, scripts), then the mouse's on top
            float game_view = Wrap180(facing - last_facing), game_twist = Wrap180(twist - last_twist);  // the game wraps it
            static clock::time_point next{};
            static int lines = 0;
            if ((std::fabs(game_view + yaw) > 45.0f || std::fabs(game_twist + yaw) > 45.0f) && now >= next &&
                lines < 200) {
                lines++;
                next = now + std::chrono::milliseconds(250);
                LOGR("turn: view %.1f (game %.1f, mouse %.1f), twist %.1f (game %.1f) degrees in %.1f ms; mouse %d,%d "
                     "counts in %d reports (largest %d, device %p); pad right stick %d,%d%s; legs %.1f; cursor %s, F1 menu %s",
                     game_view + yaw, game_view, yaw, game_twist + yaw, game_twist, dt * 1000.0f, dx, dy, reports,
                     max_report, reinterpret_cast<void*>(max_device), pad.rx, pad.ry,
                     (pad.buttons & 0x80) ? ", R3 (Defense) held" : "", Wrap180(facing - twist),
                     g_captured ? "captured" : "free", app::MenuOpen() ? "open" : "closed");
                char text[640];
                int used = 0;
                for (int i = std::max(polls - 8, 0); i < polls && used < int(sizeof(text)) - 80; i++) {
                    const Poll& h = history[i % 8];
                    used += std::snprintf(text + used, sizeof(text) - size_t(used), "%s%.0f ms: %.1f = legs %.1f + %.1f, "
                                          "mouse %.1f, stick %d,%d, pitch %.1f", used ? "; " : "", h.ms - history[(polls - 1) % 8].ms,
                                          h.facing, h.legs, h.twist, h.mouse, h.lx, h.ly, h.pitch);
                }
                LOGR("turn: the polls before it (view = legs + twist): %s", text);
            }
        }
        // test aid: XBE_TURNLOG=1 logs the facing, the twist and the legs at every poll in direct look
        static const bool turnlog = std::getenv("XBE_TURNLOG") != nullptr;
        if (turnlog)
            LOGR("turnlog: facing %.2f twist %.2f legs %.2f mouse %.2f pitch %.2f stick %d,%d dt %.1f ms", Wrap180(facing),
                 twist, Wrap180(facing - twist), yaw, ReadF(t.control + kPitchAt), pad.lx, pad.ly, dt * 1000.0f);
        if (yaw != 0) WriteF(t.mech + kHeadingAt, ReadF(t.mech + kHeadingAt) + yaw);
        if (pitch != 0)
            WriteF(t.control + kPitchAt, std::clamp(ReadF(t.control + kPitchAt) + pitch, kPitchUp, kPitchDown));
        last_mech = t.mech;
        last_facing = Facing(t.mech);
        last_twist = ReadF(t.mech + kHeadingAt);
        return;
    }
    ax.pending = std::clamp(ax.pending + float(dx) * k, -kMaxPending, kMaxPending);
    // mouse down (positive counts) looks down, which is the stick's up (positive) in this game, unless inverted
    ay.pending = std::clamp(ay.pending + float(dy) * ky * (g_mouse_invert_y ? -1.0f : 1.0f), -kMaxPending, kMaxPending);
    // the pad's own right stick wins; the mouse's backlog is dropped
    // at the rates the player's stick sensitivity gives it, so the mouse still turns by its own setting alone
    auto rates = [](Response r, uint32_t percent) {
        const float s = float(std::clamp(percent, 25u, 300u)) / 100.0f;
        return Response{r.full * s, r.ramp * s};
    };
    if (pad.rx == 0) pad.rx = Deflection(ax, rates(kYaw, g_stick_sensitivity_x), dt);
    else ax = {};
    if (pad.ry == 0) pad.ry = Deflection(ay, rates(kPitch, g_stick_sensitivity_y), dt);
    else ay = {};
}

// the game window is up: raw mouse input to it
void MouseWindow(void* hwnd) {
#ifdef _WIN32
    RAWINPUTDEVICE dev{0x01, 0x02, 0, static_cast<HWND>(hwnd)};  // generic desktop, mouse
    if (!RegisterRawInputDevices(&dev, 1, sizeof(dev))) LOGR("mouse: raw input not available (%lu)", GetLastError());
#else
    (void)hwnd;
#endif
}

// window thread: raw mouse counts while the window has the cursor; the cursor is held in the window while mouse aim is
// on, the window is in front and the F1 menu is closed
bool MouseMessage(void* hwnd_, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
#ifdef _WIN32
    HWND hwnd = static_cast<HWND>(hwnd_);
    (void)result;
    switch (msg) {
        case WM_INPUT: {
            // mechassault-recomp patch: the cursor is free in the game's menus too, to click their prompts
            // mechassault-recomp patch (from Breakdown 7a13ff3): not while the window is dragged or sized, and the cursor
            // is only taken from inside the client area: taken mid drag, it was clipped into the window and Windows'
            // move loop pulled the window down the screen after it (j). The button up after a title bar click that did
            // not drag never comes as a message, so it is read from the button state.
            if (g_nc_down && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !(GetAsyncKeyState(VK_RBUTTON) & 0x8000))
                g_nc_down = false;
            bool want = g_mouse_aim && !app::MenuOpen() && InPlay() && !MenuOverPlay() && GetForegroundWindow() == hwnd && !IsIconic(hwnd) &&
                        !g_moving && !g_nc_down && (g_captured || CursorInClient(hwnd));
            if (!want) {
                Release();
                break;
            }
            RAWINPUT in;
            UINT size = sizeof(in);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &in, &size, sizeof(RAWINPUTHEADER)) == UINT(-1))
                break;
            if (in.header.dwType != RIM_TYPEMOUSE || (in.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) break;
            if (!g_captured) {
                Capture(hwnd);  // the first movement takes the cursor; that one is not a turn
                break;
            }
            AddCounts(in.data.mouse.lLastX, in.data.mouse.lLastY, reinterpret_cast<uintptr_t>(in.header.hDevice));
            break;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) Release();
            break;
        case WM_NCLBUTTONDOWN:
        case WM_NCRBUTTONDOWN:
            g_nc_down = true;
            Release();
            break;
        case WM_ENTERSIZEMOVE:
            g_moving = true;
            Release();
            break;
        case WM_EXITSIZEMOVE:
            g_moving = false;
            g_nc_down = false;
            break;
        case WM_KEYDOWN:
            if (wp == VK_F1) Release();  // the settings menu opens: the cursor is the menu's
            if (wp == VK_DELETE && !app::MenuOpen()) OnChar(0x7F);  // typing a pass code: Delete (keyboard_pad.cpp)
            break;
        case WM_MOUSEWHEEL:
            OnWheel(GET_WHEEL_DELTA_WPARAM(wp));  // d-pad presses (keyboard_pad.cpp); ImGui has had it already
            break;
        case WM_CHAR:
            if (!app::MenuOpen()) OnChar(uint32_t(wp));  // typing a pass code (keyboard_pad.cpp)
            break;
        case WM_KILLFOCUS:
        case WM_DESTROY:
            Release();
            break;
        case WM_SIZE:
        case WM_MOVE:
            if (g_captured && !g_moving) {  // never mid drag: the clip would pull the window after the cursor
                Release();
                Capture(hwnd);
            }
            break;
    }
#elif defined(XBE_NATIVE_LINUX)
    // mechassault-recomp patch (from Breakdown, native Linux build): the Linux host passes SDL's relative motion as
    // WM_INPUT (linuxhost::MotionParam), and the window's focus, keys and wheel as their Win32 messages
    (void)result;
    SDL_Window* w = static_cast<SDL_Window*>(hwnd_);
    switch (msg) {
        case WM_INPUT: {
            bool want = g_mouse_aim && !app::MenuOpen() && InPlay() && !MenuOverPlay() && SDL_GetKeyboardFocus() == w;
            if (!want) {
                Release();
                break;
            }
            if (!g_captured) {
                Capture(w);  // the first movement takes the cursor; that one is not a turn
                break;
            }
            int dx = 0, dy = 0;
            linuxhost::MotionOf(lp, dx, dy);
            AddCounts(dx, dy, 0);
            break;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) Release();
            break;
        case WM_KEYDOWN:
            if (wp == VK_F1) Release();  // the settings menu opens: the cursor is the menu's
            break;
        case WM_MOUSEWHEEL:
            OnWheel(GET_WHEEL_DELTA_WPARAM(wp));  // d-pad presses (keyboard_pad.cpp)
            break;
        case WM_KILLFOCUS:
        case WM_DESTROY:
            Release();
            break;
    }
#else
    (void)hwnd_, (void)msg, (void)wp, (void)lp, (void)result;
#endif
    return false;
}

}  // namespace mechassault
