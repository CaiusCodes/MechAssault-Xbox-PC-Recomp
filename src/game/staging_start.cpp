// Staging's Start Game (j 2026-12-28: "when a game is started once everyone is ready, I'd like a start game button
// also, greyed out until all players are ready. At the moment when a game starts it just says waiting for players...
// it should just say now loading"). Rev 1 only: the original 2002 release has no System Link here (issue #11).
//
// Staging (MAMenuNetLanLobby, vtable 0x315298) gives the host the prompt A Launch (layout names "Button A" and
// "select text"); a guest readies with X. The host's A or Start (its update 0xA6360, at 0xA67D2: no box up over it,
// this PC hosts, button 4 or 8 pressed) goes on to the launch at 0xA67F6, where the game's own checks follow (fewer
// than two ready players: a box, "You need at least two players to start the game.").
//   - The prompt reads A Start Game, drawn dim (the icon's tint at +0xB8, the word's colour for its state at
//     +0xDE + 4 * state, ARGB) while a player in the list has not readied, and A and Start do nothing then (the hook
//     at 0xA67F6 goes on where the update goes with no button). A player is ready when his row's first cell (the tick)
//     has its picture (the cell's +0, the list's rows at +0x94, 32 bytes, their cells from +0 at 0x14 bytes each).
//   - Once the game launches, the line the game sets to "Waiting for other players. . ." (text 0x7DC9 on widget 306 at
//     0xA64B8) reads "Now loading. . ." instead.
#include <cstdint>
#include <initializer_list>
#include <string>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "game/bots.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace {

using kernel::R32;
using kernel::W32;

constexpr uint32_t kStagingVt = 0x315298;
constexpr uint32_t kTree = 0x50, kList = 0x164, kRows = 0x94;
constexpr uint32_t kSession = 0x1CB280;      // cdecl () -> the network session
constexpr uint32_t kSessionHost = 0x1C3F50;  // thiscall (session) -> this PC hosts
constexpr uint32_t kFindWidget = 0x6A230;    // thiscall (tree; id)
constexpr uint32_t kSetText = 0x8F520;       // thiscall (text widget; wide text): the widget keeps a copy at +0xAC
constexpr uint32_t kLine = 0x132;            // Staging's free line
constexpr uint32_t kIconTint = 0xB8, kTextColours = 0xDE, kState = 0x48, kText = 0xAC;
constexpr uint32_t kDimTint = 0x80404040;

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }
uint32_t CallThis(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
uint32_t Named(uint32_t tree, const char* name) {
    int guard = 0;
    for (uint32_t w = Ok(tree, 0x34) ? R32(tree + 0x30) : 0; Ok(w, 0x94) && guard < 256; guard++, w = R32(w + 0x40))
        if (const uint32_t n = R32(w + 0x24); Ok(n, 1) && kernel::ReadCString(n, 40) == name) return w;
    return 0;
}
std::u16string WideAt(uint32_t va) {
    std::u16string s;
    for (uint32_t i = 0; va && i < 128 && Ok(va + 2 * i, 2) && kernel::R16(va + 2 * i); i++) s += char16_t(kernel::R16(va + 2 * i));
    return s;
}
// a wide copy of UTF-8 text for the game to copy (two slots, used in turn)
uint32_t Wide(const std::string& text) {
    static uint32_t base = 0;
    static int slot = 0;
    if (!base && !(base = mem::AllocSystem(2 * 256))) return 0;
    const uint32_t out = base + 256 * uint32_t(slot++ & 1);
    uint32_t n = 0;
    for (size_t i = 0; i < text.size() && n < 126;) {
        uint32_t c = uint8_t(text[i]);
        const size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : 3;
        if (len == 2 && i + 1 < text.size()) c = (c & 0x1F) << 6 | (uint8_t(text[i + 1]) & 0x3F);
        if (len == 3 && i + 2 < text.size())
            c = (c & 0x0F) << 12 | (uint8_t(text[i + 1]) & 0x3F) << 6 | (uint8_t(text[i + 2]) & 0x3F);
        i += len;
        kernel::W16(out + 2 * n++, uint16_t(c));
    }
    kernel::W16(out + 2 * n, 0);
    return out;
}
void SetTextIfNot(X86Context& ctx, uint32_t widget, const std::string& text) {
    if (!Ok(widget, kText + 4)) return;
    const uint32_t w = Wide(text);
    if (!w || WideAt(R32(widget + kText)) == WideAt(w)) return;
    CallThis(ctx, widget, kSetText, {w});
}

// every player in Staging's list has readied (his tick shows)
bool AllReady(uint32_t self) {
    const uint32_t list = R32(self + kList);
    if (!Ok(list, kRows + 8)) return false;
    const uint32_t b = R32(list + kRows), e = R32(list + kRows + 4);
    if (!b || e <= b || (e - b) % 32 || e - b > 32 * 16) return false;
    for (uint32_t row = b; row < e; row += 32) {
        const uint32_t cells = R32(row);
        if (!Ok(cells, 4) || !R32(cells)) return false;
    }
    return true;
}

uint32_t g_blocked_on = 0;  // the Staging whose host may not launch yet (as of its last update)

// the prompt's look: dim while the host may not launch, as the game drew it otherwise
struct Dim {
    uint32_t icon = 0, word = 0, icon_tint = 0, word_colour = 0, word_state = 0;
    bool dim = false;
};
Dim g_dim;
void Look(uint32_t icon, uint32_t word, bool dim) {
    if (!Ok(icon, kIconTint + 4) || !Ok(word, kTextColours + 4 * 8)) return;
    if (icon != g_dim.icon || word != g_dim.word) g_dim = {icon, word, 0, 0, 0, false};
    const uint32_t state = R32(word + kState);
    if (state > 7) return;
    if (dim == g_dim.dim && (!dim || state == g_dim.word_state)) return;
    if (g_dim.dim) {  // the game's own look back first
        W32(icon + kIconTint, g_dim.icon_tint);
        W32(word + kTextColours + 4 * g_dim.word_state, g_dim.word_colour);
        g_dim.dim = false;
    }
    if (!dim) return;
    g_dim.icon_tint = R32(icon + kIconTint);
    g_dim.word_state = state;
    g_dim.word_colour = R32(word + kTextColours + 4 * state);
    W32(icon + kIconTint, kDimTint);
    const uint32_t c = g_dim.word_colour;
    W32(word + kTextColours + 4 * state, (c & 0xFF000000) | ((c >> 1) & 0x7F7F7F));
    g_dim.dim = true;
}

}  // namespace

namespace mechassault {

// Staging, after its update (from MechAssaultStagingFrame, src/game/online_menu.cpp): the host's prompt
void StagingStart(X86Context& ctx, uint32_t self, uint32_t next) {
    if (!Rev1() || !self || R32(self) != kStagingVt || next != 0) return;
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    const bool host = session && (CallThis(ctx, session, kSessionHost, {}) & 0xFF);
    const bool ready = AllReady(self);
    g_blocked_on = host && !ready ? self : 0;
    if (!host) return;
    const uint32_t tree = R32(self + kTree);
    const uint32_t icon = Named(tree, "Button A"), word = Named(tree, "select text");
    if (!word) return;
    SetTextIfNot(ctx, word, bots::Say("Start Game", "Spiel starten", "Lancer"));
    Look(icon, word, !ready);
    static int logged = -1;
    if (logged != int(ready)) LOGI("staging: Start Game %s", ready ? "on (every player is ready)" : "greyed out (a player is not ready)");
    logged = int(ready);
}

}  // namespace mechassault

// the host's A or Start in Staging (0xA67F6, esi the screen): true while a player has not readied, and the update
// goes on as with no button (on_true 0xA6445)
bool MechAssaultStagingLaunch(X86Context& ctx, uint8_t*) {
    return g_blocked_on && ctx.esi == g_blocked_on;
}

// the game launches: Staging's line reads "Waiting for other players. . ." (just set, 0xA64DA, esi the screen); it
// reads "Now loading. . ." instead
void MechAssaultStagingLoading(X86Context& ctx, uint8_t*) {
    const uint32_t self = ctx.esi;
    if (!mechassault::Rev1() || !self || R32(self) != kStagingVt) return;
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    if (const uint32_t tree = R32(self + kTree))
        SetTextIfNot(ctx, CallThis(ctx, tree, kFindWidget, {kLine}),
                     mechassault::bots::Say("Now loading. . .", "Wird geladen. . .", "Chargement. . ."));
    LOG_FIRST(2, "staging: the game launches: Now loading");
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
}
