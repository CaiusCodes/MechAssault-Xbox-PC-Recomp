// Multiplayer offers Local Xbox and System Link only (j 2026-11-26: Xbox Live hidden for now; its service is gone and
// the port stubs it out). The multiplayer menu (menus\multi\multi_multi.ggf) keeps its three buttons at +0x124 (Local
// Xbox, id 100), +0x128 (System Link, 200) and +0x12C (Xbox Live, 300); its update (Rev 1 0x87780, 2002 0x849C0)
// greys out the last two with no network and brings them back with one, then reaches 0x877BD (2002 0x849FD) every
// frame. A [[hook]] there (config/mechassault.toml) greys Xbox Live out (state 5: the cursor passes it by, as without
// a network) and moves it far below the screen (+0x5C, its top), so the list shows two entries.
#include <cstdint>

#include "common/release.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

void MechAssaultMultiMenuShown(X86Context& ctx, uint8_t*) {
    const uint32_t live = kernel::R32(ctx.esi + 0x12C);
    if (!live) return;
    if (kernel::R32(live + 0x48) != 5) {
        const uint32_t ecx = ctx.ecx;
        ctx.ecx = live;
        kernel::CallGuest(ctx, mechassault::Current().set_widget_state, {5});
        ctx.ecx = ecx;
    }
    kernel::W32(live + 0x5C, 2000);
}
