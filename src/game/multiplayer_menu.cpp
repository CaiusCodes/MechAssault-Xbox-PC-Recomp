// Multiplayer: Local Xbox, System Link and Online Play (j 2026-12-08: "rename Xbox Live to Online play"). The
// multiplayer menu (menus\multi\multi_multi.ggf) keeps its three buttons at +0x124 (Local Xbox, id 100), +0x128
// (System Link, 200) and +0x12C (Xbox Live, 300); its update (Rev 1 0x87780, 2002 0x849C0) greys out the last two
// with no network and brings them back with one, then reaches 0x877BD (2002 0x849FD) every frame, where a [[hook]]
// (config/mechassault.toml) runs this.
//
// With online games on and a list service to use (xdk/online.h), the Xbox Live button is Online Play: its text is set
// through the game's own text setter (as EXIT GAME's, src/game/main_menu_exit.cpp) and it leads where System Link does.
// A chosen button's next screen is its link at +0x90 (the menu base's choose, Rev 1 0x851E2: the menu's handler,
// which returns 0 for this menu, else the link), so Online Play takes System Link's link and the game's own System
// Link screens follow; the button that has the cursor (+0x10) as the menu leaves tells xnet whether its games are
// played over the internet (Online Play) or stay on this network (System Link, Local Xbox). After the profile screen,
// Online Play goes to its own screen (Host Game, Join Game) instead of the games list: src/game/online_menu.cpp.
//
// Without online games the Xbox Live button is greyed out (state 5: the cursor passes it by, as without a network) and
// moved far below the screen (+0x5C, its top), so the list shows two entries (j 2026-11-26: its service is gone).
#include <cstdint>

#include "app/app.h"
#include "common/release.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/online.h"

namespace {

constexpr uint32_t kLocal = 0x124, kSystemLink = 0x128, kLive = 0x12C, kFocus = 0x10, kLink = 0x90;

// the label in the game's language (Settings::language: 1 English, 3 German, 4 French), in guest memory: only the
// source of SetText's copy, never the widget's own text
uint32_t Label() {
    static uint32_t text = 0;
    if (!text) text = mem::AllocSystem(64);
    if (!text) return 0;
    const uint32_t lang = app::Get().language;
    const char* s = lang == 3 ? "ONLINE-SPIEL" : lang == 4 ? "JEU EN LIGNE" : "ONLINE PLAY";  // as LOCAL XBOX
    uint32_t i = 0;
    for (; s[i]; i++) kernel::W16(text + 2 * i, uint16_t(s[i]));
    kernel::W16(text + 2 * i, 0);
    return text;
}

}  // namespace

void MechAssaultMultiMenuShown(X86Context& ctx, uint8_t*) {
    const uint32_t menu = ctx.esi, live = kernel::R32(menu + kLive), link = kernel::R32(menu + kSystemLink);
    if (!live || !link) return;
    if (!online::Offered()) {
        online::Choose(false);
        if (kernel::R32(live + 0x48) != 5) {
            const uint32_t ecx = ctx.ecx;
            ctx.ecx = live;
            kernel::CallGuest(ctx, mechassault::Current().set_widget_state, {5});
            ctx.ecx = ecx;
        }
        kernel::W32(live + 0x5C, 2000);
        return;
    }
    // the menu is made anew each visit: its Online Play label once for each
    static uint32_t labelled = 0;
    if (labelled != live) {
        labelled = live;
        if (const uint32_t text = Label()) {
            const uint32_t ecx = ctx.ecx;
            ctx.ecx = live;
            kernel::CallGuest(ctx, mechassault::Current().set_widget_text, {text});  // copied into the game's heap
            ctx.ecx = ecx;
        }
    }
    kernel::W32(live + kLink, kernel::R32(link + kLink));
    const uint32_t focus = kernel::R32(menu + kFocus);
    if (focus == live) online::Choose(true);
    else if (focus == link || focus == kernel::R32(menu + kLocal)) online::Choose(false);
}
