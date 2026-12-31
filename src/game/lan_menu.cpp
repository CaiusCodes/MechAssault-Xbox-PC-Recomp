// LAN / Virtual LAN in the game's own screens (j 2026-12-18: LAN / Virtual LAN is the supported multiplayer). Rev 1
// only; with Online Play chosen (a build with it) none of this runs. What the screens are and where their parts come
// from: docs/LAN_BROWSER.md.
//
// The profile screen (Rev 1 0x95170, two slots: a player per pad) is skipped on the way in: Multiplayer > LAN / Virtual
// LAN goes straight to the games list with player 1's profile, as the screen itself would set it up (the profile
// loaded for player 1 by 0x8B510, its name at 0x3AEDC8, the pad at the session's +0x368, no second player at +0x36C,
// the pads' mask at 0x376F3C). Player 1's profile is the one picked last anywhere (j 2026-12-30: "have players select
// their profile from the player profile menu option in the title screen"): in Campaign's profile select, Player Setup's
// Edit Profile or the LAN profile screen (LanWatchProfile, LanProfileChosen; lan_profile.txt beside the settings), on
// whichever controller pressed A on the Multiplayer menu. The profile screen still shows the first time (no profile picked yet),
// when the profile can't be loaded any more, after a game with two players on this PC, and from the games list's
// Back / View button, for a second player on this PC. The games list's B goes back to the Multiplayer menu (the
// profile screen it leads to natively answers at once with its own B).
//
// The games list (MAMenuNetLanList): Game, Map, Mode, Players, Ping (MechAssaultGamesListBuilt; the ping is the time
// from this PC's search to the host's answer: xdk/lan_ping.h), best ping first, full games greyed; X searches again at once, the list cleared first (the game searches once a
// second by itself and drops a game not heard from for 2 seconds); a plainer line while no game is found.
// Staging (MAMenuNetLanLobby): its free line shows how many players are in ("3 / 8 players"), and on the host's own
// screen that it is the host; each other PC's players show their ping in the last column ("12 ms"), the game's own
// measure (StagingPings). Each is a [[hook]] in config/mechassault.toml or runs from one in online_menu.cpp.
//
// 2026-12-28 (j: "Green when ping is good yellow when medium and red when bad"): both lists draw a ping in green up to
// 80 ms, yellow up to 150 ms and red above (MechAssaultListCell, the list's cell drawing). Where the ping shares its
// cell (the games list's "1/6", a team's name in Staging) the rest keeps the list's colour and the ping sits at the
// cell's right edge. And the profile screen shows Player 2's box only when a second controller is connected (or player
// 2 already joined): one person on LAN / Virtual LAN sees one box (ProfileOnePlayer).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "app/app.h"
#include "common/release.h"
#include "core/input.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/online.h"

namespace xnet {
int LanPingMs(const uint8_t* key);  // xdk/xnet.cpp
int LanGameMaxPlayers();
int LanGameVersion(const uint8_t* key, char* version, size_t size);
const char* LanOwnVersion();
}

namespace {

using kernel::R32;
using kernel::W32;

// Rev 1
constexpr uint32_t kLocalChosen = 0x3AE8B8;   // byte: the profile screen serves Local (split screen), not System Link
constexpr uint32_t kLanListHash = 0x3AD89C;   // the games list's screen hash
constexpr uint32_t kPadMask = 0x376F3C;       // the pads playing on this console (0x1C4150 sets it)
constexpr uint32_t kPlayer1Name = 0x3AEDC8;   // player 1's profile name (wide, 64 characters)
constexpr uint32_t kProfilePath = 0x3120C4;   // the profiles' folder, as the profile screen passes it
constexpr uint32_t kLoadProfile = 0x8B510;    // cdecl (folder, name, player) -> true when loaded
constexpr uint32_t kSetPads = 0x1C4150;       // cdecl (mask)
constexpr uint32_t kSession = 0x1CB280;       // cdecl () -> the network session
constexpr uint32_t kGameText = 0x84D30;       // cdecl (string id) -> the language's wide string
constexpr uint32_t kSetCell = 0xB1220;        // thiscall (list; row, column, wide text)
constexpr uint32_t kFindWidget = 0x6A230;     // thiscall (tree; id)
constexpr uint32_t kLobby = 0x3B5F88;         // the lobby (CLobby): its game slots from +0x38, 0x268 bytes each
constexpr uint32_t kSlots = 0x3B5FC0, kSlotSize = 0x268, kSlotCount = 30, kSlotKey = 0x2C;
constexpr uint32_t kLastSearch = 0x5250, kSearchEvery = 0x5254, kGameTimeout = 0x5258, kLastHeard = 0x525C;
constexpr uint32_t kStagingLine = 306, kStagingPanel = 1000;
// the lobby's peers (one per PC in the game) and the network layer's (d1Net) below it
constexpr uint32_t kLobbyPeerCount = 0x3C9BF0;           // how many peer slots the lobby walks (0x1C5980)
constexpr uint32_t kLobbyPeerIn = 0x1DF690;              // thiscall (lobby; i) -> a peer is in slot i
constexpr uint32_t kLobbyPeer = 0x1DF6D0;                // thiscall (lobby; i) -> its record
constexpr uint32_t kPeerLayer = 0x3C9BE8;                // the lobby's peer layer: how many slots at +8, peers at +0x24
constexpr uint32_t kLobbyPeers = 0x24;                   // in the lobby: the peer layer, or 0 without a network game
constexpr uint32_t kNet = 0x3B5948;                      // the network layer: its peers at +0x128, how many at +0x124
constexpr uint32_t kNetPeers = 0x128, kNetPeerCount = 0x124, kNetPeerSize = 0x7C8, kNetPeerAddress = 0x28;
constexpr uint32_t kNetPeerPings = 0x2C8;                // 64 round trips: ms (u16) at +0xD0 + 16 i, the next i at +0x4C8
constexpr uint32_t kBackWord = 16;

bool g_armed = false;  // the Multiplayer menu was up: the next profile screen may be skipped
int g_menu_pad = 0;    // the controller that pressed A last on the Multiplayer menu (0 the keyboard and the first)
bool g_want_profile = false;  // the games list's Back / View: the profile screen it goes back to stays up
uint32_t g_passed = 0;  // the profile screen already sent on to the Multiplayer menu (or kept up) since the menu
uint32_t g_games_list = 0, g_staging_list = 0;  // the two lists whose pings are coloured (their screens set them)
uint32_t g_score_list = 0, g_score_ping_col = 0;  // and the match's scoreboard (White / Tab), its Ping column

// the list widget (vtable 0x317398): a row's cell is drawn by 0xAFA80 (thiscall; x, y, width, cell, colour, selected;
// ret 0x14); a cell is 0x14 bytes (+0 a picture, +4 / +8 its wide text's start and end, +0x10 flags: 1 a box behind
// it, 2 dimmed); the colour is 4 floats (alpha, red, green, blue); the list's font at +0xAC lines text up by its +0x38
// (0 left, 1 centred, 2 right)
constexpr uint32_t kDrawCell = 0xAFA80;
constexpr uint32_t kListFont = 0xAC, kFontAlign = 0x38;
constexpr int kPingGreen = 80, kPingYellow = 150;  // ms: green up to 80, yellow up to 150, red above

std::string Say(const char* en, const char* de, const char* fr) {
    const uint32_t lang = app::Get().language;
    return lang == 3 ? de : lang == 4 ? fr : en;
}

uint32_t CallThis(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}

// guest memory for our wide strings, a slot each
uint32_t Scratch(int slot) {
    static uint32_t base = 0;
    if (!base) base = mem::AllocSystem(8 * 256);
    return base ? base + 256 * uint32_t(slot % 8) : 0;
}
uint32_t WideOf(int slot, const std::u16string& s) {
    const uint32_t out = Scratch(slot);
    if (!out) return 0;
    size_t i = 0;
    for (; i < s.size() && i < 126; i++) kernel::W16(out + 2 * uint32_t(i), uint16_t(s[i]));
    kernel::W16(out + 2 * uint32_t(i), 0);
    return out;
}
std::u16string FromUtf8(const std::string& s) {
    std::u16string w;
    for (size_t i = 0; i < s.size();) {
        uint32_t c = uint8_t(s[i]);
        size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : 3;
        if (len == 2 && i + 1 < s.size()) c = ((c & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F);
        if (len == 3 && i + 2 < s.size())
            c = ((c & 0x0F) << 12) | ((uint8_t(s[i + 1]) & 0x3F) << 6) | (uint8_t(s[i + 2]) & 0x3F);
        i += len;
        w += char16_t(c);
    }
    return w;
}
std::string ToUtf8(const std::u16string& w) {
    std::string s;
    for (char16_t c : w) {
        if (c < 0x80) s += char(c);
        else if (c < 0x800) s += char(0xC0 | (c >> 6)), s += char(0x80 | (c & 0x3F));
        else s += char(0xE0 | (c >> 12)), s += char(0x80 | ((c >> 6) & 0x3F)), s += char(0x80 | (c & 0x3F));
    }
    return s;
}
std::u16string ReadWide(uint32_t va, size_t max) {
    std::u16string s;
    for (size_t i = 0; i < max && mem::IsCommitted(va + 2 * uint32_t(i)); i++) {
        const uint16_t c = kernel::G<uint16_t>(va + 2 * uint32_t(i));
        if (!c) break;
        s += char16_t(c);
    }
    return s;
}

// the profile remembered for LAN / Virtual LAN, one per copy (--instance N keeps its own, as its hddN)
std::filesystem::path ProfileFile() {
    const int n = app::Instance();
    return app::Paths().settings / (n > 1 ? "lan_profile-" + std::to_string(n) + ".txt" : std::string("lan_profile.txt"));
}
std::u16string Remembered() {
    std::string line;
    if (std::ifstream in(ProfileFile(), std::ios::binary); in) std::getline(in, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    std::u16string name = FromUtf8(line);
    if (name.size() > 32) return {};
    for (char16_t c : name)
        if (c < 32) return {};
    return name;
}
void Remember(const std::u16string& name) {
    std::error_code ec;
    if (name.empty()) {
        std::filesystem::remove(ProfileFile(), ec);
        return;
    }
    if (std::ofstream out(ProfileFile(), std::ios::binary | std::ios::trunc); out) out << ToUtf8(name) << '\n';
}

bool Lan() { return mechassault::Rev1() && !online::Enabled(); }

}  // namespace

namespace mechassault {

// the Multiplayer menu is up (src/game/multiplayer_menu.cpp, every frame)
void LanProfileArm() {
    g_armed = true;
    g_want_profile = false;
    g_passed = 0;
    for (int p = 0; p < 4; p++)
        if (input::LastTitleRead(p).analog[0] > 0x20) g_menu_pad = p;
}

// the profile screen leaves for the games list (0x9582D, eax the games list's hash, ebp the session): who was chosen
void LanProfileChosen(X86Context& ctx) {
    if (!Lan() || ctx.eax != R32(kLanListHash) || kernel::G<uint8_t>(kLocalChosen)) return;
    const uint32_t session = ctx.ebp;
    const uint32_t pad1 = R32(session + 0x368), pad2 = R32(session + 0x36C);
    const std::u16string name = ReadWide(kPlayer1Name, 32);
    if (pad1 < 4 && pad2 == 0xFFFFFFFFu && !name.empty()) {
        Remember(name);
        LOGI("lan menu: the profile screen chose '%s' on pad %u: remembered for LAN / Virtual LAN", ToUtf8(name).c_str(),
             pad1);
    } else {
        Remember({});
        LOGI("lan menu: the profile screen chose pads %d and %d: it shows again next time", int(pad1), int(pad2));
    }
}

// every menu screen, each frame before its update: player 1's profile (0x3AEDC8) as Campaign's profile select or Player
// Setup's Edit Profile picks it is remembered for LAN at once. Player Setup's list of profiles to edit (vtable
// 0x3146C8) loads the one under its cursor and, on its way out, the game's own last one back, so a change made there or
// in the frame after it does not count; Edit Profile (0x314440) counts the profile it edits
void LanWatchProfile(uint32_t screen) {
    if (!Lan() || !screen || !mem::IsCommitted(screen + 4)) return;
    constexpr uint32_t kSetupList = 0x3146C8, kSetupEdit = 0x314440;
    static std::u16string seen, written;
    static uint32_t last_vt = 0;
    const uint32_t vt = R32(screen);
    const std::u16string name = ReadWide(kPlayer1Name, 32);
    const bool counts = vt == kSetupEdit || (name != seen && vt != kSetupList && last_vt != kSetupList);
    if (counts && !name.empty() && name != written) {
        Remember(name);
        written = name;
        LOGI("lan menu: '%s' picked (screen %08X): remembered for LAN / Virtual LAN", ToUtf8(name).c_str(), vt);
    }
    seen = name;
    last_vt = vt;
}

// the games list's line under the list (0x93792, its text at [esp]), while no game is found
bool LanStatusText(X86Context& ctx) {
    if (!Lan()) return false;
    W32(ctx.esp, WideOf(0, FromUtf8(Say("No games found yet. Still searching your networks. . .",
                                        "Noch keine Spiele gefunden. Suche in deinen Netzwerken. . .",
                                        "Aucune partie trouvée. Recherche sur vos réseaux. . ."))));
    return true;
}

// the games list, each frame before its update (0x93130): B reads PROFILE; X searches again at once
void LanGamesListFrame(X86Context& ctx, uint32_t self) {
    if (!Lan()) return;
    g_passed = 0;  // the next profile screen is a new visit
    g_games_list = R32(self + 0x128);
    const bool joining = R32(self + 0x124) == 1;
    static uint32_t labelled = 0;
    static bool labelled_joining = false;
    const uint32_t tree = R32(self + 0x50);
    if (tree && (tree != labelled || joining != labelled_joining)) {
        labelled = tree;
        labelled_joining = joining;
        // the B button's word (layout name "back text"): B while joining still cancels the join
        uint32_t w = R32(tree + 0x30);
        for (int guard = 0; w && guard < 256 && mem::IsCommitted(w + 0x94); guard++, w = R32(w + 0x40)) {
            const uint32_t n = R32(w + 0x24);
            if (n && mem::IsCommitted(n) && kernel::ReadCString(n, 16) == "back text") {
                const uint32_t text = kernel::CallGuest(ctx, kGameText, {kBackWord});  // B goes back (joining: cancels)
                CallThis(ctx, w, mechassault::Current().set_widget_text, {text});
                break;
            }
        }
    }
    // Back / View on any pad, as it goes down: the profile screen (a second player on this PC), through the list's own B
    {
        static bool was_view = false;
        bool view = false;
        for (int p = 0; p < 4; p++) view = view || (input::LastTitleRead(p).buttons & 0x20) != 0;
        if (view && !was_view && !joining && !input::Tapping()) {
            g_want_profile = true;
            input::QueueTaps("B");
            LOGI("lan menu: Back / View: the profile screen");
        }
        was_view = view;
    }
    // X on any pad, as it goes down
    static bool was = false;
    bool x = false;
    for (int p = 0; p < 4; p++) x = x || input::LastTitleRead(p).analog[2] > 0x20;
    const bool pressed = x && !was;
    was = x;
    if (!pressed || joining) return;
    // the lobby's search interval and timeout as session setup (0x1CC210) gives them: else this is not the lobby
    if (R32(kLobby + kSearchEvery) != 1000 || R32(kLobby + kGameTimeout) != 2000) {
        LOG_FIRST(3, "lan menu: X: the lobby's timings are not 1000/2000 ms (%u/%u): no refresh",
                  R32(kLobby + kSearchEvery), R32(kLobby + kGameTimeout));
        return;
    }
    W32(kLobby + kLastSearch, 0);  // the next search goes out at the lobby's next turn
    for (uint32_t i = 0; i < kSlotCount; i++) W32(kLobby + kLastHeard + 4 * i, 0);  // every game dropped until it answers
    LOGI("lan menu: X: searching again, the list cleared");
}

}  // namespace mechassault

// the profile screen's update (0x95170, thiscall, plain ret: the next screen's hash, 0 to stay): coming from the
// Multiplayer menu to LAN / Virtual LAN with a profile remembered, straight on to the games list with it
namespace {

bool g_profile_inside = false;  // the profile screen's update runs from ProfileOnePlayer: the hook lets it be

// a second person can play on this PC: a controller on port 2 to 4 (the keyboard and the first controller are port 1)
bool SecondPad() {
    for (int p = 1; p < 4; p++)
        if (input::LastTitleRead(p).connected) return true;
    return false;
}


// the profile screen's widgets: +0x14 the parent, +0x18 the next sibling, +0x1C the first child, +0x58 the place (x, y,
// width, height in the screen's 640 x 480), +0x70 flags (2 shown). Each player's box is a group of its own: Player 1's
// holds widgets 1, 3, 10, 20, 22 (and 30 under 20), Player 2's the same plus one (0x94880 shows and hides them by
// slot each frame); the boxes sit at x 64 and 344, 232 wide
constexpr uint32_t kWParent = 0x14, kWNext = 0x18, kWChild = 0x1C, kWPlace = 0x58, kWFlags = 0x70;
constexpr int32_t kBoxShift = 140;  // Player 1's box from x 64 to the middle, 204

void ShiftTree(uint32_t w, int32_t dx, int depth) {
    for (int guard = 0; w && depth < 8 && guard < 64 && mem::IsCommitted(w + kWFlags + 4); guard++, w = R32(w + kWNext)) {
        W32(w + kWPlace, uint32_t(int32_t(R32(w + kWPlace)) + dx));
        ShiftTree(R32(w + kWChild), dx, depth + 1);
    }
}

// one box or two on the profile screen, after each of its updates: one when this PC has a single controller and
// nobody took the second slot (Player 2's group hidden, Player 1's moved to the middle), else the game's own two
void ProfileBoxes(X86Context& ctx, uint32_t self, bool one) {
    static uint32_t moved_tree = 0;  // the screen whose Player 1 box sits in the middle
    const uint32_t tree = R32(self + 0x50);
    if (!tree) return;
    const uint32_t p1 = CallThis(ctx, tree, kFindWidget, {1}), p2 = CallThis(ctx, tree, kFindWidget, {2});
    if (!p1 || !p2 || !mem::IsCommitted(p1 + kWFlags + 4) || !mem::IsCommitted(p2 + kWFlags + 4)) return;
    const uint32_t g1 = R32(p1 + kWParent), g2 = R32(p2 + kWParent);
    if (!g1 || !g2 || g1 == g2 || !mem::IsCommitted(g1 + kWFlags + 4) || !mem::IsCommitted(g2 + kWFlags + 4)) return;
    if (one) {
        W32(g2 + kWFlags, R32(g2 + kWFlags) & ~2u);
        for (uint32_t id : {2u, 4u, 11u, 21u, 23u, 31u}) {
            const uint32_t w = CallThis(ctx, tree, kFindWidget, {id});
            if (w && mem::IsCommitted(w + kWFlags + 4)) W32(w + kWFlags, R32(w + kWFlags) & ~2u);
        }
        if (moved_tree != tree && int32_t(R32(p1 + kWPlace)) < 120) {
            W32(g1 + kWPlace, uint32_t(int32_t(R32(g1 + kWPlace)) + kBoxShift));
            ShiftTree(R32(g1 + kWChild), kBoxShift, 0);
            moved_tree = tree;
            LOGI("lan menu: one controller: the profile screen shows Player 1's box alone, in the middle");
        }
    } else {
        W32(g2 + kWFlags, R32(g2 + kWFlags) | 2u);
        if (moved_tree == tree) {
            W32(g1 + kWPlace, uint32_t(int32_t(R32(g1 + kWPlace)) - kBoxShift));
            ShiftTree(R32(g1 + kWChild), -kBoxShift, 0);
            moved_tree = 0;
            LOGI("lan menu: a second controller: the profile screen shows both boxes");
        }
    }
}

// the profile screen on LAN / Virtual LAN: its update as always, then one box or two (ProfileBoxes)
bool ProfileOnePlayer(X86Context& ctx) {
    if (!Lan() || kernel::G<uint8_t>(kLocalChosen)) return false;
    const uint32_t self = ctx.ecx;
    if (!self || !mem::IsCommitted(self + 0x160)) return false;
    g_profile_inside = true;
    const uint32_t next = CallThis(ctx, self, 0x95170, {});
    g_profile_inside = false;
    const bool joined2 = int32_t(R32(self + 0x15C)) >= 0;  // the second slot's port (-1: nobody)
    if (next == 0) ProfileBoxes(ctx, self, !joined2 && !SecondPad());
    ctx.eax = next;
    return true;
}

}  // namespace

bool MechAssaultLanProfileFrame(X86Context& ctx, uint8_t*) {
    if (g_profile_inside) return false;
    if (!g_armed) {
        // back from the games list: its Back / View keeps the profile screen, its B goes on to the Multiplayer menu
        // (the screen's own B: its vtable's +0x74, 0x95488)
        const uint32_t self = ctx.ecx;
        if (Lan() && !kernel::G<uint8_t>(kLocalChosen) && !g_want_profile && self && self != g_passed &&
            mem::IsCommitted(self + 0x160)) {
            g_passed = self;
            const uint32_t back = R32(R32(self) + 0x74);
            LOGI("lan menu: B in the games list: back to the Multiplayer menu");
            ctx.eax = CallThis(ctx, self, back, {});
            return true;
        }
        if (g_want_profile) g_passed = self, g_want_profile = false;
        if (input::Tapping()) {  // the list's B, pressed for it, is still down: this screen waits until it is let go
            ctx.eax = 0;
            return true;
        }
        return ProfileOnePlayer(ctx);
    }
    g_armed = false;
    if (!Lan() || kernel::G<uint8_t>(kLocalChosen)) return false;
    // player 1's profile: the one picked last in Campaign, Player Setup or on this screen
    const std::u16string name = Remembered();  // the profile picked last anywhere (LanWatchProfile, LanProfileChosen)
    const char* from = "picked last";
    if (name.empty()) {
        LOGI("lan menu: no profile used yet: the profile screen");
        g_passed = ctx.ecx;  // shown: its next frames are not the games list's B
        return ProfileOnePlayer(ctx);
    }
    const uint32_t text = WideOf(2, name);
    if (!text) return false;
    const uint32_t pad = uint32_t(g_menu_pad);
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    kernel::CallGuest(ctx, kSetPads, {1u << pad});
    if ((kernel::CallGuest(ctx, kLoadProfile, {kProfilePath, text, 0}) & 0xFF) == 0) {
        LOGI("lan menu: the profile '%s' (%s) would not load: the profile screen", ToUtf8(name).c_str(), from);
        Remember({});
        g_passed = ctx.ecx;  // shown: its next frames are not the games list's B
        return ProfileOnePlayer(ctx);
    }
    for (size_t i = 0; i <= name.size(); i++)
        kernel::W16(kPlayer1Name + 2 * uint32_t(i), i < name.size() ? uint16_t(name[i]) : 0);
    W32(session + 0x368, pad);
    W32(session + 0x36C, 0xFFFFFFFFu);
    Remember(name);
    LOGI("lan menu: LAN / Virtual LAN with the profile '%s' (%s) on pad %u: straight to the games list",
         ToUtf8(name).c_str(), from, pad);
    ctx.eax = R32(kLanListHash);
    return true;
}

namespace {

constexpr uint32_t kNew = 0x13380;          // cdecl (bytes): the game's operator new
constexpr uint32_t kSetRowCell = 0xB0E60;   // stdcall (row, column, wide text): a row's cell, the header's too
constexpr uint32_t kSelectRow = 0xAFD70;    // thiscall (list; row): selects it and scrolls to it
constexpr uint32_t kMissionOf = 0x1C74A0;   // thiscall (session; session key*, wide out): a listed game's mission
constexpr uint32_t kListWidths = 0x130, kListHeader = 0xA0, kListSelected = 0x144;
constexpr uint32_t kRowGame = 0xC, kRowFlags = 0x14;  // the row's lobby slot (the filler's i); flags: 1 greyed
// layout A (j 2026-12-28): Game, Map, Mode, Players, Ping in the list's 512 px (the game's own three: 200, 200, 100)
constexpr uint32_t kWidths[5] = {120, 110, 110, 85, 75};

std::u16string CellOf(uint32_t row, uint32_t col) {
    const uint32_t cells = R32(row), end = R32(row + 4);
    if (!cells || end < cells + 0x14 * (col + 1)) return {};
    const uint32_t t = R32(cells + 0x14 * col + 4);
    return t ? ReadWide(t, 64) : std::u16string();
}

void SetRowCell(X86Context& ctx, uint32_t row, uint32_t col, const std::u16string& text, int slot) {
    if (CellOf(row, col) == text) return;
    kernel::CallGuest(ctx, kSetRowCell, {row, col, WideOf(slot, text)});
}

// five columns: the widths the list draws its cells by (a new vector from the game's own heap, which frees it with the
// list; the old one is left) and the header's words, the game's own Type and Players moved along
void FiveColumns(X86Context& ctx, uint32_t list) {
    const uint32_t b = R32(list + kListWidths), e = R32(list + kListWidths + 4);
    if (b && e == b + 20) return;
    const uint32_t v = kernel::CallGuest(ctx, kNew, {20});
    if (!v) return;
    for (uint32_t k = 0; k < 5; k++) W32(v + 4 * k, kWidths[k]);
    W32(list + kListWidths, v);
    W32(list + kListWidths + 4, v + 20);
    W32(list + kListWidths + 8, v + 20);
    const uint32_t header = list + kListHeader;
    const std::u16string type = CellOf(header, 1), players = CellOf(header, 2);
    SetRowCell(ctx, header, 1, FromUtf8(Say("Map", "Karte", "Carte")), 0);
    SetRowCell(ctx, header, 2, type, 1);
    SetRowCell(ctx, header, 3, players, 2);
    SetRowCell(ctx, header, 4, u"Ping", 3);
    LOGI("lan menu: games list in five columns (Game, Map, Mode, Players, Ping)");
}

// a listed game's version against this copy's (xnet::LanGameVersion): 1 the same, 2 another (version set), 0 a copy too
// old to say, -1 not known (its game is listed as always)
int KeyVersion(uint32_t key, std::string& version) {
    if (!mem::IsCommitted(key + 8)) return -1;
    char v[48] = "";
    const int r = xnet::LanGameVersion(static_cast<const uint8_t*>(kernel::HostPtr(key)), v, sizeof(v));
    version = v;
    return r;
}

std::u16string MissionOf(X86Context& ctx, uint32_t key) {
    static uint32_t out = 0;
    if (!out) out = mem::AllocSystem(512);
    if (!out) return {};
    kernel::W16(out, 0);
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    if (!session || (CallThis(ctx, session, kMissionOf, {key, out}) & 0xFF) == 0) return {};
    std::u16string m = ReadWide(out, 200);
    if (const size_t c = m.rfind(u": "); c != std::u16string::npos) m = m.substr(c + 2);  // "Mission: X" -> "X"
    return m;
}

}  // namespace

// the games list's rows are all in (0x92EE0, the end of the filler 0x92CD0; esi the screen). Each row came as Game,
// Type, "players/most"; it becomes Game, Map, Mode, Players, Ping (the ping alone, coloured by MechAssaultListCell), a
// full game greyed (the list's own dimmed row), and the rows go best ping first (in 10 ms steps, so two close pings do
// not keep swapping; no ping yet last; else as the game listed them). Whole rows move (their cells, slot, key and join
// data with them), and the game picked before stays picked.
void MechAssaultGamesListBuilt(X86Context& ctx, uint8_t*) {
    if (!Lan()) return;
    const uint32_t list = R32(ctx.esi + 0x128);
    if (!list || !mem::IsCommitted(list + kListSelected + 4)) return;
    FiveColumns(ctx, list);
    const uint32_t b = R32(list + 0x94), e = R32(list + 0x98);
    if (!b || e <= b || (e - b) % 32 || (e - b) / 32 > kSlotCount) return;
    const uint32_t n = (e - b) / 32;
    std::vector<std::pair<int, uint32_t>> order;  // (sort key, row)
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t row = b + 32 * k;
        const uint32_t i = R32(row + kRowGame);
        if (i >= kSlotCount) {
            order.push_back({1 << 20, k});
            continue;
        }
        const uint32_t key = kSlots + i * kSlotSize + kSlotKey;
        const std::u16string type = CellOf(row, 1), players = CellOf(row, 2);
        // the filler makes every row afresh each frame (cells 0 to 2): Map, Mode, Players
        SetRowCell(ctx, row, 1, MissionOf(ctx, key), 0);
        SetRowCell(ctx, row, 2, type, 1);
        SetRowCell(ctx, row, 3, players, 2);
        const int ms = mem::IsCommitted(key + 8) ? xnet::LanPingMs(static_cast<const uint8_t*>(kernel::HostPtr(key))) : -1;
        char text[24] = "";
        if (ms >= 0) std::snprintf(text, sizeof(text), "%d ms", ms > 999 ? 999 : ms);
        // (j 2026-12-29) a game from another version: greyed (its ping still shown: "make sure it shows the ping"),
        // listed after the rest; the line under the list says why, and A on it too rather than joining
        // (LanVersionStatus, LanVersionBlocked)
        std::string version;
        const int same = KeyVersion(key, version);
        SetRowCell(ctx, row, 4, FromUtf8(text), 3);
        int in = 0, most = 0;
        const std::string p = ToUtf8(CellOf(row, 3));
        if ((std::sscanf(p.c_str(), "%d/%d", &in, &most) == 2 && most > 0 && in >= most) || same == 0 || same == 2)
            W32(row + kRowFlags, R32(row + kRowFlags) | 1);
        order.push_back({same == 0 || same == 2 ? (1 << 20) - 1 : ms < 0 ? (1 << 19) : (ms + 5) / 10, k});
    }
    std::stable_sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    bool moved = false;
    for (uint32_t k = 0; k < n; k++) moved = moved || order[k].second != k;
    if (!moved) return;
    const int32_t sel = int32_t(R32(list + kListSelected));
    const uint32_t picked = sel >= 0 && uint32_t(sel) < n ? R32(b + 32 * uint32_t(sel) + kRowGame) : 0xFFFFFFFFu;
    std::vector<uint32_t> raw(n * 8);
    for (uint32_t k = 0; k < n * 8; k++) raw[k] = R32(b + 4 * k);
    for (uint32_t k = 0; k < n; k++)
        for (uint32_t w = 0; w < 8; w++) W32(b + 32 * k + 4 * w, raw[order[k].second * 8 + w]);
    if (picked != 0xFFFFFFFFu)
        for (uint32_t k = 0; k < n; k++)
            if (R32(b + 32 * k + kRowGame) == picked) {
                if (int32_t(k) != sel) CallThis(ctx, list, kSelectRow, {k});
                break;
            }
}

namespace {

// Staging's players with their pings (2026-12-19, j: "make the lan and virtual LAN lobby display people's ping").
//
// The game measures every other PC's round trip itself: once a second each PC sends each other one an 8-byte
// datagram (kind 1) carrying its 16-bit millisecond clock and the last clock it heard from it, and the other answers
// at once with that clock back; the answer's arrival less the clock it carries is the round trip, which the network
// layer keeps per peer, the last 64 of them (0x1D67AD -> 0x1D6D20: the peer's +0x2C8). Nothing new goes on the wire.
//
// Staging's list (MAMenuNetLanLobby's +0x164) is filled by 0x1C5980 with 0xA5BF0 for each row: every lobby peer's
// controllers that play (the controller's +0x20 set and its slot +0x22 the peer's +6), sorted by slot, +0x71 and
// controller (0x1C40D0); the row's name (column 1) is the controller's +0x26. The same walk here pairs each row with
// its lobby peer, and the lobby peer with the network layer's (NetPeerOf; this PC's own has none, so its rows show no
// ping).
struct StagingRow {
    uint32_t slot, b71, controller, lobby_peer;
    std::u16string name;
};

// the network layer's peer of lobby peer i: the peer layer (0x3C9BE8, the lobby's +0x24) keeps one per lobby slot at
// its +0x24 (this PC's own a special value, -5); one of the network layer's peers in use (an address at +0x28), or 0
uint32_t NetPeerOf(uint32_t i) {
    const uint32_t peers = R32(kNet + kNetPeers), count = R32(kNet + kNetPeerCount);
    const uint32_t table = R32(kPeerLayer + 0x24);
    if (!peers || !count || count > 64 || !table || i >= R32(kPeerLayer + 8) || !mem::IsCommitted(table + 4 * i + 3))
        return 0;
    const uint32_t v = R32(table + 4 * i);
    if (v < peers || v >= peers + count * kNetPeerSize || (v - peers) % kNetPeerSize) return 0;
    return R32(v + kNetPeerAddress) ? v : 0;
}

// how many peer slots to walk: none without a network game. Leaving a LAN lobby puts the lobby's pointer to its peer
// layer back to 0 but leaves the layer's count, and 0x1DF690 (kLobbyPeerIn) reads through that pointer: a Local game's
// Staging after a LAN lobby crashed at guest 0x24 (GitHub #23, Nikguy321's find and fix)
uint32_t LobbyPeerCount() { return R32(kLobby + kLobbyPeers) ? R32(kLobbyPeerCount) : 0; }

// a network peer's ping: the mean of its last 3 round trips (one a second), or -1 before the first
int PingOf(uint32_t peer) {
    if (!peer || !mem::IsCommitted(peer + kNetPeerPings + 0x4CC)) return -1;
    const uint32_t pings = peer + kNetPeerPings;
    const uint32_t next = R32(pings + 0x4C8) & 63;
    int sum = 0, n = 0;
    for (uint32_t k = 1; k <= 3; k++) {
        const uint32_t ms = kernel::G<uint16_t>(pings + 0xD0 + 16 * ((next - k) & 63));
        if (ms && ms < 10000) sum += int(ms), n++;
    }
    return n ? (sum + n / 2) / n : -1;
}

// each row's ping in its last column (4: empty, or the team's name in a team game; the 'Player column is too narrow
// for a name and a ping). Staging fills its rows again every frame, so the cell is set again after each of its updates
// (only while it holds the game's own text); the walk and the pings are taken once a second. A player whose ping is
// not measured now keeps the last one shown, and a walk that no longer matches the list (the lobby's peers going as
// the game launches) keeps the last rows: the pings stay up while Staging says Now loading (j 2026-12-29).
void StagingPings(X86Context& ctx, uint32_t list) {
    static uint64_t last = 0;
    static uint32_t last_list = 0;
    static std::vector<StagingRow> rows;
    static std::vector<std::u16string> want;
    static std::vector<int> logged;
    const uint64_t now = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count());
    if (list != last_list || now - last >= 1000) {
        last = now;
        const bool same_list = list == last_list;
        last_list = list;
        std::vector<StagingRow> walked;
        const uint32_t count = LobbyPeerCount();  // the peer layer's +8
        for (uint32_t i = 0; i < count && i < 64; i++) {
            if ((CallThis(ctx, kLobby, kLobbyPeerIn, {i}) & 0xFF) == 0) continue;
            const uint32_t rec = CallThis(ctx, kLobby, kLobbyPeer, {i});
            if (!rec || !mem::IsCommitted(rec + 0x24) || !kernel::G<uint8_t>(rec + 5)) continue;
            for (uint32_t c = 0; c < 4; c++) {
                const uint32_t ctrl = R32(rec + 0x14 + 4 * c);
                if (!ctrl || !mem::IsCommitted(ctrl + 0x74)) continue;
                if (!kernel::G<uint8_t>(ctrl + 0x20) || kernel::G<uint8_t>(ctrl + 0x22) != kernel::G<uint8_t>(rec + 6))
                    continue;
                walked.push_back({kernel::G<uint8_t>(ctrl + 0x22), kernel::G<uint8_t>(ctrl + 0x71), c, i,
                                  ReadWide(ctrl + 0x26, 32)});
            }
        }
        std::stable_sort(walked.begin(), walked.end(), [](const StagingRow& a, const StagingRow& b) {
            if (a.slot != b.slot) return a.slot < b.slot;
            if (a.b71 != b.b71) return a.b71 < b.b71;
            return a.controller < b.controller;
        });
        std::vector<std::u16string> got(walked.size());
        if (logged.size() < walked.size()) logged.resize(walked.size(), -2);
        for (size_t k = 0; k < walked.size(); k++) {
            const int ms = PingOf(NetPeerOf(walked[k].lobby_peer));
            if (ms < 0) {  // none measured now: the last one shown for this player, if any
                for (size_t j = 0; same_list && j < rows.size() && j < want.size(); j++)
                    if (rows[j].lobby_peer == walked[k].lobby_peer && rows[j].name == walked[k].name) got[k] = want[j];
                continue;
            }
            char tail[24];
            std::snprintf(tail, sizeof(tail), "%d ms", ms > 999 ? 999 : ms);
            got[k] = FromUtf8(tail);
            if (k < logged.size() && logged[k] != ms) {
                logged[k] = ms;
                LOG_FIRST(400, "lan menu: Staging row %zu (lobby peer %u): %d ms", k, walked[k].lobby_peer, ms);
            }
        }
        const uint32_t b = R32(list + 0x94), e = R32(list + 0x98);
        const size_t listed = e >= b ? (e - b) >> 5 : 0;
        if (same_list && walked.size() != listed && rows.size() == listed) {
            LOG_FIRST(4, "lan menu: Staging's pings kept (%zu lobby peers walked, %zu rows listed)", walked.size(), listed);
        } else {
            rows = std::move(walked);
            want = std::move(got);
        }
        logged.resize(rows.size(), -2);
    }
    const uint32_t b = R32(list + 0x94), e = R32(list + 0x98);
    if (e < b || ((e - b) >> 5) != rows.size() || want.size() != rows.size()) return;  // not the walk's: left alone
    for (size_t k = 0; k < rows.size(); k++) {
        if (want[k].empty()) continue;
        const uint32_t row = b + 32 * uint32_t(k);
        const uint32_t cells = R32(row), cells_end = R32(row + 4);
        if (!cells || cells_end < cells + 5 * 0x14) continue;
        const uint32_t name = R32(cells + 0x14 + 4), last_cell = R32(cells + 4 * 0x14 + 4);
        if (!name || ReadWide(name, 64) != rows[k].name) continue;  // not this player's row
        const std::u16string shown = last_cell ? ReadWide(last_cell, 64) : std::u16string();
        if (shown.size() >= want[k].size() && shown.compare(shown.size() - want[k].size(), want[k].size(), want[k]) == 0)
            continue;  // set already
        const std::u16string team = shown;  // the game's own text there
        CallThis(ctx, list, kSetCell, {uint32_t(k), 4, WideOf(4, team.empty() ? want[k] : team + u"  " + want[k])});
    }
}

}  // namespace

namespace mechassault {

// the other PCs in this Staging: the players on each, as "name ('Mech)", and its address (Online Play: its stand-in
// address), for the host's Remove (src/game/online_menu.cpp). The rows are walked as StagingPings does, so that each has its
// 'Mech from the list; names alone may all be the same
std::vector<std::pair<std::string, uint32_t>> StagingOthers(X86Context& ctx, uint32_t screen) {
    const auto plain = [](const std::u16string& s) {
        std::string out;
        for (const char16_t w : s) {
            if (w < 0x80) out += char(w);
            else if (w < 0x800) out += char(0xC0 | w >> 6), out += char(0x80 | (w & 0x3F));
            else out += char(0xE0 | w >> 12), out += char(0x80 | (w >> 6 & 0x3F)), out += char(0x80 | (w & 0x3F));
        }
        return out;
    };
    std::vector<StagingRow> rows;
    const uint32_t count = LobbyPeerCount();
    for (uint32_t i = 0; i < count && i < 64; i++) {
        if ((CallThis(ctx, kLobby, kLobbyPeerIn, {i}) & 0xFF) == 0) continue;
        const uint32_t rec = CallThis(ctx, kLobby, kLobbyPeer, {i});
        if (!rec || !mem::IsCommitted(rec + 0x24) || !kernel::G<uint8_t>(rec + 5)) continue;
        for (uint32_t c = 0; c < 4; c++) {
            const uint32_t ctrl = R32(rec + 0x14 + 4 * c);
            if (!ctrl || !mem::IsCommitted(ctrl + 0x74)) continue;
            if (!kernel::G<uint8_t>(ctrl + 0x20) || kernel::G<uint8_t>(ctrl + 0x22) != kernel::G<uint8_t>(rec + 6)) continue;
            rows.push_back({kernel::G<uint8_t>(ctrl + 0x22), kernel::G<uint8_t>(ctrl + 0x71), c, i, ReadWide(ctrl + 0x26, 32)});
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const StagingRow& a, const StagingRow& b) {
        return a.slot != b.slot ? a.slot < b.slot : a.b71 != b.b71 ? a.b71 < b.b71 : a.controller < b.controller;
    });
    const uint32_t list = R32(screen + 0x164);
    const uint32_t first = list && mem::IsCommitted(list + 0x98) ? R32(list + 0x94) : 0;
    const bool same = first && R32(list + 0x98) >= first && (R32(list + 0x98) - first) >> 5 == rows.size();
    std::vector<std::pair<std::string, uint32_t>> out;
    for (size_t k = 0; k < rows.size(); k++) {
        const uint32_t peer = NetPeerOf(rows[k].lobby_peer);
        if (!peer) continue;
        std::string name = plain(rows[k].name);
        const uint32_t cells = same ? R32(first + 32 * uint32_t(k)) : 0;
        if (cells && R32(first + 32 * uint32_t(k) + 4) >= cells + 3 * 0x14) {
            const uint32_t shown = R32(cells + 0x14 + 4), mech = R32(cells + 2 * 0x14 + 4);
            if (shown && mech && ReadWide(shown, 64) == rows[k].name) name += " (" + plain(ReadWide(mech, 64)) + ")";
        }
        const uint32_t address = R32(peer + kNetPeerAddress);
        bool known = false;
        for (auto& o : out)
            if (o.second == address) o.first += ", " + name, known = true;  // two who share a screen
        if (!known) out.emplace_back(name, address);
    }
    return out;
}

// Staging, after its update ran (from MechAssaultStagingFrame): the free line shows the players, while the screen is
// neither leaving nor counting down (its panel 1000 shows then)
void LanStagingAfter(X86Context& ctx, uint32_t self, uint32_t next) {
    if (Lan()) g_staging_list = R32(self + 0x164);
    // the host's B (the game's "Cancel") goes back to New Game with the game's settings, where A makes the game again
    // with the players in it (they join it again by themselves: src/game/online_menu.cpp, LanGuestPoll), so it says so
    // (j 2026-12-30: the game type, map and settings from inside the lobby)
    if (Lan() && next == 0 && online::HostingNow()) {
        static uint32_t labelled = 0;
        const uint32_t tree = R32(self + 0x50);
        if (tree && tree != labelled) {
            labelled = tree;
            uint32_t w = R32(tree + 0x30);
            for (int guard = 0; w && guard < 256 && mem::IsCommitted(w + 0x94); guard++, w = R32(w + 0x40)) {
                const uint32_t n = R32(w + 0x24);
                if (n && mem::IsCommitted(n) && kernel::ReadCString(n, 16) == "back text") {
                    CallThis(ctx, w, mechassault::Current().set_widget_text,
                             {WideOf(7, FromUtf8(Say("Settings", "Einstellungen", "Paramètres")))});
                    LOGI("lan menu: the host's Staging: B reads Settings (back to New Game, the players come along)");
                    break;
                }
            }
        }
    }
    static uint32_t shown_on = 0;
    static std::string shown;  // the line as last set (the game sets its own words on it while leaving or counting)
    const uint32_t tree = R32(self + 0x50);
    const uint32_t panel = tree ? CallThis(ctx, tree, kFindWidget, {kStagingPanel}) : 0;
    const uint32_t list = R32(self + 0x164);
    const bool listed = list && mem::IsCommitted(list + 0x98);
    // the pings also while the game launches (j 2026-12-29: Start Game need not take them away), not while leaving
    if (Lan() && next == 0 && listed && !kernel::G<uint8_t>(self + 0x160)) StagingPings(ctx, list);
    if (!Lan() || next != 0 || kernel::G<uint8_t>(self + 0x160) || !panel || !(R32(panel + 0x70) & 2)) {
        shown.clear();
        return;
    }
    if (!listed) return;
    const uint32_t b = R32(list + 0x94), e = R32(list + 0x98);
    const uint32_t players = e > b ? (e - b) >> 5 : 0;
    const int most = xnet::LanGameMaxPlayers();  // the game's own most players, as its announcement says
    {
        static int logged = -2;
        if (most != logged) {
            logged = most;
            LOGI("lan menu: Staging: %u players, most %d", players, most);
        }
    }
    const bool host = online::HostingNow();
    char line[128];
    // "1 / 8 players" counts the 8, but a lone count says "1 player" (Nik, issue #20: Staging said "1 players" where
    // no announcement gave the most, as in a game joined by pass code)
    const bool one = most <= 0 && players == 1;
    const std::string what = one ? Say("player", "Spieler", "joueur") : Say("players", "Spieler", "joueurs");
    const std::string you = host ? Say(" - you are the host", " - du bist der Gastgeber", " - vous êtes l'hôte") : "";
    if (most > 0)
        std::snprintf(line, sizeof(line), "%u / %d %s%s", players, most, what.c_str(), you.c_str());
    else
        std::snprintf(line, sizeof(line), "%u %s%s", players, what.c_str(), you.c_str());
    if (shown_on == self && shown == line) return;
    const uint32_t w = CallThis(ctx, tree, kFindWidget, {kStagingLine});
    if (!w) return;
    CallThis(ctx, w, mechassault::Current().set_widget_text, {WideOf(5, FromUtf8(line))});
    shown_on = self;
    shown = line;
}

}  // namespace mechassault

namespace {

// the colour of a ping, as guest memory the cell drawing reads (alpha, red, green, blue)
uint32_t PingColour(int ms) {
    static uint32_t base = 0;
    if (!base) {
        base = mem::AllocSystem(64);
        if (!base) return 0;
        const float colours[3][4] = {{1.0f, 0.36f, 0.92f, 0.30f},   // green
                                     {1.0f, 1.00f, 0.84f, 0.26f},   // yellow
                                     {1.0f, 1.00f, 0.36f, 0.30f}};  // red
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < 4; k++) {
                uint32_t bits;
                std::memcpy(&bits, &colours[c][k], 4);
                W32(base + 16 * uint32_t(c) + 4 * uint32_t(k), bits);
            }
    }
    return base + 16 * uint32_t(ms <= kPingGreen ? 0 : ms <= kPingYellow ? 1 : 2);
}

// two wide strings of our own for a split cell
uint32_t CellText(int slot, const std::u16string& s) {
    static uint32_t base = 0;
    if (!base) base = mem::AllocSystem(3 * 160);
    if (!base) return 0;
    const uint32_t out = base + 160 * uint32_t(slot % 3);
    size_t i = 0;
    for (; i < s.size() && i < 78; i++) kernel::W16(out + 2 * uint32_t(i), uint16_t(s[i]));
    kernel::W16(out + 2 * uint32_t(i), 0);
    return out;
}

}  // namespace

namespace {

// The match's scoreboard (White, Tab on the keyboard) with each player's ping (j 2026-12-28: "it'll be good to also see
// player ping in the tab menu while in a multiplayer game"), in a System Link match only. The board is a list the
// game lays out with 0x85300 (list, game type, ...): Player 235 and two or three columns of numbers, 511 of the list's
// 512. Right after that (0x86B7F, the HUD's board, the list at its +0x78; 0x894C5, the match's end, at +0x58) the
// Player column gives 72 to a last one, Ping. Each row is filled by 0x87100 for a player (esi, the MAPlayer; edi the
// row, ebp the list) and done at 0x87297: its ping goes in the new column, as in Staging (the round trip the game
// measures to that player's PC: StagingPings). This PC's own players and the bots (whose slots no PC has) show none.
void ScoreColumns(X86Context& ctx, uint32_t list) {
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    if (!Lan() || !list || !session || R32(session + 0x35C) == 2 || !mem::IsCommitted(list + kListWidths + 8)) return;
    const uint32_t b = R32(list + kListWidths), e = R32(list + kListWidths + 4);
    if (!b || e < b + 12 || e > b + 16 || (e - b) % 4) return;  // three or four columns, as the game made them
    const uint32_t n = (e - b) / 4;
    const uint32_t v = kernel::CallGuest(ctx, kNew, {4 * (n + 1)});
    if (!v) return;
    constexpr uint32_t kPingWidth = 72;
    for (uint32_t k = 0; k < n; k++) W32(v + 4 * k, R32(b + 4 * k));
    W32(v, R32(b) > kPingWidth + 120 ? R32(b) - kPingWidth : R32(b));
    W32(v + 4 * n, kPingWidth);
    W32(list + kListWidths, v);
    W32(list + kListWidths + 4, v + 4 * (n + 1));
    W32(list + kListWidths + 8, v + 4 * (n + 1));
    SetRowCell(ctx, list + kListHeader, n, u"Ping", 5);
    g_score_list = list;
    g_score_ping_col = n;
    LOG_FIRST(8, "lan menu: the scoreboard gets a Ping column (%u)", n);
}

// the ping to the PC that has the player in network slot `slot`, or -1 (this PC's, a bot's, none measured yet)
int PingOfSlot(X86Context& ctx, uint32_t slot) {
    const uint32_t count = LobbyPeerCount();
    for (uint32_t i = 0; i < count && i < 64; i++) {
        if ((CallThis(ctx, kLobby, kLobbyPeerIn, {i}) & 0xFF) == 0) continue;
        const uint32_t rec = CallThis(ctx, kLobby, kLobbyPeer, {i});
        if (!rec || !mem::IsCommitted(rec + 0x24) || !kernel::G<uint8_t>(rec + 5)) continue;
        if (kernel::G<uint8_t>(rec + 6) == slot) return PingOf(NetPeerOf(i));
    }
    return -1;
}

}  // namespace

void MechAssaultScoreColumnsHud(X86Context& ctx, uint8_t*) {
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    ScoreColumns(ctx, R32(ctx.esi + 0x78));
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
}
void MechAssaultScoreColumnsEnd(X86Context& ctx, uint8_t*) {
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    ScoreColumns(ctx, R32(ctx.esi + 0x58));
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
}
void MechAssaultScoreRowPing(X86Context& ctx, uint8_t*) {
    const uint32_t list = ctx.ebp, player = ctx.esi, row = ctx.edi;
    if (!Lan() || !list || list != g_score_list || !player || !mem::IsCommitted(player + 0xB8)) return;
    const uint32_t b = R32(list + 0x94), e = R32(list + 0x98);
    if (e < b || row >= (e - b) / 32) return;
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    const int ms = PingOfSlot(ctx, (kernel::G<uint16_t>(player + 0xB4) >> 8) & 7);
    char text[24] = "";
    if (ms >= 0) std::snprintf(text, sizeof(text), "%d ms", ms > 999 ? 999 : ms);
    SetRowCell(ctx, b + 32 * row, g_score_ping_col, FromUtf8(text), 5);
    LOG_FIRST(4, "lan menu: scoreboard row %u (slot %u): %d ms", row, (kernel::G<uint16_t>(player + 0xB4) >> 8) & 7, ms);
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
}

// a list's cell is drawn (0xAFA80, thiscall; x, y, width, cell, colour, selected; ret 0x14): in the games list and
// Staging a cell ending in a ping ("12 ms") draws the ping in its colour. A cell that is only the ping takes the colour
// as it is drawn; one with more before it ("1/6  12 ms") is drawn twice, the rest in the list's colour where it always
// was and then the ping alone at the cell's right edge, the cell put back as it was after.
bool MechAssaultListCell(X86Context& ctx, uint8_t*) {
    static bool inside = false;
    if (inside || !Lan()) return false;
    const uint32_t list = ctx.ecx;
    if (!list || (list != g_games_list && list != g_staging_list && list != g_score_list)) return false;
    const uint32_t cell = R32(ctx.esp + 0x10);
    if (!cell || !mem::IsCommitted(cell + 0x14)) return false;
    // (j 2026-12-29: "the icon is a speaker? when it should say ping") Staging's last column, where each player's
    // ping is, is headed by the game's speaker picture (its voice column): drawn as the word Ping instead, the
    // header's cell put back as it was after
    if (list == g_staging_list) {
        const uint32_t hb = R32(list + kListHeader), he = R32(list + kListHeader + 4);
        // (j 2026-12-29: "usually the tick is if a player is ready") the header's first cell, left of Player, is
        // the game's gold tick picture: it read as a ready mark, so it is drawn without its picture (the white
        // ticks on the player rows still show who is ready)
        if (hb && he >= hb + 0x14 * 5 && cell == hb) {
            const uint32_t picture = R32(cell);
            if (!picture) return false;
            W32(cell, 0);
            inside = true;
            CallThis(ctx, list, kDrawCell,
                     {R32(ctx.esp + 4), R32(ctx.esp + 8), R32(ctx.esp + 0xC), cell, R32(ctx.esp + 0x14),
                      R32(ctx.esp + 0x18)});
            inside = false;
            W32(cell, picture);
            LOG_FIRST(1, "lan menu: Staging's header tick left out");
            return true;
        }
        if (hb && he >= hb + 0x14 * 5 && cell == hb + 0x14 * 4) {
            const uint32_t word = CellText(2, u"Ping");
            if (!word) return false;
            const uint32_t picture = R32(cell), was = R32(cell + 4), was_end = R32(cell + 8);
            W32(cell, 0);
            W32(cell + 4, word);
            W32(cell + 8, word + 8);
            inside = true;
            CallThis(ctx, list, kDrawCell,
                     {R32(ctx.esp + 4), R32(ctx.esp + 8), R32(ctx.esp + 0xC), cell, R32(ctx.esp + 0x14),
                      R32(ctx.esp + 0x18)});
            inside = false;
            W32(cell, picture);
            W32(cell + 4, was);
            W32(cell + 8, was_end);
            LOG_FIRST(1, "lan menu: Staging's last column headed Ping (the speaker picture left out)");
            return true;
        }
    }
    const uint32_t text = R32(cell + 4), end = R32(cell + 8);
    if (!text || end <= text) return false;
    const std::u16string s = ReadWide(text, 64);
    if (s.size() < 4 || s.compare(s.size() - 3, 3, u" ms") != 0) return false;
    const size_t digits_end = s.size() - 3;
    size_t i = digits_end;
    while (i > 0 && s[i - 1] >= u'0' && s[i - 1] <= u'9') i--;
    if (i == digits_end || digits_end - i > 4) return false;
    int ms = 0;
    for (size_t k = i; k < digits_end; k++) ms = ms * 10 + int(s[k] - u'0');
    const uint32_t colour = PingColour(ms);
    if (!colour) return false;
    size_t cut = i;
    while (cut > 0 && s[cut - 1] == u' ') cut--;
    if (cut == 0) {
        W32(ctx.esp + 0x14, colour);  // the ping alone: drawn as always, in its colour
        return false;
    }
    const uint32_t font = R32(list + kListFont);
    const std::u16string before = s.substr(0, cut), ping = s.substr(i);
    const uint32_t a = CellText(0, before), b = CellText(1, ping);
    if (!font || !mem::IsCommitted(font + kFontAlign + 4) || !a || !b) return false;
    const uint32_t x = R32(ctx.esp + 4), y = R32(ctx.esp + 8), width = R32(ctx.esp + 0xC);
    const uint32_t own = R32(ctx.esp + 0x14), selected = R32(ctx.esp + 0x18);
    const uint32_t picture = R32(cell), flags = R32(cell + 0x10);
    inside = true;
    W32(cell + 4, a);
    W32(cell + 8, a + 2 * uint32_t(before.size()));
    CallThis(ctx, list, kDrawCell, {x, y, width, cell, own, selected});
    W32(cell, 0);
    W32(cell + 0x10, flags & ~1u);  // its box drawn once
    W32(cell + 4, b);
    W32(cell + 8, b + 2 * uint32_t(ping.size()));
    const uint32_t align = R32(font + kFontAlign);
    W32(font + kFontAlign, 2);
    CallThis(ctx, list, kDrawCell, {x, y, width, cell, colour, selected});
    W32(font + kFontAlign, align);
    W32(cell, picture);
    W32(cell + 0x10, flags);
    W32(cell + 4, text);
    W32(cell + 8, end);
    inside = false;
    return true;
}

namespace {

// (j 2026-12-29: "he could join my LAN match despite being on a different version of the game to me") the games
// list's picked game, when it is from another version: 0 or 2 as KeyVersion says, and that version; else -1
int PickedOtherVersion(uint32_t screen, std::string& version) {
    const uint32_t list = R32(screen + 0x128);
    if (!list || !mem::IsCommitted(list + kListSelected + 4)) return -1;
    const int32_t sel = int32_t(R32(list + kListSelected));
    const uint32_t b = R32(list + 0x94), e = R32(list + 0x98);
    if (sel < 0 || !b || e <= b || uint32_t(sel) >= (e - b) / 32) return -1;
    const uint32_t i = R32(b + 32 * uint32_t(sel) + kRowGame);
    if (i >= kSlotCount) return -1;
    const int r = KeyVersion(kSlots + i * kSlotSize + kSlotKey, version);
    return r == 0 || r == 2 ? r : -1;
}

// the line under the list: three lines at most
std::string OtherVersionLine(int which, const std::string& version) {
    if (which == 0)
        return Say("The host has an older version (v0.8.8 or earlier): it needs to update to play with you.",
                   "Der Host hat eine ältere Version (v0.8.8 oder früher): Er muss aktualisieren, um mit dir zu spielen.",
                   "L'hôte a une version plus ancienne (v0.8.8 ou avant) : il doit mettre le jeu à jour pour jouer avec vous.");
    char text[256];
    std::snprintf(text, sizeof(text),
                  Say("Another version: the host has %s, you have %s. Both need the same one.",
                      "Andere Version: Der Host hat %s, du hast %s. Beide brauchen dieselbe.",
                      "Autre version : l'hôte a %s, vous avez %s. Il faut la même des deux côtés.")
                      .c_str(),
                  version.c_str(), xnet::LanOwnVersion());
    return text;
}

// the box on Start or A
std::string OtherVersionText(int which, const std::string& version) {
    const std::string own = xnet::LanOwnVersion();
    if (which == 0)
        return Say("This game's host has an older version of the game (v0.8.8 or earlier). Everyone needs the same "
                   "version to play together: the host needs to update.",
                   "Der Host dieses Spiels hat eine ältere Version des Spiels (v0.8.8 oder früher). Alle "
                   "brauchen dieselbe Version, um zusammen zu spielen: Der Host muss aktualisieren.",
                   "L'hôte de cette partie a une version plus ancienne du jeu (v0.8.8 ou avant). Tout le monde "
                   "doit avoir la même version pour jouer ensemble : l'hôte doit mettre le jeu à jour.");
    char text[512];
    std::snprintf(text, sizeof(text),
                  Say("This game's host has %s and you have %s. Everyone needs the same version to play together: "
                      "whoever has the older one needs to update.",
                      "Der Host dieses Spiels hat %s, du hast %s. Alle brauchen dieselbe Version, um zusammen zu "
                      "spielen: Wer die ältere hat, muss aktualisieren.",
                      "L'hôte de cette partie a %s et vous avez %s. Tout le monde doit avoir la même version "
                      "pour jouer ensemble : celui qui a la plus ancienne doit mettre le jeu à jour.")
                      .c_str(),
                  version.c_str(), own.c_str());
    return text;
}

// guest memory for a text longer than a scratch slot holds
uint32_t LongWide(int slot, const std::string& s) {
    static uint32_t base = 0;
    if (!base) base = mem::AllocSystem(4 * 1024);
    if (!base) return 0;
    const uint32_t out = base + 1024 * uint32_t(slot & 3);
    const std::u16string w = FromUtf8(s);
    size_t i = 0;
    for (; i < w.size() && i < 510; i++) kernel::W16(out + 2 * uint32_t(i), uint16_t(w[i]));
    kernel::W16(out + 2 * uint32_t(i), 0);
    return out;
}

constexpr uint32_t kButton = 0x1D3B0;       // cdecl (button, 0) -> its state: +8 the time it last went up
constexpr uint32_t kMenuTime = 0x37F66C;    // the menus' time of the frame before
constexpr uint32_t kMessageBox = 0x88B60;   // cdecl (menu, text, title, flags, &style, redraw, menu, 0, 0)
constexpr uint32_t kBoxRedraw = 0x9BD70;
constexpr uint32_t kButtonStart = 4, kButtonA = 8;

}  // namespace

namespace mechassault {

// the games list's line under the list (0x93792, its text at [esp]) while the picked game is from another version
bool LanVersionStatus(X86Context& ctx, uint32_t screen) {
    if (!Lan() || R32(screen + 0x124) == 1) return false;
    std::string version;
    const int which = PickedOtherVersion(screen, version);
    if (which < 0) return false;
    W32(ctx.esp, LongWide(0, OtherVersionLine(which, version)));
    return true;
}

// the games list, each frame before its update (0x93130): Start or A, as the game's own join takes them (0x93394: the
// button's release this frame), on a game from another version shows why in the game's own box, as it does for a game
// that needs content this copy lacks, and the update does not run this frame (true: return 0, its "stay here")
bool LanVersionBlocked(X86Context& ctx, uint32_t screen) {
    if (!Lan() || R32(screen + 0x124) == 1) return false;
    std::string version;
    const int which = PickedOtherVersion(screen, version);
    if (which < 0) return false;
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    bool pressed = false;
    for (uint32_t b : {kButtonStart, kButtonA}) {
        const uint32_t st = kernel::CallGuest(ctx, kButton, {b, 0});
        if (st && mem::IsCommitted(st + 0xC) && R32(st + 8) > R32(kMenuTime)) pressed = true;
    }
    if (!pressed) {
        ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
        return false;
    }
    LOGI("lan menu: the picked game is from another version ('%s', this copy '%s'): not joined", version.c_str(),
         xnet::LanOwnVersion());
    const uint32_t text = LongWide(1, OtherVersionText(which, version));
    const uint32_t title = LongWide(2, Say("UPDATE NEEDED", "UPDATE NÖTIG", "MISE À JOUR REQUISE"));
    kernel::CallGuest(ctx, kMessageBox, {screen, text, title, 1, screen + 0x7C, kBoxRedraw, screen, 0, 0});
    ctx.ecx = ecx, ctx.edx = edx;
    return true;
}

// a join the port makes itself (back to the host's game after a match) only to a game of this version
bool LanPickedOtherVersion(uint32_t screen) {
    std::string version;
    return Lan() && PickedOtherVersion(screen, version) >= 0;
}

}  // namespace mechassault
