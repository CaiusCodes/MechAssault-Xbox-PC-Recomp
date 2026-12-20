// Menu items take the highlight the moment the mouse is on them (j 2026-12-05: on the title menu the highlight came
// about a second after the cursor). Before, the highlight was walked to the cursor one d-pad press at a time
// (MenuHover in src/game/prompts.cpp, a press every 140 ms), so four items down took the best part of a second.
//
// A [[hook]] (config/mechassault.toml) at the start of the menu text widget's draw (Rev 1 0x8F5A0, vtable 0x313288
// slot 13, ecx the widget) serves as the menus' tick while the mouse is moving: about once a frame for each menu it
// looks through every item of that menu for the one under the cursor. A menu object keeps its screens' roots in a
// vector at +4..+8 (widgets from root +0x30, next at +0x40; a root is shown with bits 0 and 1 of +0x40), the
// highlighted item at +0x10 and the pressed one at +0x14; a second hook on the game's select (0x6A2A0, thiscall on
// the menu: the item and 0) learns the menus as they open. An item is one the menu's own navigation could pick: shown
// and selectable (flags +0x70 bits 1 and 5, as the game's first-item search at 0x6A430 checks), not greyed out
// (state +0x48 5). Its rect (+0x58 x, +0x5C y, +0x60 w, +0x64 h) is in the menus' 640x480 space, as is the cursor
// prompts.cpp publishes. With nothing pressed, the game's select moves the highlight there, as the d-pad would.
// A scrolling list (Select Mission, the profiles) is a single item: the cursor does not move within it (the wheel and
// its arrows do, j 2026-12-07).
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "common/release.h"

namespace mechassault {
bool MenuPointer(float& mx, float& my);  // src/game/prompts.cpp
bool MenuCursor(float& mx, float& my);   // the last cursor, moving or not
void SetMenuArrow(int dir);
}  // namespace mechassault

namespace {

uint32_t Select() { return mechassault::ByRelease(0x6A2A0, 0x68CE0); }  // the game's select (thiscall: item, 0)

// XBE_HOVER_AT=<s>:<x>,<y>;... (test aid): the cursor at menu point x,y from s seconds after start to the next entry
const auto g_start = std::chrono::steady_clock::now();
bool TestPointer(float& mx, float& my) {
    struct At {
        float s, x, y;
    };
    static const std::vector<At> at = [] {
        std::vector<At> v;
        const char* e = std::getenv("XBE_HOVER_AT");
        for (const char* p = e; p && *p;) {
            At a{};
            if (std::sscanf(p, "%f:%f,%f", &a.s, &a.x, &a.y) == 3) v.push_back(a);
            p = std::strchr(p, ';');
            if (p) p++;
        }
        return v;
    }();
    if (at.empty()) return false;
    const float now = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_start).count();
    const At* hit = nullptr;
    for (const At& a : at)
        if (now >= a.s) hit = &a;
    if (!hit) return false;
    mx = hit->x;
    my = hit->y;
    return true;
}

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }

// menus the game has selected items on (MechAssaultMenuSelect): each keeps its screens' roots in a vector at +4..+8,
// the highlighted item at +0x10 and the pressed one at +0x14
std::mutex g_menus_lock;
std::array<uint32_t, 32> g_menus{};
size_t g_next = 0;

uint32_t MenuOf(uint32_t root) {
    if (!Ok(root, 4)) return 0;
    std::lock_guard lock(g_menus_lock);
    for (uint32_t m : g_menus) {
        if (!Ok(m, 0x18)) continue;
        const uint32_t b = kernel::R32(m + 4), e = kernel::R32(m + 8);
        if (b > e || e - b > 64 * 4 || (e > b && !Ok(b, e - b))) continue;
        for (uint32_t p = b; p < e; p += 4)
            if (kernel::R32(p) == root) return m;
    }
    return 0;
}

// A setting row (New Game: Kill Limit << 20 >>) is an item that is only its value column, drawn with << just left of
// it and >> just right of it while it is highlighted: the cursor there, level with the row, is on that arrow. A
// scrolling list is one tall item with the game's arrows (chevrons) centred above and below it: the cursor on one of
// them is -2 (up) or 2 (down), and a click there moves the list as the d-pad does (keyboard_pad.cpp).
constexpr float kListArrowHalfWidth = 60, kListArrowReach = 40, kListArrowInside = 0;
void Arrows(uint32_t menu, float mx, float my, bool test) {
    int dir = 0;
    const uint32_t focus = kernel::R32(menu + 0x10);
    if (Ok(focus, 0x80) && kernel::R32(menu + 0x14) == 0) {
        const float x = float(int32_t(kernel::R32(focus + 0x58))), y = float(int32_t(kernel::R32(focus + 0x5C)));
        const float w = float(int32_t(kernel::R32(focus + 0x60))), h = float(int32_t(kernel::R32(focus + 0x64)));
        if (h <= 40 && w <= 300 && my >= y - 4 && my < y + h + 4) {
            if (mx >= x - 40 && mx < x + 4) dir = -1;
            else if (mx > x + w - 4 && mx <= x + w + 40) dir = 1;
        } else if (h > 40 && std::fabs(mx - (x + w * 0.5f)) <= kListArrowHalfWidth) {
            // a scrolling list (Select Mission, the profiles): its arrows centred above and below it
            if (my >= y - kListArrowReach && my < y + kListArrowInside) dir = -2;
            else if (my > y + h - kListArrowInside && my <= y + h + kListArrowReach) dir = 2;
        }
        static uint32_t list_logged = 0;
        if (test && h > 40 && list_logged != focus) {
            list_logged = focus;
            LOGR("menu hover: list %08X rect %.0f %.0f %.0f %.0f", focus, x, y, w, h);
        }
    }
    static int logged = 0;
    if (test && dir != logged) LOGR("menu hover: arrow %d at %.0f,%.0f", dir, mx, my);
    logged = dir;
    mechassault::SetMenuArrow(dir);
}

}  // namespace

void MechAssaultMenuItemDrawn(X86Context& ctx, uint8_t*) {
    float mx, my;
    const bool test = TestPointer(mx, my);
    const bool moving = test || mechassault::MenuPointer(mx, my);
    if (!moving && !mechassault::MenuCursor(mx, my)) return;
    const uint32_t w = ctx.ecx;
    if (!Ok(w, 0x80)) return;
    const uint32_t menu = MenuOf(kernel::R32(w + 0x44));
    if (!menu) return;
    Arrows(menu, mx, my, test);
    if (!moving) return;
    // once a frame or so for each menu, whichever of its text widgets is drawn first
    static uint32_t last_menu = 0;
    static auto last_at = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (menu == last_menu && now - last_at < std::chrono::milliseconds(8)) return;
    last_menu = menu;
    last_at = now;
    // the item under the cursor, over all the menu's shown screens (the smallest, where items overlap); in lists
    // whose items are only their value column (New Game: Kill Limit 20), the one item level with the cursor
    static uint32_t logged = 0;
    const bool log = test && logged != menu;
    logged = menu;
    const uint32_t b = kernel::R32(menu + 4), e = kernel::R32(menu + 8);
    uint32_t hit = 0, row = 0;  // the item under the cursor; one level with it (the settings lists, label on its left)
    float hit_area = 0;
    for (uint32_t p = b; p < e; p += 4) {
        const uint32_t root = kernel::R32(p);
        if (!Ok(root, 0x44) || (kernel::R32(root + 0x40) & 3) != 3) continue;
        uint32_t it = kernel::R32(root + 0x30);
        for (int guard = 0; it && guard < 1024; guard++, it = kernel::R32(it + 0x40)) {
            if (!Ok(it, 0x80)) break;
            if ((kernel::R32(it + 0x70) & 0x22) != 0x22 || kernel::R32(it + 0x48) == 5) continue;
            const float x = float(int32_t(kernel::R32(it + 0x58))), y = float(int32_t(kernel::R32(it + 0x5C)));
            const float iw = float(int32_t(kernel::R32(it + 0x60))), ih = float(int32_t(kernel::R32(it + 0x64)));
            if (log) LOGR("menu hover: menu %08X item %08X vt %08X id %u rect %.0f %.0f %.0f %.0f", menu, it,
                          kernel::R32(it), kernel::R32(it + 0x68), x, y, iw, ih);
            if (my < y || my >= y + ih) continue;
            if (mx >= x && mx < x + iw) {
                if (!hit || iw * ih < hit_area) {
                    hit = it;
                    hit_area = iw * ih;
                }
            } else {
                row = row ? ~0u : it;  // a second one beside it makes the row ambiguous
            }
        }
    }
    if (!hit && row != ~0u && mx >= 32 && mx < 608) hit = row;
    if (!hit) return;
    // already highlighted (a scrolling list is one item: the d-pad walk moves within it), or an item being pressed
    const uint32_t focus = kernel::R32(menu + 0x10);
    if (focus == hit || kernel::R32(menu + 0x14) != 0) return;
    if (focus && !Ok(focus, 0x48)) return;
    if (test) LOGR("menu hover: %08X -> %08X at %.0f,%.0f", focus, hit, mx, my);
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = menu;
    kernel::CallGuest(ctx, Select(), {hit, 0});
    ctx.ecx = ecx;
}

// the game's select (0x6A2A0) is called on a menu (ecx) as it opens and as its highlight moves: kept to find a
// widget's menu by its screen
void MechAssaultMenuSelect(X86Context& ctx, uint8_t*) {
    const uint32_t menu = ctx.ecx;
    // XBE_MENULOG (test aid): every highlight move, with its caller (0x84C4F: the menu's own d-pad/stick navigation)
    static const bool menulog = std::getenv("XBE_MENULOG") != nullptr;
    if (menulog)
        LOGR("menu select: menu %08X item %08X flag %u from %08X", menu, kernel::R32(ctx.esp + 4),
             kernel::R32(ctx.esp + 8), kernel::R32(ctx.esp));
    std::lock_guard lock(g_menus_lock);
    for (uint32_t m : g_menus)
        if (m == menu) return;
    g_menus[g_next++ % g_menus.size()] = menu;
}
