// Multiplayer: Local, LAN / Virtual LAN and Online (j 2026-12-08: "rename Xbox Live to Online play"). The
// multiplayer menu (menus\multi\multi_multi.ggf) keeps its three buttons at +0x124 (Local Xbox, id 100), +0x128
// (System Link, 200) and +0x12C (Xbox Live, 300); its update (Rev 1 0x87780, 2002 0x849C0) greys out the last two
// with no network and brings them back with one, then reaches 0x877BD (2002 0x849FD) every frame, where a [[hook]]
// (config/mechassault.toml) runs this.
//
// With online games on and a list service to use (xdk/online.h), the Xbox Live button is Online (Online Play): its text is set
// through the game's own text setter (as EXIT GAME's, src/game/main_menu_exit.cpp) and it leads where System Link does.
// A chosen button's next screen is its link at +0x90 (the menu base's choose, Rev 1 0x851E2: the menu's handler,
// which returns 0 for this menu, else the link), so Online Play takes System Link's link and the game's own System
// Link screens follow; the button that has the cursor (+0x10) as the menu leaves tells xnet whether its games are
// played over the internet (Online Play) or stay on this network (System Link, Local Xbox). After the profile screen,
// Online Play goes to its own screen (Host Game, Join Game) instead of the games list: src/game/online_menu.cpp.
//
// Without Online Play (a standard build: MECHASSAULT_ONLINE is off since j 2026-12-18, LAN / Virtual LAN is the supported
// multiplayer; or no server: online::kServer, or the player turned online games off) the Xbox Live button reads ONLINE,
// greyed out (state 5: the cursor passes it by, as without a network), so the menu shows LOCAL, LAN / VIRTUAL LAN and a
// greyed ONLINE (j 2026-12-11: "gray out the online option for now"; it read ONLINE PLAY until 2026-12-18). It was moved off the screen before (+0x5C, its top: j 2026-11-26, Xbox Live's service is gone).
//
// Local Xbox reads LOCAL (j 2026-12-11: "Remove the word Xbox so it should just read Local"), with or without online
// games: German LOKAL (the game's LOKALE XBOX), French LOCAL (its CONSOLE XBOX LOCALE). System Link reads LAN / VIRTUAL
// LAN (j 2026-12-11: "rename system link to LAN / Virtual LAN"): German LAN / VIRTUELLES LAN, French LAN / LAN VIRTUEL.
//
// The original 2002 release plays single player and Local split screen only (issue #11): a 2002 copy and a Rev 1 one
// don't see each other's games, and the network hardening (src/common/datagram_check.cpp) and Online Play are made
// for Rev 1's messages. There both network buttons are greyed out and say they need Rev 1: LAN (REV 1 ONLY) and
// ONLINE (REV 1 ONLY).
#include <cstdint>

#include "app/app.h"
#include "common/release.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/online.h"

namespace {

constexpr uint32_t kLocal = 0x124, kSystemLink = 0x128, kLive = 0x12C, kFocus = 0x10, kLink = 0x90;

// a label in the game's language (Settings::language: 1 English, 3 German, 4 French), in guest memory: only the
// source of SetText's copy, never the widget's own text
uint32_t Label(int slot, const char* en, const char* de, const char* fr) {
    static uint32_t base = 0;
    if (!base) base = mem::AllocSystem(3 * 64);
    if (!base) return 0;
    const uint32_t text = base + 64 * uint32_t(slot % 3);
    const uint32_t lang = app::Get().language;
    const char* s = lang == 3 ? de : lang == 4 ? fr : en;
    uint32_t i = 0;
    for (; s[i] && i < 31; i++) kernel::W16(text + 2 * i, uint16_t(s[i]));
    kernel::W16(text + 2 * i, 0);
    return text;
}

// greyed out (state 5: the cursor passes it by, as without a network)
void Grey(X86Context& ctx, uint32_t button) {
    if (!button || kernel::R32(button + 0x48) == 5) return;
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = button;
    kernel::CallGuest(ctx, mechassault::Current().set_widget_state, {5});
    ctx.ecx = ecx;
}

// a button's text, through the game's own setter (copied into the game's heap)
void SetLabel(X86Context& ctx, uint32_t button, uint32_t text) {
    if (!button || !text) return;
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = button;
    kernel::CallGuest(ctx, mechassault::Current().set_widget_text, {text});
    ctx.ecx = ecx;
}

}  // namespace

namespace mechassault {
void LanProfileArm();  // src/game/lan_menu.cpp: the next profile screen may be skipped (LAN / Virtual LAN)
}

void MechAssaultMultiMenuShown(X86Context& ctx, uint8_t*) {
    mechassault::LanProfileArm();
    const uint32_t menu = ctx.esi, live = kernel::R32(menu + kLive), link = kernel::R32(menu + kSystemLink);
    if (!live || !link) return;
    // the menu is made anew each visit: its labels once for each
    static uint32_t labelled = 0;
    const bool fresh = labelled != live;
    labelled = live;
    if (!mechassault::Rev1()) {  // the original 2002 release: Local only
        if (fresh) {
            SetLabel(ctx, kernel::R32(menu + kLocal), Label(0, "LOCAL", "LOKAL", "LOCAL"));
            SetLabel(ctx, link, Label(2, "LAN (REV 1 ONLY)", "LAN (NUR REV 1)", "LAN (REV 1 SEULE)"));
            SetLabel(ctx, live, Label(1, "ONLINE (REV 1 ONLY)", "ONLINE (NUR REV 1)", "EN LIGNE (REV 1 SEULE)"));
        }
        online::Choose(false);
        Grey(ctx, link);
        Grey(ctx, live);
        return;
    }
    if (fresh) {
        SetLabel(ctx, kernel::R32(menu + kLocal), Label(0, "LOCAL", "LOKAL", "LOCAL"));
        SetLabel(ctx, link, Label(2, "LAN / VIRTUAL LAN", "LAN / VIRTUELLES LAN", "LAN / LAN VIRTUEL"));
        SetLabel(ctx, live, Label(1, "ONLINE", "ONLINE", "EN LIGNE"));
    }
    if (!online::Offered()) {
        online::Choose(false);
        Grey(ctx, live);
        return;
    }
    kernel::W32(live + kLink, kernel::R32(link + kLink));
    const uint32_t focus = kernel::R32(menu + kFocus);
    if (focus == live) online::Choose(true);
    else if (focus == link || focus == kernel::R32(menu + kLocal)) online::Choose(false);
}
