// The left stick in the menus steps one item per push (j 2026-12-06: "the thumb stick seems to be very sensitive in
// the menu, sometimes skipping menu options").
//
// The game turns each controller's stick into menu directions once a frame (Rev 1 0x1DA30): its floats (0x37EEB8 x,
// +0xC y for controller 1, 0xF0 apart; the raw stick past a dead zone of about 0.3, scaled to 0..1) become -1, 0 or 1
// at a threshold of 0.5 (0x363480), with no hysteresis, into the int pairs (x, y) at 0x37ECB8 + 8 * slot: slot 0 is
// any controller (the first of 1..4 that points somewhere), slots 1..4 the controllers. The current frame's pairs are
// copied to 0x37ECE0 first, as last frame's. Only the menus read them, through 0x1DB00..0x1DCB0: "pushed" (now
// pointing, last frame not, or a d-pad press this frame) and "held". Every menu (0x84A80 the title and front-end
// menus, the lists, the setting rows) moves at once on a push and then repeats while held, the front-end menus every
// 0.25 s (0x370AB0) of held time with no longer first delay: measured (XBE_MENULOG) a 400 ms push moved 2 items, a
// 700 ms push 3. A quick flick that lasts a quarter second, or a stick wavering at the threshold, moves two.
//
// A [[hook]] (config/mechassault.toml) at the end of 0x1DA30 reshapes the stick's directions (the d-pad is untouched):
// - hysteresis: a direction already pointing stays until its float falls under 0.3, so a stick held near the
//   threshold no longer comes and goes;
// - a first delay: a push points for its first frame (the move), then reads as centred until it has been held
//   kFirstRepeat, and from then on points as the game would have it (each menu's own repeat). A push shorter than
//   that moves one item, however long the menu's own repeat. As the hold comes back, last frame's pair (0x37ECE0 +
//   8 * slot) is set to it too, so the menus see a held stick and not a second push: the setting rows (New Game:
//   Game Type << Grinder >>), which step once a push and never repeat, still step once however long it is held.
// Slot 0 is worked out again from the reshaped controllers, as the game does.
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "common/release.h"

namespace {

// Rev 1's; the 2002 release's are 0x29040 lower (its pass, 0x1CAC0, is the same code)
#define kDirs (mechassault::ByRelease(0x37ECB8, 0x355C78))   // int x, y per slot (0 any controller, 1..4)
#define kLast (mechassault::ByRelease(0x37ECE0, 0x355CA0))   // last frame's pairs, as kDirs
#define kFloats (mechassault::ByRelease(0x37EEB8, 0x355E78))  // controller 1's stick floats (x +0, y +0xC), each controller 0xF0 on
constexpr float kRelease = 0.3f;         // the game points at 0.5
constexpr auto kFirstRepeat = std::chrono::milliseconds(400);

struct Axis {
    int dir = 0;      // what the stick points at (with hysteresis)
    bool shown = false;  // the push's first frame has been passed on
    std::chrono::steady_clock::time_point since{};
};
Axis g_axis[4][2];

float F32(uint32_t va) {
    float f;
    std::memcpy(&f, kernel::HostPtr(va), 4);
    return f;
}

}  // namespace

void MechAssaultMenuStick(X86Context&, uint8_t*) {
    static const bool log = std::getenv("XBE_MENULOG") != nullptr;
    static const bool off = std::getenv("XBE_MENU_STICK_OFF") != nullptr;  // test aid: the game's own stick, to compare
    if (off) return;
    const auto now = std::chrono::steady_clock::now();
    int any[2] = {0, 0};
    bool have[2] = {false, false}, any_held[2] = {false, false};
    for (int pad = 0; pad < 4; pad++) {
        for (int a = 0; a < 2; a++) {
            const uint32_t slot = kDirs + 8 * uint32_t(pad + 1) + 4 * uint32_t(a);
            const float f = F32(kFloats + 0xF0 * uint32_t(pad) + (a ? 0xC : 0));
            Axis& s = g_axis[pad][a];
            int dir = int32_t(kernel::R32(slot));
            if (dir == 0 && s.dir != 0 && f * float(s.dir) > kRelease) dir = s.dir;  // hysteresis
            if (dir != s.dir) {
                s.dir = dir;
                s.shown = false;
                s.since = now;
            }
            int out = 0;
            bool resumed = false;  // the hold comes back after the first delay: no second push
            if (dir && !s.shown) {
                out = dir;  // the push: the menu moves now
                s.shown = true;
            } else if (dir && now - s.since >= kFirstRepeat) {
                out = dir;  // held on: the menu's own repeat from here
                resumed = int32_t(kernel::R32(slot + (kLast - kDirs))) == 0;
                if (resumed) kernel::W32(slot + (kLast - kDirs), uint32_t(out));
            }
            if (log && out != int32_t(kernel::R32(slot)))
                LOGR("menu stick: pad %d %c %d -> %d (%.2f)", pad + 1, a ? 'y' : 'x', int32_t(kernel::R32(slot)), out, f);
            kernel::W32(slot, uint32_t(out));
            if (out && !have[a]) {
                any[a] = out;
                have[a] = true;
                any_held[a] = resumed;
            }
        }
    }
    for (int a = 0; a < 2; a++) {
        kernel::W32(kDirs + 4 * uint32_t(a), uint32_t(any[a]));
        if (any_held[a] && int32_t(kernel::R32(kLast + 4 * uint32_t(a))) == 0) kernel::W32(kLast + 4 * uint32_t(a), uint32_t(any[a]));
    }
}
