// The game's own Invert Y Axis (Start > Controller Options) starts Off for a new profile: a controller's right stick up
// looks up (j 2026-12-07). The game itself starts it On, up looks down, as a flight stick does.
//
// Rev 1 keeps it per player in the profile structs, 0x186C bytes each: player 1 at 0x3B1FF8, player 2 at 0x3B0788,
// Invert Y at +0x11C (0x3B2114, 0x3B08A4). A profile's save holds the struct whole (read at 0x8B6BC, written at
// 0x8B7C4), so a profile made before keeps what it has. The pilot's input object takes it as a mission starts
// (0xDEE3F: player index 0 reads 0x3B2114, later ones 0x3B08A4; setter 0x19D7A0, its +0x39C), and the pitch input
// (0x19DCC7) is negated when it is 0.
//
// Player 1's defaults are set in three places, each storing 1 to Invert Y, vibration (+0x11D) and +0x128: 0x8B1F0,
// 0x8B250 and 0x8C0A0. A [[hook]] (config/mechassault.toml) just after each store to Invert Y sets it to 0; a
// profile made after that is saved with it. Player 2's struct is zeroed (Off) already.
//
// Earlier builds had their own option for this, F1 > Controls > "Right stick up looks up" (settings.toml
// stick_up_looks_up), which turned a controller's stick over before the game saw it. For a player who had it on, each
// profile loaded from its save (three copies into player 1's struct, 0x8B6BC, 0x8BADF and 0x8BD6B; the first serves
// player 2 too) gets Invert Y set Off, so the stick keeps working the way it did. Once the game writes a profile's
// save (0x8B7C9, ebp the struct), it is stored there and the old setting is cleared.
#include <cstdint>

#include "app/app.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "common/release.h"

namespace mechassault {
extern bool g_stick_up_looks_up;  // src/common/mouse_aim.cpp: only read here, from older settings files
extern uint32_t g_stick_invert_y;  // src/game/stick_response.cpp: F1 > Controls, 0 as the profile, 1 off, 2 on

// the profile structs (the 2002 release: player 1's 0x386260, player 2's 0x3849F0, the same code around them)
uint32_t ProfileP1() { return Current().progress; }
uint32_t ProfileP2() { return ByRelease(0x3B0788, 0x3849F0); }
#define kInvertP1 (mechassault::ProfileP1() + 0x11C)
#define kInvertP2 (mechassault::ProfileP2() + 0x11C)

// a controller's right stick up looks up for this port's player (the keyboard's look keys keep their direction)
bool StickUpLooksUp(int port) {
    if (!kernel::g_base) return false;
    if (g_stick_invert_y) return g_stick_invert_y == 1;
    return kernel::G<uint8_t>(port == 0 ? kInvertP1 : kInvertP2) == 0;
}
}  // namespace mechassault

void MechAssaultInvertDefault(X86Context&, uint8_t*) { kernel::G<uint8_t>(kInvertP1) = 0; }

// just after a profile's save was copied into its struct, edi at the struct's end (on 0x8BAE1's failed paths it is
// elsewhere)
void MechAssaultProfileLoaded(X86Context& ctx, uint8_t*) {
    if (!mechassault::g_stick_up_looks_up) return;
    const uint32_t profile = ctx.edi - 0x186C;
    if (profile != mechassault::ProfileP1() && profile != mechassault::ProfileP2()) return;
    uint8_t& invert = kernel::G<uint8_t>(profile + 0x11C);
    if (invert) LOGR("controls: the old \"Right stick up looks up\" was on: this profile's Invert Y Axis set Off");
    invert = 0;
}

// 0x8B7C9: a profile's save is being written, ebp the struct
void MechAssaultProfileSaving(X86Context& ctx, uint8_t*) {
    if (!mechassault::g_stick_up_looks_up || (ctx.ebp != mechassault::ProfileP1() && ctx.ebp != mechassault::ProfileP2())) return;
    LOGR("controls: the profile's save keeps Invert Y Axis %s: the old \"Right stick up looks up\" is cleared",
         kernel::G<uint8_t>(ctx.ebp + 0x11C) ? "On" : "Off");
    mechassault::g_stick_up_looks_up = false;
    app::Save();
}