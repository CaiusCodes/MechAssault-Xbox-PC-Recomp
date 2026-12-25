// EXIT GAME on the title menu (j 2026-12-05: "it was a little hard to exit the game"). The title menu
// (menus\main\main.ggf) has a fifth entry under Campaign, Multiplayer, Player Setup and Options: "Level Load (Dev)",
// id 5 (+0x68), a developer's level loader that the menu's activate (Rev 1 0x87960) hides on retail discs by clearing
// bit 1 (shown) of its flags (+0x70) as it loads the menu. A [[hook]] right after that (config/mechassault.toml)
// shows it again as EXIT GAME: the text widget draws the wide string at +0xAC when its byte +0xDD is set and +0xDC
// (a string table id at +0xB0) is not. Choosing it reaches the menu's action handler (Rev 1 0x87A40) with the widget
// in esi, where a second hook closes the window as F1 > Exit game does, on Windows and Linux alike. The entry sits
// where the dev one always was (36 px under Options, the same spacing), and the controller, keys and mouse reach it
// as they do the others.
//
// The label is given to the widget through its own text setter (Rev 1 0x8F520, 2002 0x8CED0; thiscall, the wide
// string), which frees the old text, copies the new one into the game's heap and sets +0xDC/+0xDD as above. v0.7 put
// its own string (system memory, outside the game's heap) into +0xAC; the widget's destructor (0x8FB40) frees +0xAC
// with the game's operator delete (0x1E060 -> 0x1FE50), which read a header before that string and crashed in
// sub_0001FE50 as the title menu was torn down on the way into Campaign or Colosseum (issues #5, #6).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>

#include "app/app.h"
#include "common/release.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

void ForgetLanLobby();  // online_menu.cpp: the title menu forgets the LAN lobby (issue #18)

namespace {

constexpr uint32_t kDevId = 5;
constexpr char kDevName[] = "Level Load (Dev)";

bool IsDevEntry(uint32_t w) {
    if (!w || !mem::IsCommitted(w) || !mem::IsCommitted(w + 0xE0) || kernel::R32(w + 0x68) != kDevId) return false;
    const uint32_t name = kernel::R32(w + 0x24);
    if (!name || !mem::IsCommitted(name) || !mem::IsCommitted(name + sizeof(kDevName))) return false;
    return std::memcmp(kernel::HostPtr(name), kDevName, sizeof(kDevName)) == 0;
}

// the label in the game's language (Settings::language: 1 English, 3 German, 4 French), in guest memory: only the
// source of SetText's copy, never the widget's own text
uint32_t Label() {
    static uint32_t text = 0;
    if (!text) text = mem::AllocSystem(64);
    if (!text) return 0;
    const uint32_t lang = app::Get().language;
    const char* s = lang == 3 ? "SPIEL BEENDEN" : lang == 4 ? "QUITTER LE JEU" : "EXIT GAME";
    uint32_t i = 0;
    for (; s[i]; i++) kernel::W16(text + 2 * i, uint16_t(s[i]));
    kernel::W16(text + 2 * i, 0);
    return text;
}

}  // namespace

// the title menu has just been loaded: edi the menu, its widget tree at +0x50 (children from +0x30, next at +0x40)
void MechAssaultMainMenuLoaded(X86Context& ctx, uint8_t*) {
    ForgetLanLobby();
    const uint32_t root = kernel::R32(ctx.edi + 0x50);
    if (!root || !mem::IsCommitted(root + 0x30)) return;
    uint32_t w = kernel::R32(root + 0x30);
    for (int guard = 0; w && guard < 64; guard++, w = kernel::R32(w + 0x40)) {
        if (!mem::IsCommitted(w + 0x40)) return;
        if (!IsDevEntry(w)) continue;
        const uint32_t text = Label();
        if (!text) return;
        kernel::W32(w + 0x70, kernel::R32(w + 0x70) | 2);  // shown
        const uint32_t ecx = ctx.ecx;
        ctx.ecx = w;
        // a copy in the game's heap, which the widget frees itself
        kernel::CallGuest(ctx, mechassault::Current().set_widget_text, {text});
        ctx.ecx = ecx;
        return;
    }
}

// a title menu entry was chosen: esi the widget
void MechAssaultMainMenuChosen(X86Context& ctx, uint8_t*) {
    if (IsDevEntry(ctx.esi)) PostMessageW(static_cast<HWND>(app::Window()), WM_CLOSE, 0, 0);
}
