// The mouse on Staging's 'Mech and Skin (j 2026-12-20: "I want to be able to click ATLAS and it will cycle through
// mechs. I also want to click the Skin ... It will be highlighted when hovering with a mouse."). Rev 1 only: the
// original 2002 release has no System Link here (issue #11).
//
// Staging (MAMenuNetLanLobby, vtable 0x315298) lists the players in a list widget (its +0x164, vtable 0x317398); in
// this PC's own rows one cell is highlighted, the column each pad works on (Staging's +0x124 + 4 * pad: 0 'Mech,
// 1 Skin, 2 the last column), which the pad's left and right move (with the FE_MoveHighlight sound) and up and down
// change (FE_Cycle): the game's pad handler 0xA5E20, run from Staging's update 0xA6360. Here, from the update's hook
// (MechAssaultStagingFrame, src/game/online_menu.cpp), for the mouse's pad (0):
//   - the cursor moving onto this PC's player's 'Mech or Skin cell moves the highlight there, as left and right do;
//   - a click there (keyboard_pad.cpp, in place of A) steps it to the next 'Mech or skin, as down does, and past the
//     last one back to the first: the same calls 0xA5E20 makes for down, with the same arguments.
// The list keeps its rows at +0x94 (32 bytes: cells from +0, to +4; a cell is 0x14 bytes, its text at +4 and its
// flags at +0x10, bit 0 the highlight), its column widths at +0x130 (ints), its row height at +0x13C, a header row
// when +0x141 is set, and the first row shown at +0x148; its rect at +0x58 (x, y, w, h) is in the menus' 640x480
// space, as the cursor prompts.cpp publishes is.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "common/release.h"
#include "core/input.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault {
bool MenuPointer(float& mx, float& my);  // src/game/prompts.cpp: the cursor in the menus' space, while it moves
}  // namespace mechassault

namespace {

using kernel::R32;

// Staging (MAMenuNetLanLobby)
constexpr uint32_t kList = 0x164, kColumn = 0x124, kRepeatUp = 0x140, kRepeatDown = 0x150, kLeaving = 0x160;
constexpr uint32_t kBoxUp = 0x847C0;  // thiscall (screen) -> a message box is up over it (0xA5E20 waits then)
// its list
constexpr uint32_t kRows = 0x94, kWidths = 0x130, kRowHeight = 0x13C, kHeader = 0x141, kTop = 0x148;
constexpr uint32_t kCellSize = 0x14, kCellText = 4, kCellFlags = 0x10;
constexpr uint32_t kMechColumn = 2;  // the list's column of 'Mech; Skin is the next one
// the game
constexpr uint32_t kPadMask = 0x376F3C;     // the pads playing on this console
constexpr uint32_t kPlayer1Name = 0x3AEDC8; // player 1's profile name (wide)
constexpr uint32_t kSession = 0x1CB280;     // cdecl () -> the network session
constexpr uint32_t kSessionHost = 0x1C3F50; // thiscall (session) -> this PC hosts (no 'Mech limits then)
constexpr uint32_t kSessionGame = 0x1C53C0; // thiscall (session) -> the game it joined, or 0
constexpr uint32_t kGameValue = 0x1E4250;   // thiscall (game; name, out 8 bytes): one of its settings
constexpr uint32_t kRightsName = 0x3139C4;  // "user1": the 'Mechs a joining player may pick
constexpr uint32_t kSessionPad = 0x368;     // the session's own pad (the other pads count as guests)
constexpr uint32_t kMechOf = 0x1C5F30, kSkinOf = 0x1C5EF0;  // thiscall (session; pad)
constexpr uint32_t kSetMech = 0x1C9D20;     // thiscall (session; pad, 'Mech, 1)
constexpr uint32_t kSetSkin = 0x1C9FA0;     // thiscall (session; pad, skin)
constexpr uint32_t kSetReady = 0x1C9EB0;    // thiscall (session; pad, ready): 0 after each change, as the game does
constexpr uint32_t kMechs = 0xD4B80;        // cdecl () -> the 'Mechs
constexpr uint32_t kMechStep = 0xD57A0;     // thiscall ('Mechs; 'Mech, rights lo, hi, skin, 1 next / 0 back, guest)
constexpr uint32_t kMechAllowed = 0xD55E0;  // thiscall ('Mechs; 'Mech, rights lo, hi, skin, guest)
constexpr uint32_t kMechFirst = 0xD56D0;    // thiscall ('Mechs; rights lo, hi, skin, guest) -> the one to fall back on
constexpr uint32_t kSkins = 0xF0F90, kSkinCount = 0xF0BB0;  // cdecl () -> the skins; thiscall (skins) -> how many
constexpr uint32_t kSounds = 0xDD870, kPlaySound = 0xDD6B0; // cdecl () -> the sounds; thiscall (sounds; name, 0, 0)
constexpr uint32_t kMoveSound = 0x311C80;   // "FE_MoveHighlight"
constexpr uint32_t kCycleSound = 0x315154;  // "FE_Cycle"
constexpr uint32_t kPad = 0;                // the keyboard and mouse play as the first pad (keyboard_pad.cpp)

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }
int32_t I32(uint32_t va) { return int32_t(R32(va)); }

uint32_t CallThis(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}

std::u16string Wide(uint32_t va, size_t most) {
    std::u16string s;
    if (!va) return s;
    for (size_t i = 0; i < most && Ok(va + 2 * uint32_t(i), 2); i++) {
        const char16_t c = char16_t(kernel::G<uint16_t>(va + 2 * uint32_t(i)));
        if (!c) break;
        s += c;
    }
    return s;
}

const auto g_start = std::chrono::steady_clock::now();
int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_start).count();
}

// what the game thread found under the cursor (0 'Mech, 1 Skin, -1 nothing) and when; a click the input thread took
std::atomic<int> g_cell{-1};
std::atomic<int64_t> g_cell_at{-100000};
std::atomic<int> g_clicked{-1};

// XBE_STAGING_MOUSE=<s>:<x>,<y>[,click];... (test aid): from s seconds after Staging first came up the cursor is at
// menu point x,y, moving; ",click" clicks there once
struct TestStep {
    float s, x, y;
    bool click;
};
bool TestPointer(float& mx, float& my, bool& click) {
    static const std::vector<TestStep> steps = [] {
        std::vector<TestStep> v;
        const char* e = std::getenv("XBE_STAGING_MOUSE");
        for (const char* p = e; p && *p;) {
            TestStep t{};
            if (std::sscanf(p, "%f:%f,%f", &t.s, &t.x, &t.y) == 3) {
                const char* end = std::strchr(p, ';');
                const std::string entry(p, end ? size_t(end - p) : std::strlen(p));
                t.click = entry.find("click") != std::string::npos;
                v.push_back(t);
            }
            p = std::strchr(p, ';');
            if (p) p++;
        }
        return v;
    }();
    static size_t clicked_upto = 0;
    static int64_t since = -1;
    click = false;
    if (steps.empty()) return false;
    if (since < 0) since = NowMs();
    const float now = float(NowMs() - since) / 1000.0f;
    size_t hit = steps.size();
    for (size_t i = 0; i < steps.size(); i++)
        if (now >= steps[i].s) hit = i;
    if (hit == steps.size()) return false;
    mx = steps[hit].x;
    my = steps[hit].y;
    if (steps[hit].click && clicked_upto <= hit) {
        click = true;
        clicked_upto = hit + 1;
    }
    return true;
}

// the cell of the mouse pad's player under the cursor: 0 'Mech, 1 Skin, -1 none
int CellUnderCursor(uint32_t self, float mx, float my) {
    const uint32_t list = R32(self + kList);
    if (!Ok(list, 0x150) || !(R32(list + 0x70) & 2)) return -1;  // shown
    const int32_t x = I32(list + 0x58), y = I32(list + 0x5C), h = I32(list + 0x64);
    const int32_t row_h = I32(list + kRowHeight);
    if (row_h <= 0 || row_h > 200) return -1;
    const int32_t header = kernel::G<uint8_t>(list + kHeader) ? row_h : 0;
    const uint32_t wb = R32(list + kWidths), we = R32(list + kWidths + 4);
    if (we < wb + 4 * (kMechColumn + 2) || we - wb > 64 || !Ok(wb, we - wb)) return -1;
    int32_t mech_x = x;
    for (uint32_t j = 0; j < kMechColumn; j++) mech_x += I32(wb + 4 * j);
    const int32_t skin_x = mech_x + I32(wb + 4 * kMechColumn);
    const int32_t skin_end = skin_x + I32(wb + 4 * (kMechColumn + 1));
    LOG_FIRST(2, "staging mouse: list at %d,%d, %dx%d, rows of %d (header %d), 'Mech %d to %d, Skin to %d", x, y,
              I32(list + 0x60), h, row_h, header, mech_x, skin_x, skin_end);
    // this PC's player's row: the one with the mouse pad's column highlighted (player 1's name first, should two
    // players on this PC have that column)
    const uint32_t column = kMechColumn + std::min<uint32_t>(R32(self + kColumn + 4 * kPad), 2);
    const uint32_t rb = R32(list + kRows), re = R32(list + kRows + 4);
    if (re < rb || re - rb > 64 * 32 || (re > rb && !Ok(rb, re - rb))) return -1;
    const uint32_t rows = (re - rb) >> 5;
    const int32_t top = I32(list + kTop), shown = (h - header) / row_h;
    const std::u16string player1 = Wide(kPlayer1Name, 64);
    int32_t mine = -1;
    for (uint32_t k = 0; k < rows; k++) {
        const uint32_t cells = R32(rb + 32 * k), cells_end = R32(rb + 32 * k + 4);
        if (cells_end < cells + kCellSize * (column + 1) || !Ok(cells, cells_end - cells)) continue;
        if (!(R32(cells + kCellSize * column + kCellFlags) & 1)) continue;
        if (mine < 0) mine = int32_t(k);
        if (Wide(R32(cells + kCellSize + kCellText), 64) == player1) {
            mine = int32_t(k);
            break;
        }
    }
    if (mine < top || mine >= top + shown) return -1;
    const float row_y = float(y + header + (mine - top) * row_h);
    if (my < row_y || my >= row_y + float(row_h)) return -1;
    if (mx >= float(mech_x) && mx < float(skin_x)) return 0;
    if (mx >= float(skin_x) && mx < float(skin_end)) return 1;
    return -1;
}

void Sound(X86Context& ctx, uint32_t name) {
    if (const uint32_t sounds = kernel::CallGuest(ctx, kSounds, {})) CallThis(ctx, sounds, kPlaySound, {name, 0, 0});
}

// the 'Mechs a player may pick, as 0xA5E20 works them out: any for the host, else the joined game's "user1"
struct Rights {
    uint32_t lo = 0, hi = 0;
};
Rights RightsOf(X86Context& ctx, uint32_t session) {
    if (CallThis(ctx, session, kSessionHost, {}) & 0xFF) return {0xFFFFFFFFu, 0xFFFFFFFFu};
    const uint32_t game = CallThis(ctx, session, kSessionGame, {});
    if (!game) return {};
    static uint32_t out = 0;
    if (!out) out = mem::AllocSystem(16);
    if (!out) return {};
    kernel::W32(out, 0);
    kernel::W32(out + 4, 0);
    CallThis(ctx, game, kGameValue, {kRightsName, out});
    return {R32(out), R32(out + 4)};
}

// the next 'Mech or skin for the mouse pad's player, past the last back to the first: down in 0xA5E20
void Cycle(X86Context& ctx, int cell) {
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    const uint32_t mechs = kernel::CallGuest(ctx, kMechs, {});
    if (!session || !mechs) return;
    const Rights r = RightsOf(ctx, session);
    const uint32_t guest = R32(session + kSessionPad) != kPad ? 1 : 0;
    if (cell == 0) {
        const uint32_t mech = CallThis(ctx, session, kMechOf, {kPad});
        if (!mech) return;
        const uint32_t skin = CallThis(ctx, session, kSkinOf, {kPad});
        uint32_t next = CallThis(ctx, mechs, kMechStep, {mech, r.lo, r.hi, skin, 1, guest});
        bool wrapped = false;
        if (!next) {  // the last one: back to the first
            uint32_t p = mech;
            for (int i = 0; i < 128; i++) {
                const uint32_t q = CallThis(ctx, mechs, kMechStep, {p, r.lo, r.hi, skin, 0, guest});
                if (!q || q == mech) break;
                p = q;
            }
            next = p != mech ? p : 0;
            wrapped = true;
        }
        if (!next) return;
        Sound(ctx, kCycleSound);
        CallThis(ctx, session, kSetMech, {kPad, next, 1});
        CallThis(ctx, session, kSetReady, {kPad, 0});
        LOG_FIRST(200, "staging mouse: 'Mech %08X -> %08X%s (rights %08X%08X, guest %u)", mech, next,
                  wrapped ? " (back to the first)" : "", r.hi, r.lo, guest);
        return;
    }
    const uint32_t skins = kernel::CallGuest(ctx, kSkins, {});
    const int32_t count = skins ? int32_t(CallThis(ctx, skins, kSkinCount, {})) : 0;
    if (count <= 1 || count > 64) return;
    const int32_t skin = int32_t(CallThis(ctx, session, kSkinOf, {kPad}));
    const int32_t next = skin >= count - 1 ? 0 : skin + 1;
    Sound(ctx, kCycleSound);
    CallThis(ctx, session, kSetSkin, {kPad, uint32_t(next)});
    CallThis(ctx, session, kSetReady, {kPad, 0});
    // a 'Mech the new skin does not allow gives way to the one the game falls back on, as it does for down
    const uint32_t mech = CallThis(ctx, session, kMechOf, {kPad});
    if (!(CallThis(ctx, mechs, kMechAllowed, {mech, r.lo, r.hi, uint32_t(next), guest}) & 0xFF)) {
        const uint32_t first = CallThis(ctx, mechs, kMechFirst, {r.lo, r.hi, uint32_t(next), guest});
        CallThis(ctx, session, kSetMech, {kPad, first, 1});
    }
    LOG_FIRST(200, "staging mouse: skin %d -> %d of %d", skin, next, count);
}

// a random 'Mech for a pad's player (j 2026-12-30): one of those it may pick, as down would reach them in turn (the
// first the game falls back on, then each next one), not the one it has
bool RandomMech(X86Context& ctx, uint32_t pad) {
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    const uint32_t mechs = kernel::CallGuest(ctx, kMechs, {});
    if (!session || !mechs) return false;
    const Rights r = RightsOf(ctx, session);
    const uint32_t guest = R32(session + kSessionPad) != pad ? 1 : 0;
    const uint32_t mech = CallThis(ctx, session, kMechOf, {pad});
    const uint32_t skin = CallThis(ctx, session, kSkinOf, {pad});
    std::vector<uint32_t> all;
    for (uint32_t m = CallThis(ctx, mechs, kMechFirst, {r.lo, r.hi, skin, guest}); m && all.size() < 64;
         m = CallThis(ctx, mechs, kMechStep, {m, r.lo, r.hi, skin, 1, guest})) {
        if (std::find(all.begin(), all.end(), m) != all.end()) break;
        all.push_back(m);
    }
    all.erase(std::remove(all.begin(), all.end(), mech), all.end());
    if (all.empty()) return false;
    static uint64_t seed = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) | 1;
    seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;  // xorshift
    const uint32_t pick = all[size_t(seed % all.size())];
    Sound(ctx, kCycleSound);
    CallThis(ctx, session, kSetMech, {pad, pick, 1});
    CallThis(ctx, session, kSetReady, {pad, 0});
    LOGI("staging: a random 'Mech for pad %u: %08X (of %zu others)", pad, pick, all.size());
    return true;
}

}  // namespace

namespace mechassault {

// the campaign's Select 'Mech (vtable 0x315B88, each frame from the menus' update): X (the keyboard's 1) picks a
// random 'Mech in its list. The list is a barrel (its items at +0x98, 24 bytes each, the picked one's index at
// +0x150); the index is put next to the random one and a tap of down (or up) steps onto it, so the barrel turns, its
// text and movie follow as for a press. The game leaves X unused here; Y is 'Mech Stats
void SelectMechRandom(uint32_t screen) {
    constexpr uint32_t kSelectMech = 0x315B88;
    static bool was = false;
    bool x = false;
    for (int p = 0; p < 4; p++) x = x || input::LastTitleRead(p).analog[2] > 0x20;
    const bool pressed = x && !was;
    was = x;
    if (!pressed || !Ok(screen, 0x20) || R32(screen) != kSelectMech || input::Tapping()) return;
    const uint32_t barrel = R32(screen + 0x10);  // the focused widget: the list
    if (!Ok(barrel, 0x158)) return;
    const uint32_t b = R32(barrel + 0x98), e = R32(barrel + 0x9C);
    if (e <= b || (e - b) % 24 || (e - b) / 24 > 64) return;
    const int count = int((e - b) / 24), at = I32(barrel + 0x150);
    if (count < 2 || at < 0 || at >= count) return;
    static uint64_t seed = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) | 1;
    seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
    int pick = int(seed % uint64_t(count - 1));
    if (pick >= at) pick++;  // not the one it has
    kernel::W32(barrel + 0x150, uint32_t(pick == 0 ? 1 : pick - 1));
    input::QueueTaps(pick == 0 ? "U" : "D");
    LOGI("select 'mech: a random 'Mech, %d of %d (was %d)", pick, count, at);
}

// Staging (from StagingMouse, each update): Y (the keyboard's 2) gives the pressing pad's player a random 'Mech. The
// game leaves Y unused here; X is Ready, B leaves
void StagingRandomMech(X86Context& ctx, uint32_t self, uint32_t next) {
    static bool was[4] = {};
    const bool open = Rev1() && next == 0 && !kernel::G<uint8_t>(self + kLeaving) &&
                      !(CallThis(ctx, self, kBoxUp, {}) & 0xFF);
    for (uint32_t p = 0; p < 4; p++) {
        const bool y = input::LastTitleRead(int(p)).analog[3] > 0x20;
        if (y && !was[p] && open && (R32(kPadMask) & (1u << p))) RandomMech(ctx, p);
        was[p] = y;
    }
}

// the input thread (keyboard_pad.cpp): the mouse pad's player's 'Mech (0) or Skin (1) cell under the cursor in
// Staging, as the game thread last found it (-1 none, or not in Staging), and a click on it
int StagingCellUnderCursor() { return NowMs() - g_cell_at.load() < 200 ? g_cell.load() : -1; }
void StagingCellClicked(int cell) { g_clicked.store(cell); }

// Staging after its update (MechAssaultStagingFrame): the highlight follows the cursor onto the 'Mech and Skin
// cells, and a click there cycles them. next: what the update returned (0: staying on Staging)
void StagingMouse(X86Context& ctx, uint32_t self, uint32_t next) {
    StagingRandomMech(ctx, self, next);
    float mx = 0, my = 0;
    bool test_click = false;
    const bool test = TestPointer(mx, my, test_click);
    const bool moving = test || MenuPointer(mx, my);
    int cell = -1;
    const bool open = Rev1() && next == 0 && !kernel::G<uint8_t>(self + kLeaving) &&
                      (R32(kPadMask) & (1u << kPad)) && !(CallThis(ctx, self, kBoxUp, {}) & 0xFF);
    if (open && moving) cell = CellUnderCursor(self, mx, my);
    if (test) {
        static int64_t logged = -100000;
        if (NowMs() - logged >= 1000) {
            logged = NowMs();
            const uint32_t list = R32(self + kList);
            LOGR("staging mouse (test): open %d (rev1 %d next %u leaving %u pads %X), cursor %.0f,%.0f cell %d, list %08X "
                 "flags %08X column %u", open, Rev1(), next, kernel::G<uint8_t>(self + kLeaving), R32(kPadMask), mx, my,
                 cell, list, list ? R32(list + 0x70) : 0, R32(self + kColumn));
        }
    }
    // a still cursor keeps the cell it was last on, so a click after the move still finds it
    static int last_cell = -1;
    if (!open) last_cell = -1;
    else if (moving) last_cell = cell;
    g_cell.store(last_cell);
    g_cell_at.store(NowMs());
    if (test_click && last_cell >= 0) g_clicked.store(last_cell);
    const int clicked = g_clicked.exchange(-1);
    const int want = clicked >= 0 ? clicked : moving ? cell : -1;
    if (!open || want < 0) return;
    // the highlight onto that cell, as left and right move it
    const uint32_t column = self + kColumn + 4 * kPad;
    if (R32(column) != uint32_t(want)) {
        Sound(ctx, kMoveSound);
        kernel::W32(column, uint32_t(want));
        kernel::W32(self + kRepeatUp + 4 * kPad, 0);
        kernel::W32(self + kRepeatDown + 4 * kPad, 0);
        LOG_FIRST(200, "staging mouse: highlight on %s at %.0f,%.0f", want ? "Skin" : "'Mech", mx, my);
    }
    if (clicked >= 0) Cycle(ctx, clicked);
}

}  // namespace mechassault
