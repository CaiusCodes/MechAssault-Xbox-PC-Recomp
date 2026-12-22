// mechassault-recomp: five more cheats in F1 > Cheats (j 2026-12-12): infinite health, infinite ammo, upgraded weapons,
// instant weapon charge and no weapon cooldown, for player 1's 'Mech (the pilot's +0x10) in campaign missions only, never in a
// multiplayer game (j: "no cheats can be enabled in multiplayer"): not in Local, LAN or online games. Rev 1's addresses
// below; the original 2002 release has the same code at its own addresses (config/2002/mechassault.toml), its level
// setup 0xC smaller (the networked flag at +0x84) and the 'Mech's heat fields 4 bytes lower (+0x590..+0x59C). The
// hooks are in its config (config/mechassault.toml). Each one takes a step the game itself has:
//
// - The level scripts' attribute action (vtable 0x331118, its switch at 0x182680 on the modifier +0x7C) has an
//   Invulnerable modifier (3) that sets the entity's byte +0x94, which the 'Mech's damage (0xFE880) and hit (0x10F5B0)
//   check before they touch its health. Infinite health keeps it set; turning the cheat off clears it again.
// - Its Infinite Ammo modifier (7, 0xF1DE0) and the ammo powerup use the loadout's ('Mech +0xBC) refill, 0xCD8D0(fire
//   class): each of that class's weapon groups at its current level gets its barrel's current ammo (+0x128) set to its
//   most (+0x124), unless the barrel is damaged (+0x130). Infinite ammo refills the three ammo classes (primary,
//   secondary, tactical) every frame.
// - Its Loadout Upgrade modifier (6) calls the 'Mech's 0xF52E0(level), the upgrade powerups' path: each of the three
//   classes (level +0x9C + 4 * class, 0 to 2) goes up one level at a time to the one asked, where the 'Mech has a weapon
//   group for it, with the HUD's upgrade notice, and chooses each class it raises (+0x104). Upgraded weapons asks for
//   level 2 (Level 3) whenever a class is below it, then chooses the weapon chosen before again with the 'Mech's own
//   0xF4C70; a class without a group there stays, and is not asked again until a level changes. A campaign weapon's
//   first level never runs out (its barrel's most is 0, no limit); the upgrades carry a limited count and drop back a
//   level when it is spent, so infinite ammo keeps them.
// - A chargeable barrel (+0x9D) charges while fire is held (0x116400): elapsed seconds since the charge began (+0xA4)
//   times its rate (+0xA0, percent a second), at most 100, into +0xA8. Instant weapon charge makes that 100 for a barrel
//   whose owner (+0x98, an id) is player 1's 'Mech (+0x28).
// - A barrel fires again only once the game's clock ([0x38D750], milliseconds) is more than its wait (+0x140, or +0x14C
//   in its other mode, times a factor) past its last shot (+0x144): the fire (0x1175A0, 0x11742D) and the HUD's and
//   the 'Mech's readiness (0x115A12, 0x11607B, 0x1179CA) all take the difference unsigned. No weapon cooldown puts each
//   of the 'Mech's barrels' last shot far back (2^30 ms) every update, so the next one goes as soon as fire is pressed
//   or, for a weapon that fires while held, every frame; turned off, the next shot sets it again. A shot also adds to
//   the 'Mech's heat (0x115050, +0x59C; the HUD's left bar), and a weapon that heats (barrel +0x9C) can't fire while
//   it is at its most (+0x594, 0x115FF0), so no weapon cooldown also keeps the heat at 0 with the 'Mech's own setter.
//
// The game's level setup ([0x3B3B00], made by 0xF0F90) names the level being played at +0 (a C string): a campaign
// mission's is \Missions\<name>.wdf, a multiplayer arena's (Local, LAN, online, Grinder) is not. It also has +0x91
// set in a networked game (the spawner and the barrels test it before they send). No cheat acts unless the level is a
// campaign mission's and the game is not networked; infinite health's flag comes off then, and F1 > Cheats greys out
// its rows (CheatsOff). XBE_CHEATLOG=1 logs what each does.
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault {
bool g_infinite_health = false;   // settings.toml infinite_health
bool g_infinite_ammo = false;     // infinite_ammo
bool g_upgraded_weapons = false;  // upgraded_weapons
bool g_instant_charge = false;    // instant_charge
bool g_no_cooldown = false;       // no_cooldown
bool CheatsOff();
bool CampaignPlay();
}  // namespace mechassault

namespace {
using mechassault::ByRelease;
#define kGameState ByRelease(0x3B3B00, 0x387D68)  // 0xF0F90's object (2002: 0xE5620's)
#define kNetworked ByRelease(0x91, 0x84)          // its networked game flag (2002: as 0x103960 reads it)
#define kClock (mechassault::Current().clock_ms)  // the game's clock (ms) the barrels time their shots by
#define kSetHeat ByRelease(0xFABD0, 0xEF050)      // 'Mech: set its heat (thiscall, a float; clamped to its most, +0x594)
#define kRefill ByRelease(0xCD8D0, 0xC6370)       // loadout: refill a fire class's ammo (thiscall, the class)
#define kUpgradeTo ByRelease(0xF52E0, 0xE96D0)    // 'Mech: upgrade the three ammo classes to a level (thiscall, 0 to 2)
#define kSelectWeapon ByRelease(0xF4C70, 0xE90B0)  // 'Mech: choose a fire class's weapon, +0x104, and tell the HUD (thiscall)
// the 'Mech's heat fields, Rev 1's offset: the most (+0x594), the heat (+0x59C), the HUD's percent (+0x5A0)
uint32_t Heat(uint32_t rev1) { return ByRelease(rev1, rev1 - 4); }
constexpr int kAmmoClasses = 3;            // primary, secondary, tactical

bool Readable(uint32_t va, uint32_t size) {
    return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1);
}

bool Log() {
    static const bool on = [] {
        const char* e = std::getenv("XBE_CHEATLOG");
        return e && *e && *e != '0';
    }();
    return on;
}

// player 1's 'Mech: the pilot's +0x10, both with their own classes (src/common/mouse_aim.cpp)
uint32_t PlayerMech() {
    const mechassault::GameRelease& r = mechassault::Current();
    const uint32_t pilot = kernel::R32(r.pilot);
    if (!Readable(pilot, 0x14) || kernel::R32(pilot) != r.pilot_vtable) return 0;
    const uint32_t mech = kernel::R32(pilot + 0x10);
    if (!Readable(mech, 0x130) || kernel::R32(mech) != r.mech_vtable) return 0;
    return mech;
}

bool Networked() {
    const uint32_t state = kernel::R32(kGameState);
    if (!Readable(state, 0x92)) return true;  // not made yet: nothing to cheat in
    return kernel::G<uint8_t>(state + kNetworked) != 0;
}

// the level's name (the setup's +0), its first n characters at most, or "" before there is one
void LevelName(char* out, uint32_t n) {
    out[0] = 0;
    const uint32_t state = kernel::R32(kGameState);
    if (!Readable(state, 4)) return;
    const uint32_t name = kernel::R32(state);
    uint32_t i = 0;
    for (; i + 1 < n && Readable(name + i, 1); i++) {
        const char c = static_cast<char>(kernel::G<uint8_t>(name + i));
        if (!c) break;
        out[i] = c;
    }
    out[i] = 0;
}

// a campaign mission's level: \Missions\... (or Missions\...), not a multiplayer arena's
bool CampaignLevel() {
    char name[16];
    LevelName(name, sizeof(name));
    const char* p = name[0] == '\\' ? name + 1 : name;
    static const char kMissions[] = "missions\\";
    for (int i = 0; kMissions[i]; i++)
        if (std::tolower(static_cast<unsigned char>(p[i])) != kMissions[i]) return false;
    return true;
}

// no cheat acts in a multiplayer game (Local, LAN, online, Grinder) or before a campaign mission's level
bool Off() { return Networked() || !CampaignLevel(); }

uint32_t g_invulnerable = 0;  // the 'Mech this file made invulnerable, to clear when the cheat goes off
uint32_t g_tried_mech = 0, g_tried_levels = 0;  // the upgrade last asked for: its 'Mech and the levels it left

uint32_t Levels(uint32_t loadout) {
    uint32_t v = 0;
    for (int i = 0; i < kAmmoClasses; i++) v = v << 8 | (kernel::R32(loadout + 0x9C + 4 * i) & 0xFF);
    return v;
}

// XBE_CHEATLOG: the loadout's weapon groups as the cheats find them (once for each 'Mech): the list at +0x10, next
// at +0xC; a group's fire class +0xA8, level +0xB0, barrel +0x10 (chargeable +0x9D, rate +0xA0, owner id +0x98,
// most and current ammo +0x124 and +0x128)
void LogLoadout(uint32_t mech, uint32_t loadout) {
    static uint32_t logged = 0;
    if (logged == mech) return;
    logged = mech;
    char level[96];
    LevelName(level, sizeof(level));
    LOGR("cheats: player 1's 'Mech %08X id %u, loadout %08X levels %06X, level \"%s\" (campaign %d), networked %d", mech,
         kernel::R32(mech + 0x28), loadout, Levels(loadout), level, CampaignLevel() ? 1 : 0, Networked() ? 1 : 0);
    int n = 0;
    for (uint32_t g = kernel::R32(loadout + 0x10); Readable(g, 0xB4) && n < 40; g = kernel::R32(g + 0xC), n++) {
        const uint32_t b = kernel::R32(g + 0x10);
        if (!Readable(b, 0x134)) {
            LOGR("cheats:   node %08X vt %08X", g, kernel::R32(g));
            continue;
        }
        LOGR("cheats:   node %08X vt %08X class %u level %u barrel %08X vt %08X chargeable %u rate %d owner %u ammo "
             "%d/%d damaged %u",
             g, kernel::R32(g), kernel::R32(g + 0xA8), kernel::R32(g + 0xB0), b, kernel::R32(b),
             kernel::G<uint8_t>(b + 0x9D), int32_t(kernel::R32(b + 0xA0)), kernel::R32(b + 0x98),
             int32_t(kernel::R32(b + 0x128)), int32_t(kernel::R32(b + 0x124)), kernel::G<uint8_t>(b + 0x130));
    }
}
}  // namespace

// the 'Mech's update (MAMech vtable 0x31FCA0 slot 7, 0xFF580), at its start: ecx the 'Mech
void MechAssaultCheats(X86Context& ctx, uint8_t*) {
    using namespace mechassault;
    const bool any = g_infinite_health || g_infinite_ammo || g_upgraded_weapons || g_instant_charge || g_no_cooldown;
    if (!any && !g_invulnerable && !Log()) return;
    const uint32_t mech = ctx.ecx;
    if (!mech || mech != PlayerMech()) return;
    const bool off = Off();

    if (g_infinite_health && !off) {
        if (g_invulnerable != mech && Log()) LOGR("cheats: infinite health on for %08X", mech);
        kernel::G<uint8_t>(mech + 0x94) = 1;
        g_invulnerable = mech;
    } else if (g_invulnerable == mech) {
        kernel::G<uint8_t>(mech + 0x94) = 0;
        g_invulnerable = 0;
        if (Log()) LOGR("cheats: infinite health off for %08X", mech);
    }

    const uint32_t loadout = kernel::R32(mech + 0xBC);
    if (!Readable(loadout, 0xAC)) return;
    if (Log()) {
        LogLoadout(mech, loadout);
        // every 5 s of game time: the hit points (the damage object +0x1E4, its +0 the 'Mech: parts of 20 bytes from
        // +4, each the most, the current and the percent; the first is the whole 'Mech's) and the current-level
        // barrels' ammo
        static uint32_t next = 0;
        const uint32_t now = kernel::R32(mechassault::Current().clock_ms);
        if (now >= next || now + 60000 < next) {
            next = now + 5000;
            const uint32_t damage = kernel::R32(mech + 0x1E4);
            int32_t hp = 0, most = 0;
            if (Readable(damage, 0x10)) most = int32_t(kernel::R32(damage + 4)), hp = int32_t(kernel::R32(damage + 8));
            char ammo[160] = "";
            int len = 0, n = 0;
            for (uint32_t g = kernel::R32(loadout + 0x10); Readable(g, 0xB4) && n < 40 && len < 140;
                 g = kernel::R32(g + 0xC), n++) {
                const uint32_t cls = kernel::R32(g + 0xA8), bar = kernel::R32(g + 0x10);
                if (cls >= 3 || kernel::R32(g + 0xB0) != kernel::R32(loadout + 0x9C + 4 * cls) || !Readable(bar, 0x134))
                    continue;
                len += std::snprintf(ammo + len, sizeof ammo - len, " %u:%d/%d", cls, int32_t(kernel::R32(bar + 0x128)),
                                     int32_t(kernel::R32(bar + 0x124)));
            }
            const uint32_t heat = Readable(mech + Heat(0x590), 0x14) ? kernel::R32(mech + Heat(0x5A0)) : 0;  // the HUD's percent
            LOGR("cheats: t %u hp %d/%d heat %u%% invulnerable %u levels %06X off %d ammo%s", now, hp, most, heat,
                 kernel::G<uint8_t>(mech + 0x94), Levels(loadout), off ? 1 : 0, ammo);
        }
    }
    if (off) return;
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    if (g_no_cooldown) {
        // each weapon group's barrel (the list at +0x10, next +0xC, barrel +0x10) that is this 'Mech's (+0x98 its id)
        const uint32_t long_ago = kernel::R32(kClock) - 0x40000000u, id = kernel::R32(mech + 0x28);
        int n = 0;
        for (uint32_t g = kernel::R32(loadout + 0x10); Readable(g, 0xB4) && n < 40; g = kernel::R32(g + 0xC), n++) {
            const uint32_t bar = kernel::R32(g + 0x10);
            if (Readable(bar, 0x150) && kernel::R32(bar + 0x98) == id) kernel::W32(bar + 0x144, long_ago);
        }
        // and no heat: the 'Mech's own setter, as its cooling calls it each update (+0x59C the heat, a float; +0x5A0
        // the HUD's percent), then its heat effect (+0x1C8, 0 at the setter's threshold, which it leaves below that)
        if (Readable(mech + Heat(0x590), 0x14) && kernel::R32(mech + Heat(0x59C)) != 0) {
            ctx.ecx = mech;
            kernel::CallGuest(ctx, kSetHeat, {0});
            kernel::W32(mech + 0x1C8, 0);
        }
    }
    if (g_upgraded_weapons) {
        const uint32_t before = Levels(loadout);
        bool below = false;
        for (int i = 0; i < kAmmoClasses; i++)
            if (int32_t(kernel::R32(loadout + 0x9C + 4 * i)) < 2) below = true;
        if (below && !(g_tried_mech == mech && g_tried_levels == before)) {
            // the upgrade selects each class it raises, as a powerup does; the weapon chosen before is chosen again
            const uint32_t chosen = kernel::R32(mech + 0x104);
            ctx.ecx = mech;
            kernel::CallGuest(ctx, kUpgradeTo, {2});
            if (kernel::R32(mech + 0x104) != chosen) {
                ctx.ecx = mech;
                kernel::CallGuest(ctx, kSelectWeapon, {chosen});
            }
            g_tried_mech = mech;
            g_tried_levels = Levels(loadout);
            if (Log())
                LOGR("cheats: upgraded weapons: levels %06X -> %06X, weapon %u kept (%u)", before, g_tried_levels, chosen,
                     kernel::R32(mech + 0x104));
        }
    }
    if (g_infinite_ammo) {
        for (int i = 0; i < kAmmoClasses; i++) {
            ctx.ecx = loadout;
            kernel::CallGuest(ctx, kRefill, {uint32_t(i)});
        }
    }
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
}

// F1 > Cheats greys out while player 1 plays a 'Mech where no cheat acts (a multiplayer game)
bool mechassault::CheatsOff() { return PlayerMech() && Off(); }
bool mechassault::CampaignPlay() { return PlayerMech() && !Off(); }  // player 1 in a 'Mech in a campaign mission

// the charge's percent (0x1164C4, after the __ftol: eax the percent, esi the barrel), stored next into +0xA8
void MechAssaultInstantCharge(X86Context& ctx, uint8_t*) {
    if (!mechassault::g_instant_charge) return;
    const uint32_t mech = PlayerMech();
    if (!mech || kernel::R32(ctx.esi + 0x98) != kernel::R32(mech + 0x28) || Off()) return;
    if (Log() && ctx.eax != 100) {
        static uint32_t logged = 0;
        if (logged != ctx.esi) LOGR("cheats: instant charge, barrel %08X at %u%%", ctx.esi, ctx.eax);
        logged = ctx.esi;
    }
    ctx.eax = 100;
}
