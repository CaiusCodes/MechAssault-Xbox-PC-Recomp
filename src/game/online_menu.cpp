// Online Play in the game's own screens (j 2026-12-10: invitation-only games found by a code, "feel native to the
// original game", no overlays, launchers or typed addresses). Rev 1 only, as Online Play is (xdk/online.h); with it
// off or not chosen every hook here leaves the game as it was. Each is a [[hook]] in config/mechassault.toml.
//
// The path: Multiplayer > Online Play (src/game/multiplayer_menu.cpp) > the profile screen (System Link's, Rev 1
// 0x95170) > Online Play's screen, which is the game's Xbox Live lobby (MAMenuOnlineLobby, menus layout 0x313C7C) with
// its own activate and update replaced here: its Quick Match entry reads HOST GAME, its Optimatch entry JOIN GAME, the
// rest are greyed out and hidden, the title reads Online Play and the footer Back. Both ask once for the IP address
// warning (a native yes/no box, Settings::online_direct) before anything is sent.
//   HOST GAME: the game's own New Game screens (MAMenuNetNewGame), set up as System Link's games list sets them up
//     (0x92EF0), and its Staging screen (MAMenuNetLanLobby), whose free line (widget 306) shows the room's code once
//     the server gave one (online::HostCode).
//   JOIN GAME: the game's own name keyboard (MAKeyboardNameEntry) asks for the code: titled JOIN GAME, "Enter pass
//     code", upper case, the keys a code never has (I L O U, space, accents, shift, caps) greyed out (0 and 1
//     stay lit but type nothing, so the D-pad reaches the digit row), seven characters at most. A pad, the mouse or
//     typed keys fill it (keyboard_pad.cpp: letters, digits, Backspace, Enter). Done looks the code up (online::LookUp) and goes on to System Link's games list, titled JOIN GAME, which
//     shows "Connecting. . ." until the code's one game answers the title's search, then joins it as if A were pressed
//     on it; the game's own join and Staging follow. A code that finds no game shows the game's own message for why
//     (Invalid pass code, no longer available, already started, ...) and goes back to the keyboard, code kept.
// The game's message boxes (0x88B60) are modal: they run their own frames until answered.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "app/app.h"
#include "common/release.h"
#include "core/input.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/online.h"

namespace mechassault {
// src/game/lan_menu.cpp: LAN / Virtual LAN in the same screens
void LanProfileChosen(X86Context& ctx);
void LanGamesListFrame(X86Context& ctx, uint32_t self);
void LanWatchProfile(uint32_t screen);
std::vector<std::pair<std::string, uint32_t>> StagingOthers(X86Context& ctx, uint32_t screen);  // lan_menu.cpp
bool PromptsForKeyboard();  // src/common/keyboard_pad.cpp
void SelectMechRandom(uint32_t screen);
bool LanStatusText(X86Context& ctx);
bool LanVersionStatus(X86Context& ctx, uint32_t screen);  // a game from another version (lan_menu.cpp)
bool LanVersionBlocked(X86Context& ctx, uint32_t screen);
bool LanPickedOtherVersion(uint32_t screen);
void LanStagingAfter(X86Context& ctx, uint32_t self, uint32_t next);
void RememberNewGame(X86Context& ctx, uint32_t self);                 // src/game/remember.cpp
void RememberStaging(X86Context& ctx, uint32_t self, uint32_t next);
void StagingMouse(X86Context& ctx, uint32_t self, uint32_t next);  // src/game/staging_mouse.cpp
void StagingStart(X86Context& ctx, uint32_t self, uint32_t next);  // src/game/staging_start.cpp: the host's Start Game
void NetHandlerGuards();  // grinder_net.cpp
namespace plus {
void MenuFrame(X86Context& ctx, uint32_t self);  // src/game/grinder_plus_menu.cpp
}
void TypingFrame();       // src/common/keyboard_pad.cpp: the game's keyboard takes typed keys this frame
std::string TakeTyped();  // and what was typed since: A-Z 0-9, '\b' Backspace, '\r' Enter, '\x7f' Delete, '\x16' paste
std::string TakePasted();  // a paste's text (printable ASCII)
void OfferCopy(const std::string& text);  // Ctrl+C copies this (offered each frame)
bool CopiedWithin(int ms);                 // and did, within that long
}  // namespace mechassault

namespace {

using kernel::R32;
using kernel::W32;

// screens (their registered hashes, read from these words), Rev 1
constexpr uint32_t kLanListHash = 0x3AD89C, kOnlineLobbyHash = 0x3AE8BC, kNewGameHash = 0x3AE8AC,
                   kKeyboardHash = 0x3AED40;
constexpr uint32_t kKeyboardVtable = 0x3145F0;
// functions
constexpr uint32_t kGameText = 0x84D30;       // cdecl (string id) -> the language's wide string
constexpr uint32_t kMessageBox = 0x88B60;     // cdecl (menu, text, title, flags, &style, redraw, menu, 0, 0) -> 1 yes
constexpr uint32_t kBoxStyle = 0x87D40;       // thiscall (style): the box's default size and colours
constexpr uint32_t kBaseUpdate = 0x99C80;     // thiscall menu -> screen hash, 2 back, 0 stay
constexpr uint32_t kBaseActivate = 0x9C640;   // thiscall menu
constexpr uint32_t kLoadLayout = 0x84C80;     // thiscall (menu; path) -> widget tree
constexpr uint32_t kLayoutOn = 0x6A1C0;       // thiscall (tree; bool)
constexpr uint32_t kFindWidget = 0x6A230;     // thiscall (tree; id)
constexpr uint32_t kSetFocus = 0x6A2A0;       // thiscall (menu; widget, 0): the cursor to it (menu +0x10 holds it)
constexpr uint32_t kSession = 0x1CB280;       // cdecl () -> the network session
constexpr uint32_t kSessionLeave = 0x1CAB40, kSessionSetup = 0x1CC210, kSessionMode = 0x1CCA50,
                   kSessionStart = 0x1CCF40;  // thiscall on it, as the games list's activate (0x92EF0) calls them
constexpr uint32_t kRedraw = 0x9BD70;          // the menus' message box redraw
constexpr uint32_t kTextAssign = 0x94E50;      // thiscall (text; begin, end)
constexpr uint32_t kTextInsert = 0x9A770;      // thiscall (text; at, count, char)
constexpr uint32_t kTextErase = 0x9A7E0;       // thiscall (text; at, count)
constexpr uint32_t kRelabel = 0x9A360;         // thiscall (keyboard; upper case)
constexpr uint32_t kStagingBoxUp = 0x847C0;  // thiscall (screen) -> a message box is up over it
constexpr uint32_t kKeyboardActivate = 0x9ABE0, kStagingUpdate = 0xA6360;
constexpr uint32_t kLiveLayout = 0x313C7C;     // "menus\multi\..." of the Xbox Live lobby
constexpr uint32_t kStagingLine = 0x132;       // Staging's free line (Waiting for other players for a guest)
// string ids (text.mgf, all three languages)
enum : uint32_t {
    kBack = 16, kAnswering = 31959, kFailedConnection = 31960, kInvalidCode = 31971, kEnterCode = 31973,
    kEnterName = 31773, kEnterProfile = 31774, kGamesList = 31993, kNoResponse = 32109, kNoLonger = 32110,
    kStarted = 32111, kTooMany = 31902, kUpdateNeeded = 31876, kUnavailable = 31882, kJoinGame = 32134,
    kHostGame = 32294,
};
constexpr size_t kCodeLength = 7;  // online/signal/src/ids.ts CODE_LENGTH
constexpr char kAlphabet[] = "23456789ABCDEFGHJKMNPQRSTVWXYZ";  // online/signal/src/ids.ts

// a widget: name (char*) +0x24, state +0x48 (1 normal, 5 greyed out), id +0x68, flags +0x70 (2 shown), link +0x90
// (the screen it leads to); a tree's widgets from +0x30, each next at +0x40
// the keyboard: its text (wide, begin +0x54, end +0x58), cursor +0x60, tree +0x64, text widget +0x68, Caps Lock light
// +0x6C, accents panel +0x70, Caps Lock +0x50, Shift +0x51, accents +0x52

bool g_code_mode = false;   // Online Play's Join Game: the keyboard asks for a code and the games list joins its game
bool g_auto_joined = false;  // this lookup's game was joined once (pressed A for the player)
uint32_t g_grid_focus = 0;  // the key the cursor was on last frame
int g_grid_way = -1;        // the way steered last frame (a short tap can be over by the frame its move shows)
bool g_restore_new_game = false;  // the host's New Game picked again after a match (NewGameFrame)
// after a match (the game restarts itself): the host back to New Game, each player rejoining the host's code on
// its own, waiting for the host's room to come back (j 2026-12-16: "that's how it should work")
bool g_resume_host = false;
bool g_resume_join = false;
std::chrono::steady_clock::time_point g_rejoin_until{}, g_rejoin_asked{};
bool Rejoining() { return std::chrono::steady_clock::now() < g_rejoin_until; }
bool g_focus_join = false;   // Online Play's screen comes back with JOIN GAME focused (after leaving a joined game)
bool g_removed_out = false;  // the B for that is pressed
bool g_in_code_game = false; // a player who joined by code reached the game's Staging (leaving it: Online Play's screen)
bool g_kb_coded = false;     // the keyboard wears the pass code look
std::string g_typed;         // the code last typed, given back when the keyboard comes back
std::u16string g_name;       // the name the keyboard held before it asked for a code
std::u16string g_left;       // and what it held last while it asked
std::vector<std::pair<uint32_t, uint32_t>> g_greyed;  // keys greyed out, with their states before
uint32_t g_host_w = 0, g_join_w = 0;  // Online Play's two entries
bool g_list_titled = false;  // the games list reads JOIN GAME
bool g_retype = false;       // a code found no game: Online Play's screen goes straight back to the keyboard
int g_boxes = 0;             // a message box of ours is up

bool Active() { return mechassault::Rev1() && online::Enabled(); }
bool Coding() { return g_code_mode && Active(); }

uint32_t CallThis(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
uint32_t GameText(X86Context& ctx, uint32_t id) { return kernel::CallGuest(ctx, kGameText, {id}); }

// guest memory for our own wide strings and a word to answer into, made once
uint32_t Scratch(int slot) {
    static uint32_t base = 0;
    if (!base) base = mem::AllocSystem(4 * 512);
    return base ? base + 512 * uint32_t(slot & 3) : 0;
}
// the keyboard's own message boxes' style (0x9A860: the default, 400 by 120)
uint32_t KeyboardBoxStyle(X86Context& ctx) {
    static uint32_t style = 0;
    if (!style && (style = mem::AllocSystem(0x40)) != 0) {
        CallThis(ctx, style, kBoxStyle, {});
        W32(style, 0x190);
        W32(style + 4, 0x78);
    }
    return style;
}
// UTF-8 (the Basic Multilingual Plane is enough for these) into a scratch slot as a wide string
uint32_t Wide(int slot, const std::string& s) {
    const uint32_t out = Scratch(slot);
    if (!out) return 0;
    uint32_t n = 0;
    for (size_t i = 0; i < s.size() && n < 255;) {
        uint32_t c = uint8_t(s[i]);
        size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : 3;
        if (len == 2 && i + 1 < s.size()) c = ((c & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F);
        if (len == 3 && i + 2 < s.size()) c = ((c & 0x0F) << 12) | ((uint8_t(s[i + 1]) & 0x3F) << 6) | (uint8_t(s[i + 2]) & 0x3F);
        i += len;
        kernel::W16(out + 2 * n++, uint16_t(c));
    }
    kernel::W16(out + 2 * n, 0);
    return out;
}

// our own texts in the game's language (Settings::language: 1 English, 3 German, 4 French), in its own words where
// it has them (its German and French say Code for pass code)
std::string Say(const char* en, const char* de, const char* fr) {
    const uint32_t lang = app::Get().language;
    return lang == 3 ? de : lang == 4 ? fr : en;
}
std::string TitleText() { return Say("Online Play", "Online-Spiel", "Jeu en ligne"); }
std::string WarningTitle() { return Say("WARNING", "WARNUNG", "AVERTISSEMENT"); }
std::string WarningText() {
    return Say("Online Play connects you directly to the other players, so they can see your IP address. Only give "
               "your game's pass code to people you trust. Do you want to continue?",
               "Beim Online-Spiel wirst du direkt mit den anderen Spielern verbunden, die so deine IP-Adresse sehen "
               "können. Gib den Code deines Spiels nur Leuten, denen du vertraust. Möchtest du fortfahren?",
               "Le jeu en ligne vous connecte directement aux autres joueurs, qui peuvent ainsi voir votre adresse "
               "IP. Ne donnez le code de votre partie qu'à des personnes de confiance. Voulez-vous continuer ?");
}
std::string WaitingHostText() {
    return Say("Waiting for the host to start the next game. . .", "Warte auf das nächste Spiel des Gastgebers. . .",
               "En attente de la prochaine partie de l'hôte. . .");
}
std::string HostAwayText() {  // from Nik's Android port (issue #20)
    return Say("Waiting for the host to come back. . .", "Warte auf die Rückkehr des Gastgebers. . .",
               "En attente du retour de l'hôte. . .");
}
// the host's X in Staging (online::Remove)
std::string RemoveText(const std::string& name) {
    return Say("Remove ", "", "Exclure ") + name +
           Say(" from this game? They can't come back in with this pass code.",
               " aus diesem Spiel entfernen? Mit diesem Code ist dann kein Beitritt mehr möglich.",
               " de cette partie ? Ce code ne lui permettra plus de revenir.");
}
std::string BlockText(const std::string& name) {
    return Say("Also block ", "Auch künftig blockieren: ", "Bloquer aussi ") + name +
           Say("? They can't join any game you host.", "? Kein Beitritt mehr zu Spielen, die du veranstaltest.",
               " ? Vos prochaines parties lui seront fermées.");
}
std::string RemovedText() {
    return Say("The host removed you from this game.", "Der Gastgeber hat dich aus diesem Spiel entfernt.",
               "L'hôte vous a exclu de cette partie.");
}
std::string RemoveHint() {
    return std::string(mechassault::PromptsForKeyboard() ? "   1" : "   X") +
           Say(": remove a player", ": Spieler entfernen", " : exclure un joueur");
}
std::string NoServerShort() {
    return Say("Can't reach the Online Play server.", "Online-Server nicht erreichbar.",
               "Serveur de jeu en ligne injoignable.");
}
std::string NoServerText() {
    return Say("Can't reach the Online Play server. Check your internet connection, then try again.",
               "Der Online-Server ist nicht erreichbar. Prüfe deine Internetverbindung und versuche es erneut.",
               "Impossible de joindre le serveur de jeu en ligne. Vérifiez votre connexion Internet, puis réessayez.");
}
std::string NoGameText() {
    return Say("No game has this pass code. Check the code with the host.",
               "Kein Spiel hat diesen Code. Prüfe den Code beim Gastgeber.",
               "Aucune partie n'a ce code. Vérifiez le code auprès de l'hôte.");
}
std::string FullText() { return Say("This game is full.", "Dieses Spiel ist voll.", "Cette partie est complète."); }
std::string VersionText() {
    return Say("This game uses a different version of MechAssault or different downloadable content.",
               "Dieses Spiel verwendet eine andere Version von MechAssault oder andere herunterladbare Inhalte.",
               "Cette partie utilise une autre version de MechAssault ou un autre contenu téléchargeable.");
}
std::string CodeLabel() { return Say("Pass code: ", "Code: ", "Code : "); }
// after the host's code, on a PC without a controller: how to copy it, then that it was
std::string CopyHint() { return Say("   (Ctrl+C to copy)", "   (Strg+C kopiert)", "   (Ctrl+C pour copier)"); }
std::string CopiedNote() { return Say("   (copied)", "   (kopiert)", "   (copi\u00e9)"); }

// mechassault-recomp patch (j, 2026-12-10): in Online Play, the game's "Unable to connect to all players in this
// game." (its error 0x80000012, shown while a match loads when a player cannot be reached) also suggests System Link
// over a virtual LAN. The error's English, German and French texts (Rev 1 0x377680, in its table of errors) point at
// ours in Online Play and at the game's own otherwise; nothing else changes. The game's German and French also say
// try again, and their names for System Link are its own menus' (SYSTEM LINK, LIAISON MULTICONSOLE)
// (the game's own text for it, 0x1CCFF6: by language, 4 French, 3 German, else English)
constexpr uint32_t kConnectError = 0x377670, kConnectErrorCode = 0x80000012, kConnectErrorTexts = kConnectError + 0x10;
constexpr uint32_t kConnectErrorOwn[3] = {0x3372A8, 0x337208, 0x337168};
uint32_t GuestWide(const char16_t* s) {
    size_t n = 0;
    while (s[n]) n++;
    const uint32_t out = mem::AllocSystem(uint32_t(2 * (n + 1)));
    if (!out) return 0;
    for (size_t i = 0; i <= n; i++) kernel::W16(out + 2 * uint32_t(i), uint16_t(s[i]));
    return out;
}
void ConnectFailureText(bool online) {
    static uint32_t original[3] = {}, ours[3] = {};
    static bool ready = false, failed = false;
    if (failed || !mechassault::Rev1()) return;
    if (!ready) {
        if (R32(kConnectError) != kConnectErrorCode) {
            failed = true;
            LOGW("online: the connection error's table entry is not where it was looked for");
            return;
        }
        for (int i = 0; i < 3; i++) {
            original[i] = R32(kConnectErrorTexts + 4 * uint32_t(i));
            if (original[i] != kConnectErrorOwn[i]) failed = true;
        }
        if (failed) {
            LOGW("online: the connection error's texts are not the game's own; left as they are");
            return;
        }
        ours[0] = GuestWide(u"Unable to connect to all players in this game. If this keeps happening, try LAN / Virtual "
                            u"LAN over a virtual LAN.");
        ours[1] = GuestWide(u"Keine Verbindung mit allen Spielern in diesem Spiel. Versuchen Sie es erneut oder, wenn "
                            u"das Problem bleibt, über LAN / VIRTUELLES LAN in einem virtuellen LAN.");
        ours[2] = GuestWide(u"Impossible de se connecter avec tous les joueurs de cette partie. Réessayez ou, si le "
                            u"problème persiste, utilisez LAN / LAN VIRTUEL sur un réseau local virtuel.");
        if (!ours[0] || !ours[1] || !ours[2]) {
            failed = true;
            return;
        }
        ready = true;
    }
    static bool shown = false;
    if (online == shown) return;
    const uint32_t* want = online ? ours : original;
    for (int i = 0; i < 3; i++) W32(kConnectErrorTexts + 4 * uint32_t(i), want[i]);
    shown = online;
    LOGI("online: the connection error %s", online ? "suggests System Link over a virtual LAN" : "is the game's own");
}

// the game's message box: OK (flags 1) or yes/no (0x12); 1 for yes. Over a menu (drawn behind it each frame) in the
// menu's own style (+0x7C), as its menus call it; with no menu, as the keyboard calls it.
uint32_t Box(X86Context& ctx, uint32_t menu, uint32_t text, uint32_t title, uint32_t flags) {
    if (!text) return 0;
    const uint32_t style = menu ? menu + 0x7C : KeyboardBoxStyle(ctx);
    if (!style) return 0;
    g_boxes++;
    if (std::getenv("XBE_MENULOG")) LOGI("menulog: box up");
    const uint32_t r = kernel::CallGuest(ctx, kMessageBox, {menu, text, title, flags, style, menu ? kRedraw : 0u,
                                                            flags == 0x12 ? menu : 0u, 0u, 0u});
    g_boxes--;
    if (std::getenv("XBE_MENULOG")) LOGI("menulog: box answered %u", r);
    return r;
}

// a tree's widget by the name its layout gives it; the nth of that name
uint32_t Named(uint32_t tree, const char* name, int nth = 0) {
    if (!tree || !mem::IsCommitted(tree + 0x34)) return 0;
    const size_t len = std::strlen(name) + 1;
    uint32_t w = R32(tree + 0x30);
    for (int guard = 0; w && guard < 256; guard++, w = R32(w + 0x40)) {
        if (!mem::IsCommitted(w + 0x94)) return 0;
        const uint32_t n = R32(w + 0x24);
        if (n && mem::IsCommitted(n) && mem::IsCommitted(n + uint32_t(len)) &&
            std::memcmp(kernel::HostPtr(n), name, len) == 0 && nth-- == 0)
            return w;
    }
    return 0;
}
void LogTree(const char* what, uint32_t tree) {
    static int logged = 0;
    if (!tree || logged > 8 || !mem::IsCommitted(tree + 0x34)) return;
    logged++;
    std::string names;
    uint32_t w = R32(tree + 0x30);
    for (int guard = 0; w && guard < 256; guard++, w = R32(w + 0x40)) {
        if (!mem::IsCommitted(w + 0x94)) break;
        const uint32_t n = R32(w + 0x24);
        names += "'" + (n && mem::IsCommitted(n) ? kernel::ReadCString(n, 40) : std::string("?")) + "'";
        char extra[96];
        std::snprintf(extra, sizeof(extra), "(id %u x %d y %d state %u flags %X link %08X) ", R32(w + 0x68),
                      int(R32(w + 0x58)), int(R32(w + 0x5C)), R32(w + 0x48), R32(w + 0x70), R32(w + 0x90));
        names += extra;
        if (names.size() > 3000) {  // the log's lines have a limit: the rest on lines of their own
            LOGI("online menu: %s: %s", what, names.c_str());
            names.clear();
        }
    }
    if (!names.empty()) LOGI("online menu: %s: %s", what, names.c_str());
}

void SetText(X86Context& ctx, uint32_t w, uint32_t text) {
    if (w && text) CallThis(ctx, w, mechassault::Current().set_widget_text, {text});  // copied into the game's heap
}
void SetState(X86Context& ctx, uint32_t w, uint32_t state) {
    if (w && R32(w + 0x48) != state) CallThis(ctx, w, mechassault::Current().set_widget_state, {state});
}
void Show(uint32_t w, bool on) {
    if (w) W32(w + 0x70, on ? R32(w + 0x70) | 2 : R32(w + 0x70) & ~2u);
}

// the keyboard's text
std::u16string ReadText(uint32_t kb) {
    std::u16string s;
    const uint32_t b = R32(kb + 0x54), e = R32(kb + 0x58);
    if (!b || e < b || e - b > 512 || !mem::IsCommitted(b) || !mem::IsCommitted(e)) return s;
    for (uint32_t p = b; p < e; p += 2) s.push_back(char16_t(kernel::R16(p)));
    return s;
}
void WriteText(X86Context& ctx, uint32_t kb, const std::u16string& s) {
    const uint32_t buf = Scratch(3);
    if (!buf) return;
    const size_t n = std::min<size_t>(s.size(), 255);
    for (size_t i = 0; i < n; i++) kernel::W16(buf + 2 * uint32_t(i), uint16_t(s[i]));
    kernel::W16(buf + 2 * uint32_t(n), 0);
    CallThis(ctx, kb + 0x54, kTextAssign, {buf, buf + 2 * uint32_t(n)});
    W32(kb + 0x60, uint32_t(n));
}
void ShowText(X86Context& ctx, uint32_t kb) {
    if (const uint32_t w = R32(kb + 0x68)) SetText(ctx, w, R32(kb + 0x54));
}

bool InAlphabet(char16_t c) { return c < 0x80 && c && std::strchr(kAlphabet, char(c)) != nullptr; }
// the keyboard's keys (their ids, table 0x371F0C): '1'..'9' 11..19, '0' 20, a..j 22..31, k..z 33..48
bool KeyAllowed(uint32_t id) {
    if (id >= 12 && id <= 19) return true;  // 2..9
    if (id >= 22 && id <= 48 && id != 32) return id != 30 && id != 34 && id != 37 && id != 43;  // not i l o u
    return false;
}
// the names of the keys a code never uses, greyed out. Not '1' and '0', which only type nothing: greyed, they kept
// the D-pad off the digit row altogether (2026-12-11: Up from the letters and Right from Done passed it by)
constexpr const char* kGreyKeys[] = {"i", "l", "o", "u", "Space", "Accents", "Shift", "Caps Lock"};

// keys a code never uses that mean nothing for one either: hidden, not only greyed (2026-12-15: greyed keys look no
// different on this screen, so Shift, Caps Lock, Accents and Space looked usable and did nothing)
constexpr const char* kHideKeys[] = {"Space", "Accents", "Shift", "Caps Lock", "CAPS LOCK BOX", "ACCENTS BOX"};
std::vector<std::pair<uint32_t, uint32_t>> g_hidden;  // widgets hidden, with their flags before

void DressKeyboard(X86Context& ctx, uint32_t kb) {
    const uint32_t tree = R32(kb + 0x64);
    LogTree("keyboard", tree);
    SetText(ctx, Named(tree, "ENTER NAME"), GameText(ctx, kJoinGame));
    SetText(ctx, Named(tree, "Enter Player Profile"), GameText(ctx, kEnterCode));
    kernel::G<uint8_t>(kb + 0x50) = 1;  // Caps Lock: letters go in upper case
    kernel::G<uint8_t>(kb + 0x51) = 0;
    kernel::G<uint8_t>(kb + 0x52) = 0;
    Show(R32(kb + 0x70), false);  // the accents
    // relabelled first: it sets the keys' states itself, which undid the greying when it came after (2026-12-15: the
    // cursor stopped on Space and the other greyed keys)
    CallThis(ctx, kb, kRelabel, {1});
    if (!g_kb_coded) {
        g_greyed.clear();
        g_hidden.clear();
        for (const char* name : kGreyKeys)
            if (const uint32_t w = Named(tree, name)) g_greyed.push_back({w, R32(w + 0x48)});
        for (const char* name : kHideKeys)
            if (const uint32_t w = Named(tree, name)) g_hidden.push_back({w, R32(w + 0x70)});
    }
    // the cursor on a key that shows it (2026-12-15: the keyboard opened with it on Space, now hidden, so no key
    // looked chosen until the first move): A for a new code, Done for one given back to correct
    const uint32_t focus = R32(kb + 0x10);
    const bool usable = focus && std::none_of(g_greyed.begin(), g_greyed.end(), [&](auto& g) { return g.first == focus; }) &&
                        std::none_of(g_hidden.begin(), g_hidden.end(), [&](auto& h) { return h.first == focus; });
    if (!usable || !g_kb_coded) {
        const uint32_t want = Named(tree, g_typed.size() == kCodeLength ? "Done" : "a");
        if (want && want != focus) CallThis(ctx, kb, kSetFocus, {want, 0});
    }
    for (auto& [w, state] : g_greyed) SetState(ctx, w, 5);  // the cursor passes them by (0x69EA0)
    for (auto& [w, flags] : g_hidden) Show(w, false);
    LOGI("online menu: the code keyboard: %zu keys passed by, %zu hidden", g_greyed.size(), g_hidden.size());
    g_grid_focus = 0;
    g_kb_coded = true;
}

void UndressKeyboard(X86Context& ctx, uint32_t kb) {
    const uint32_t tree = R32(kb + 0x64);
    SetText(ctx, Named(tree, "ENTER NAME"), GameText(ctx, kEnterName));
    SetText(ctx, Named(tree, "Enter Player Profile"), GameText(ctx, kEnterProfile));
    for (auto& [w, flags] : g_hidden) W32(w + 0x70, flags);
    g_hidden.clear();
    for (auto& [w, state] : g_greyed) SetState(ctx, w, state);
    g_greyed.clear();
    kernel::G<uint8_t>(kb + 0x50) = 0;
    kernel::G<uint8_t>(kb + 0x51) = 0;
    CallThis(ctx, kb, kRelabel, {0});
    g_kb_coded = false;
}

std::string CodeOf(const std::u16string& s) {
    std::string code;
    for (char16_t c : s) {
        if (c == ' ') continue;
        if (c >= 'a' && c <= 'z') c = char16_t(c - 'a' + 'A');
        code.push_back(c < 0x80 ? char(c) : '?');
    }
    return code;
}
bool ValidCode(const std::string& code) {
    if (code.size() != kCodeLength) return false;
    for (char c : code)
        if (!InAlphabet(char16_t(c))) return false;
    return true;
}

// a paste's code (j 2026-12-15: Ctrl+V, forgiving of how the code was written down): the last run of the text that
// reads as a whole code once upper case, spaces and dashes are taken out ("Pass code: abc-2345" gives ABC2345); else,
// for a short paste, its characters that a code may have; else nothing
std::string CodeFromPaste(const std::string& raw) {
    std::string up;
    for (char c : raw) up.push_back(c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c);
    std::string found, run;
    auto end_run = [&] {
        if (ValidCode(run)) found = run;
        run.clear();
    };
    for (char c : up) {
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) run.push_back(c);
        else if (c != ' ' && c != '-' && c != '_' && c != '.') end_run();
    }
    end_run();
    if (found.empty()) {  // words: "code ABC2345 thanks" has no run of seven, but has a word
        for (char c : up + " ") {
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) run.push_back(c);
            else end_run();
        }
    }
    if (!found.empty()) return found;
    std::string some;
    for (char c : up)
        if (c != ' ' && c != '-') some.push_back(c);
    if (some.size() > kCodeLength) return {};
    std::string out;
    for (char c : some)
        if (InAlphabet(char16_t(c))) out.push_back(c);
    return out;
}

// Done: the code is looked up and the games list waits for its game
uint32_t Submit(X86Context& ctx, uint32_t kb) {
    const std::string code = CodeOf(ReadText(kb));
    if (!ValidCode(code)) {
        Box(ctx, 0, GameText(ctx, kInvalidCode), 0, 1);  // as the keyboard's own boxes: no title
        return 0;
    }
    g_typed = code;
    g_auto_joined = false;
    online::LookUp(code);
    LOGI("online menu: joining by code");
    return R32(kLanListHash);
}

// Online Play's entries: once each visit, the IP address warning first, and nothing while the server is paused or
// wants a newer build
bool MayGoOnline(X86Context& ctx, uint32_t menu) {
    const online::ServiceState s = online::ServerState();
    if (s == online::ServiceState::Paused || s == online::ServiceState::Update) {
        Box(ctx, menu, GameText(ctx, s == online::ServiceState::Paused ? kUnavailable : kUpdateNeeded), 0, 1);
        return false;
    }
    if (online::DirectAccepted()) return true;
    if (Box(ctx, menu, Wide(0, WarningText()), Wide(1, WarningTitle()), 0x12) != 1) return false;
    online::AcceptDirect();
    return true;
}

// why a code found no game, in the game's own words where it has them
uint32_t LookupText(X86Context& ctx, online::Lookup st) {
    using L = online::Lookup;
    switch (st) {
        case L::NoRoom: return Wide(0, NoGameText());  // a code of the right form that no game has
        case L::Closed: return GameText(ctx, kNoLonger);
        case L::Started: return GameText(ctx, kStarted);
        case L::Full: return Wide(0, FullText());
        case L::Removed: return Wide(0, RemovedText());
        case L::Version: return Wide(0, VersionText());
        case L::Limit: return GameText(ctx, kTooMany);
        case L::Paused: return GameText(ctx, kUnavailable);
        case L::Update: return GameText(ctx, kUpdateNeeded);
        case L::NoAnswer: return GameText(ctx, kNoResponse);
        case L::Unreachable: return Wide(0, NoServerText());
        default: return GameText(ctx, kFailedConnection);  // Failed
    }
}

uint32_t ListCount(uint32_t list) {
    if (!list) return 0;
    const uint32_t b = R32(list + 0x94), e = R32(list + 0x98);
    return e > b ? (e - b) >> 5 : 0;
}

}  // namespace

// the profile screen (0x95170) leaves for System Link's games list (eax its hash, 0x9582D): Online Play's screen instead
void MechAssaultOnlineProfileDone(X86Context& ctx, uint8_t*) {
    mechassault::LanProfileChosen(ctx);
    if (!Active() || ctx.eax != R32(kLanListHash)) return;
    if (const uint32_t lobby = R32(kOnlineLobbyHash)) ctx.eax = lobby;
}

// Online Play's screen comes up (MAMenuOnlineLobby's activate, 0x95C80, replaced): no Xbox Live sign-in
bool MechAssaultOnlineLobbyActivate(X86Context& ctx, uint8_t*) {
    if (!Active()) return false;
    const uint32_t self = ctx.ecx;
    for (uint32_t o = 0x124; o < 0x128; o++) kernel::G<uint8_t>(self + o) = 0;
    kernel::G<uint8_t>(self + 0x124) = 1;  // leaving asks nothing (its leave, 0x95970, asked to sign out of Xbox Live)
    g_code_mode = false;
    g_rejoin_until = {};
    online::LookUp("");
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    CallThis(ctx, session, kSessionLeave, {});
    CallThis(ctx, session, kSessionSetup, {0, 8, 0, 0x30D4, 0x800});
    CallThis(ctx, session, kSessionMode, {0});  // System Link
    CallThis(ctx, session, kSessionStart, {});
    if (!R32(self + 0x50)) W32(self + 0x50, CallThis(ctx, self, kLoadLayout, {kLiveLayout}));
    const uint32_t tree = R32(self + 0x50);
    if (tree) CallThis(ctx, tree, kLayoutOn, {1});
    CallThis(ctx, self, kBaseActivate, {});
    if (!tree) return true;
    LogTree("Online Play", tree);
    SetText(ctx, Named(tree, "Title"), Wide(0, TitleText()));
    SetText(ctx, Named(tree, "back text"), GameText(ctx, kBack));
    g_host_w = Named(tree, "Quickmatch");
    g_join_w = Named(tree, "Optimatch");
    SetText(ctx, g_host_w, GameText(ctx, kHostGame));
    SetText(ctx, g_join_w, GameText(ctx, kJoinGame));
    for (uint32_t w : {g_host_w, g_join_w})
        if (w && R32(w + 0x48) == 5) SetState(ctx, w, 1);
    if (g_focus_join && g_join_w) CallThis(ctx, self, kSetFocus, {g_join_w, 0});
    g_focus_join = false;
    for (const char* name : {"Host Game", "Friends", "Stats", "Download Content"})
        if (const uint32_t w = Named(tree, name)) {
            SetState(ctx, w, 5);  // the cursor passes it by
            Show(w, false);
        }
    return true;
}

// Online Play's screen, each frame (MAMenuOnlineLobby's update, 0x95F80, replaced)
bool MechAssaultOnlineLobbyUpdate(X86Context& ctx, uint8_t*) {
    if (!Active()) return false;
    const uint32_t self = ctx.ecx;
    uint32_t r = CallThis(ctx, self, kBaseUpdate, {});
    if ((g_resume_host || g_resume_join) && r == 0) {
        const bool host = g_resume_host;
        g_resume_host = g_resume_join = false;
        if (MayGoOnline(ctx, self)) {
            if (host) {
                g_code_mode = false;
                g_restore_new_game = true;
                online::LookUp("");
                ctx.eax = R32(kNewGameHash);
            } else {
                g_code_mode = true;
                g_rejoin_until = std::chrono::steady_clock::now() + std::chrono::seconds(120);
                ctx.eax = R32(kKeyboardHash);
            }
            return true;
        }
    }
    if (g_retype) {
        g_retype = false;
        if (r == 0) {
            g_code_mode = true;
            ctx.eax = R32(kKeyboardHash);
            return true;
        }
    }
    const bool host = r > 2 && g_host_w && r == R32(g_host_w + 0x90);
    const bool join = r > 2 && g_join_w && r == R32(g_join_w + 0x90);
    if (host || join) {
        if (!MayGoOnline(ctx, self)) {
            r = 0;
        } else if (host) {
            g_code_mode = false;
            online::LookUp("");
            r = R32(kNewGameHash);
        } else {
            g_code_mode = true;
            r = R32(kKeyboardHash);
        }
    }
    ctx.eax = r;
    return true;
}

// the keyboard comes up (0x9ABE0): asking for a code, or back to asking for a name
bool MechAssaultKeyboardActivate(X86Context& ctx, uint8_t*) {
    static bool inside = false;
    if (inside) return false;
    const uint32_t kb = ctx.ecx;
    const bool code = Coding();
    if (!code && !g_kb_coded) return false;
    if (!code) {
        // the name it held before, unless its screen gave it another since
        if (R32(kb + 0x64) && ReadText(kb) == g_left) WriteText(ctx, kb, g_name);
        inside = true;
        CallThis(ctx, kb, kKeyboardActivate, {});
        inside = false;
        UndressKeyboard(ctx, kb);
        return true;
    }
    if (!g_kb_coded) g_name = ReadText(kb);
    online::LookUp("");
    g_auto_joined = false;
    inside = true;
    CallThis(ctx, kb, kKeyboardActivate, {});
    inside = false;
    DressKeyboard(ctx, kb);
    std::u16string typed(g_typed.begin(), g_typed.end());
    WriteText(ctx, kb, typed);
    g_left = typed;
    ShowText(ctx, kb);
    return true;
}

// the code keyboard's cursor on a plain grid (2026-12-15: the game moves it by the keys' distances, so Right from Z
// went up to Q and Backspace, drawn wide to Z's right, could only be reached from R): rows of the keys as drawn, Done
// left of the digits, Backspace under Q to T; keys a code never has are passed over as the game passes them
constexpr const char* kGridRows[4][11] = {
    {"Done", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0"},
    {"Done", "a", "b", "c", "d", "e", "f", "g", "h", "i", "j"},
    {"Done", "k", "l", "m", "n", "o", "p", "q", "r", "s", "t"},
    {"Done", "u", "v", "w", "x", "y", "z", "Backspace", "Backspace", "Backspace", "Backspace"},
};
bool GridSkipped(const char* name) {
    return !std::strcmp(name, "i") || !std::strcmp(name, "l") || !std::strcmp(name, "o") || !std::strcmp(name, "u");
}
bool GridFind(const std::string& name, int& row, int& col) {
    if (name == "Done") {
        row = 0, col = 0;
        return true;
    }
    for (int r = 0; r < 4; r++)
        for (int c = 1; c < 11; c++)
            if (name == kGridRows[r][c]) {
                row = r, col = c;
                if (name == "Backspace") col = 8;  // Up goes to R, the middle of what it lies under
                return true;
            }
    return false;
}
// where the cursor should go from the key `from` steered that way (0 up, 1 down, 2 left, 3 right): its name, or
// nothing to leave the game's choice
const char* GridMove(const std::string& from, int dir) {
    int r, c;
    if (!GridFind(from, r, c)) return nullptr;
    const char* here = kGridRows[r][c];
    if (dir == 2 || dir == 3) {
        const int step = dir == 3 ? 1 : -1;
        for (int k = c + step; k >= 0 && k < 11; k += step) {
            const char* n = kGridRows[r][k];
            if (std::strcmp(n, here) && !GridSkipped(n)) return n;
        }
        return here;  // the row's end: it stays
    }
    if (c == 0) return dir == 1 ? "a" : "Done";  // Done: Down to A, Up stays
    const int nr = r + (dir == 1 ? 1 : -1);
    if (nr < 0 || nr > 3) return here;
    // straight up or down, or the nearest key beside it that a code has
    for (int d = 0; d < 11; d++)
        for (int k : {c - d, c + d})
            if (k >= 1 && k < 11 && !GridSkipped(kGridRows[nr][k])) return kGridRows[nr][k];
    return here;
}
// the way the player is steering, as the title read the controller this frame: 0 up, 1 down, 2 left, 3 right, -1 none
int SteeredWay() {
    const input::Pad p = input::LastTitleRead(0);
    if (p.buttons & 1) return 0;
    if (p.buttons & 2) return 1;
    if (p.buttons & 4) return 2;
    if (p.buttons & 8) return 3;
    constexpr int kTilt = 16000;
    if (p.ly > kTilt) return 0;
    if (p.ly < -kTilt) return 1;
    if (p.lx < -kTilt) return 2;
    if (p.lx > kTilt) return 3;
    return -1;
}

// the cursor moved by the game this frame: put where the grid says, if the player steered it
void GridFrame(X86Context& ctx, uint32_t kb) {
    const uint32_t tree = R32(kb + 0x64);
    const uint32_t now = R32(kb + 0x10);
    if (tree && now && g_grid_focus && now != g_grid_focus && mem::IsCommitted(g_grid_focus + 0x28)) {
        int way = SteeredWay();
        if (way < 0) way = g_grid_way;
        const uint32_t n = R32(g_grid_focus + 0x24);
        if (way >= 0 && n && mem::IsCommitted(n)) {
            const std::string from = kernel::ReadCString(n, 40);
            if (const char* want = GridMove(from, way))
                if (const uint32_t w = Named(tree, want); w && w != now) {
                    if (std::getenv("XBE_MENULOG")) LOGI("menulog: grid %s way %d -> %s", from.c_str(), way, want);
                    CallThis(ctx, kb, kSetFocus, {w, 0});
                    g_grid_focus = R32(kb + 0x10);
                    g_grid_way = SteeredWay();
                    return;
                }
        }
    }
    g_grid_focus = now;
    g_grid_way = SteeredWay();
}

// a key of the keyboard is chosen (its action, 0x9A860, ret 4: the widget): only what a code has
bool MechAssaultKeyboardPress(X86Context& ctx, uint8_t*) {
    if (!g_kb_coded || !Coding()) return false;
    const uint32_t kb = ctx.ecx, w = R32(ctx.esp + 4);
    if (!w) return false;
    const uint32_t id = R32(w + 0x68);
    if (id == 5 || id == 6 || id == 7) return false;  // the cursor's arrows and Backspace, as ever
    if (id == 4) {
        ctx.eax = Submit(ctx, kb);  // Done
        return true;
    }
    const size_t length = ReadText(kb).size();
    if (id >= 10 && KeyAllowed(id) && length < kCodeLength) return false;  // the keyboard puts it in, upper case
    ctx.eax = 0;
    return true;
}

// developers' tests only (XBE_MENULOG, scripts/online_harness.py): the screen now up, by its layout's first widget's
// name, logged when it changes, so a test can wait for a screen before it presses anything
void LogScreen(uint32_t self) {
    static const bool on = std::getenv("XBE_MENULOG") != nullptr;
    static std::string last;
    if (!on || !self || !mem::IsCommitted(self + 0x68)) return;
    const uint32_t tree = R32(self) == kKeyboardVtable ? R32(self + 0x64) : R32(self + 0x50);
    if (!tree || !mem::IsCommitted(tree + 0x34)) return;
    const uint32_t w = R32(tree + 0x30);
    if (!w || !mem::IsCommitted(w + 0x28)) return;
    const uint32_t n = R32(w + 0x24);
    char vt[16];
    std::snprintf(vt, sizeof(vt), "%08X", R32(self));
    const std::string name = (n && mem::IsCommitted(n) ? kernel::ReadCString(n, 40) : std::string("?")) + "' vt " + vt;
    if (name != last) {
        last = name;
        LOGI("menulog: screen '%s", name.c_str());
    }
    // and the widget with the focus, when that changes
    static uint32_t last_focus = 0;
    const uint32_t f = R32(self + 0x10);
    if (f == last_focus) return;
    last_focus = f;
    if (!f || !mem::IsCommitted(f + 0x28)) return;
    const uint32_t fn = R32(f + 0x24);
    LOGI("menulog: focus '%s'", fn && mem::IsCommitted(fn) ? kernel::ReadCString(fn, 40).c_str() : "?");
}

// LAN / Virtual LAN after a match (j 2026-12-16: the Online Play polish there too). The game restarts itself after
// a match: the host comes back to New Game, which picks the same game and goes on to its Staging, as Online Play's
// host does; a player comes back to the games list, which joins that host's game again once it is listed (found by
// its row, the host's name and game). Kept through the restart: who this player was in the game, and that row
constexpr const char* kLanRole = "MECHASSAULT_LAN_ROLE";  // HOST or JOIN
constexpr const char* kLanGame = "MECHASSAULT_LAN_GAME";
std::string g_lan_seen;  // the games list's row under the cursor, last looked at
bool g_lan_rejoin = false, g_lan_join_now = false;
std::chrono::steady_clock::time_point g_lan_rejoin_until{};
bool LanRejoining() { return g_lan_rejoin && std::chrono::steady_clock::now() < g_lan_rejoin_until; }
// mechassault-recomp patch (restart review, j 2026-12-25): what the restart brought of the LAN lobby, taken once. The
// environment carries it to every later restart, so it is taken off there as soon as this run has read it: a second
// restart (a mission's end, a network error) finds nothing unless the player was back in a lobby's Staging since,
// which keeps it again (LanStagingFrame)
struct LanBack {
    std::string role, game;
};
const LanBack& LanFromRestart() {
    static LanBack back;
    static bool taken = false;
    if (!taken) {
        taken = true;
        if (online::Relaunched()) {
            back.role = online::KeptFromRestart(kLanRole);
            back.game = online::KeptFromRestart(kLanGame);
        }
        online::KeepForRestart(kLanRole, "");
        online::KeepForRestart(kLanGame, "");
    }
    return back;
}
// a list item's first two columns' text (each column 20 bytes: an icon, then the text's begin and end)
std::string RowKey(uint32_t list, uint32_t i) {
    if (!list || i >= ListCount(list)) return {};
    const uint32_t rec = R32(R32(list + 0x94) + 32 * i);
    if (!rec || !mem::IsCommitted(rec + 40)) return {};
    std::string key;
    for (uint32_t col = 0; col < 2; col++) {
        const uint32_t b = R32(rec + 20 * col + 4), e = R32(rec + 20 * col + 8);
        if (col) key += '|';
        for (uint32_t a = b; a && a < e && a < b + 64 && mem::IsCommitted(a); a += 2) {
            const uint16_t c = kernel::G<uint16_t>(a);
            key += c >= 32 && c < 127 ? char(c) : '?';
        }
    }
    return key;
}
// mechassault-recomp patch (j 2026-12-30: the host changes the game type, map and settings without everyone rejoining):
// the host's B in its Staging is the game's own way back to New Game, with the game's settings as they were; its A
// there makes the game again. The players in it get the game's "the host left" box over their Staging (the game's
// message box runs its own loop inside their Staging's update, which does not return while it is up). That box is
// answered for them, and
// they join the host's game again once it is listed: found by the host's name alone, as the map may have changed
std::atomic<uint64_t> g_guest_update_ms{0};  // a LAN player's Staging update began then, and has not returned
std::string g_lan_rejoin_host;  // set: the game to join again is the one of this host, any map
bool g_lan_answered = false;
uint64_t SteadyNowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}
void LanStagingFrame() {
    static std::chrono::steady_clock::time_point kept{};
    const auto now = std::chrono::steady_clock::now();
    g_lan_rejoin = false;
    g_lan_answered = false;
    g_lan_rejoin_host.clear();
    if (now - kept < std::chrono::seconds(1)) return;
    kept = now;
    const bool host = online::HostingNow();
    LOG_FIRST(1, "online menu: in a LAN game's Staging as its %s (its row '%s')", host ? "host" : "player", g_lan_seen.c_str());
    online::KeepForRestart(kLanRole, host ? "HOST" : "JOIN");
    if (!host && !g_lan_seen.empty()) online::KeepForRestart(kLanGame, g_lan_seen);
}

// every menu's base update (0x85250, thiscall, plain ret): the code keyboard takes typed keys
// New Game (vtable 00313A18) keeps its game type and mission in the barrels at +0x12C and +0x128 (the choice's index
// at +0x150, one a press of Right). In Online Play they are kept through the game's restart; when the host comes back
// after a match the same presses are made for it, then A: the host is back in its lobby with the same game
constexpr uint32_t kNewGameVt = 0x313A18;
constexpr const char* kKeptType = "MECHASSAULT_ONLINE_TYPE";
constexpr const char* kKeptMission = "MECHASSAULT_ONLINE_MISSION";
std::chrono::steady_clock::time_point g_new_game_seen{};
uint32_t BarrelChoice(uint32_t menu, uint32_t at) {
    const uint32_t w = R32(menu + at);
    return w && mem::IsCommitted(w + 0x150) ? R32(w + 0x150) : 0;
}
void NewGameFrame(uint32_t self) {
    if (!self || R32(self) != kNewGameVt || g_code_mode) {
        g_new_game_seen = {};
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (g_new_game_seen == std::chrono::steady_clock::time_point{}) {
        g_new_game_seen = now;
        // a LAN host back after a match: the same game, on to its Staging
        static bool checked = false;
        if (!checked && !Active()) {
            checked = true;
            if (LanFromRestart().role == "HOST") {
                g_restore_new_game = true;
                LOGI("online menu: after the LAN match: the host back to its lobby");
            }
        }
    }
    if (g_restore_new_game) {
        // one press at a time, each checked against the barrels, so a press the menu drops costs nothing
        static int presses = 0;
        static std::chrono::steady_clock::time_point last{};
        if (now - g_new_game_seen < std::chrono::milliseconds(800) || input::Tapping() ||
            now - last < std::chrono::milliseconds(350))
            return;
        const uint32_t type = std::min<uint32_t>(std::atoi(online::KeptFromRestart(kKeptType).c_str()), 16);
        const uint32_t mission = std::min<uint32_t>(std::atoi(online::KeptFromRestart(kKeptMission).c_str()), 32);
        const uint32_t focus = R32(self + 0x10);
        std::string tap;
        if (BarrelChoice(self, 0x12C) != type) tap = focus == R32(self + 0x12C) ? "R" : "U";
        else if (BarrelChoice(self, 0x128) != mission) tap = focus == R32(self + 0x128) ? "R" : "D";
        else tap = "A";
        if (tap == "A" || ++presses > 48) {
            g_restore_new_game = false;
            if (presses > 48) {
                LOGW("online menu: the host's New Game could not be picked again (game type %u, mission %u)", type, mission);
                presses = 0;
                return;
            }
            presses = 0;
            LOGI("online menu: the host's New Game again: game type %u, mission %u, then on to its lobby", type, mission);
        }
        input::QueueTaps(tap);
        last = now;
        return;
    }
    if (input::Tapping()) return;
    online::KeepForRestart(kKeptType, std::to_string(BarrelChoice(self, 0x12C)));
    online::KeepForRestart(kKeptMission, std::to_string(BarrelChoice(self, 0x128)));
}
// the title menu is up (main_menu_exit.cpp): the player has left any LAN lobby, so the next restart (a campaign
// mission's end) does not follow a LAN match. Without this the games list hosted or rejoined by itself after every
// mission once a LAN lobby had been entered (issue #18). A LAN match's restart goes straight back to the games list,
// never past the title menu, so the way back to the lobby keeps what it needs
void ForgetLanLobby() {
    // from Nik's Android port (issue #20): what was under way after a match ends here too: the host's New Game being
    // picked again (the flag, and the game type and mission kept for it through the restart) and a player's rejoining
    for (const char* name : {kKeptType, kKeptMission}) online::KeepForRestart(name, "");
    g_restore_new_game = g_lan_rejoin = g_lan_join_now = false;
    if (online::KeptFromRestart(kLanRole).empty() && online::KeptFromRestart(kLanGame).empty()) return;
    LOGI("online menu: the title menu: the LAN lobby (role '%s') is forgotten",
         online::KeptFromRestart(kLanRole).c_str());
    online::KeepForRestart(kLanRole, "");
    online::KeepForRestart(kLanGame, "");
    g_lan_rejoin = g_lan_join_now = false;
}
bool MechAssaultMenuFrame(X86Context& ctx, uint8_t*) {
    const uint32_t self = ctx.ecx;
    LogScreen(self);
    mechassault::LanWatchProfile(self);  // the profile picked last anywhere: LAN's (lan_menu.cpp)
    mechassault::SelectMechRandom(self);  // X: a random 'Mech (staging_mouse.cpp)
    mechassault::RememberNewGame(ctx, self);  // the last hosted choices, before a restart's presses check them
    mechassault::plus::MenuFrame(ctx, self);
    NewGameFrame(self);
#if XBE_RELAY
    ConnectFailureText(false);  // from Nik's Android port: all goes through a server, and a virtual LAN would be no help
#else
    ConnectFailureText(Active());
#endif
    if (!g_kb_coded || g_boxes || !self || R32(self) != kKeyboardVtable || !Coding()) return false;
    mechassault::TypingFrame();
    if (Rejoining() && online::LookupState() == online::Lookup::None && ValidCode(CodeOf(ReadText(self)))) {
        // rejoining after a match: the kept code goes in by itself
        if (const uint32_t r = Submit(ctx, self)) {
            g_rejoin_asked = std::chrono::steady_clock::now();
            ctx.eax = r;
            return true;
        }
    }
    const std::string typed = mechassault::TakeTyped();
    bool changed = false;
    for (char c : typed) {
        std::u16string text = ReadText(self);
        uint32_t at = std::min<uint32_t>(R32(self + 0x60), uint32_t(text.size()));
        if (c == '\b') {
            if (at > 0) {
                W32(self + 0x60, at - 1);
                CallThis(ctx, self + 0x54, kTextErase, {at - 1, 1});
                changed = true;
            }
        } else if (c == '\x7f') {
            if (at < text.size()) {
                CallThis(ctx, self + 0x54, kTextErase, {at, 1});
                changed = true;
            }
        } else if (c == '\x16') {
            const std::string pasted = mechassault::TakePasted();
            const std::string code = CodeFromPaste(pasted);
            LOGI("online menu: a paste (%zu characters) gave %zu of a code", pasted.size(), code.size());
            if (code.size() == kCodeLength) {  // a whole code replaces what was there
                WriteText(ctx, self, std::u16string(code.begin(), code.end()));
                changed = true;
            } else {
                for (char k : code) {
                    text = ReadText(self);
                    at = std::min<uint32_t>(R32(self + 0x60), uint32_t(text.size()));
                    if (text.size() >= kCodeLength) break;
                    CallThis(ctx, self + 0x54, kTextInsert, {at, 1, uint32_t(uint8_t(k))});
                    W32(self + 0x60, at + 1);
                    changed = true;
                }
            }
        } else if (c == '\r') {
            if (changed) ShowText(ctx, self);
            changed = false;
            if (const uint32_t r = Submit(ctx, self)) {
                ctx.eax = r;
                return true;
            }
        } else if (InAlphabet(char16_t(c)) && text.size() < kCodeLength) {
            CallThis(ctx, self + 0x54, kTextInsert, {at, 1, uint32_t(uint8_t(c))});
            W32(self + 0x60, at + 1);
            changed = true;
        }
    }
    if (changed) ShowText(ctx, self);
    GridFrame(ctx, self);
    const std::u16string now = ReadText(self);
    // the seventh character in (typed, pasted or picked with the pad): the cursor to Done, one press from joining
    if (now.size() == kCodeLength && g_left.size() < kCodeLength)
        if (const uint32_t tree = R32(self + 0x64))
            if (const uint32_t done = Named(tree, "Done"); done && R32(self + 0x10) != done) {
                CallThis(ctx, self, kSetFocus, {done, 0});
                g_grid_focus = done;
            }
    g_left = now;
    return false;
}

// System Link's games list, each frame (0x93130, plain ret), while it is joining by code: titled JOIN GAME; a code
// that found no game shows why and goes back to the keyboard
bool MechAssaultGamesListFrame(X86Context& ctx, uint8_t*) {
    const uint32_t self = ctx.ecx;
    // the game restarted itself after an Online Play match (a quick reboot, which lands on this list): back to Online
    // Play's screen, the code last typed ready in the keyboard (j 2026-12-15: it landed here, on the LAN)
    std::string kept;
    bool host = false;
    if (mechassault::Rev1() && !g_code_mode && online::Resumed(kept, host)) {
        online::Choose(true);
        if (Active()) {
            if (!kept.empty()) g_typed = kept;
            g_resume_host = host;
            g_resume_join = !host && g_typed.size() == kCodeLength;
            LOGI("online menu: after the match: %s", host ? "the host back to its lobby"
                                                       : g_resume_join ? "rejoining the host's code" : "Online Play's screen");
            if (const uint32_t lobby = R32(kOnlineLobbyHash)) {
                ctx.eax = lobby;
                return true;
            }
        }
    }
    // back from the Staging of a game joined by code (B, or the game's own way out after "the host left"): Online
    // Play's screen, where Join Game has the code again, not this list showing the one game
    if (g_in_code_game && R32(self + 0x124) != 1) {
        g_in_code_game = false;
        if (Coding() && !g_boxes) {
            g_code_mode = false;
            g_resume_join = online::HostLost() && g_typed.size() == kCodeLength;  // from Nik's port: back in, as after a match
            online::LookUp("");
            if (online::WasRemoved()) Box(ctx, self, Wide(0, RemovedText()), GameText(ctx, kJoinGame), 1);
            LOGI("online menu: left the game joined by code: back to Online Play's screen");
            g_focus_join = true;
            if (const uint32_t lobby = R32(kOnlineLobbyHash)) {
                ctx.eax = lobby;
                return true;
            }
        }
    }
    if (!Active() && !g_code_mode) {
        static bool checked = false;
        if (!checked) {
            checked = true;
            const LanBack& back = LanFromRestart();
            LOGI("online menu: the LAN games list (restarted %d, role '%s', row '%s')", int(online::Relaunched()),
                 back.role.c_str(), back.game.c_str());
            if (back.role == "HOST") {
                // the host: on to New Game, which picks the same game again (NewGameFrame)
                if (const uint32_t next = R32(kNewGameHash)) {
                    ctx.eax = next;
                    return true;
                }
            }
            if (back.role == "JOIN" && !back.game.empty()) {
                g_lan_rejoin = true;
                g_lan_rejoin_until = std::chrono::steady_clock::now() + std::chrono::seconds(120);
                LOGI("online menu: after the LAN match: joining the host's game again once it is listed");
            }
        }
        mechassault::LanGamesListFrame(ctx, self);
        if (mechassault::LanVersionBlocked(ctx, self)) {  // Start or A on a game from another version: why, not a join
            ctx.eax = 0;
            return true;
        }
        const uint32_t list = R32(self + 0x128);
        if (list && R32(self + 0x124) != 1) {
            const int32_t at = int32_t(R32(list + 0x144));
            if (at >= 0) g_lan_seen = RowKey(list, uint32_t(at));
            if (LanRejoining() && !g_lan_join_now && !g_boxes) {
                const std::string& want = g_lan_rejoin_host.empty() ? LanFromRestart().game : g_lan_rejoin_host;
                int found = -1, count = 0;
                for (uint32_t i = 0; i < ListCount(list) && i < 32; i++) {
                    const std::string key = RowKey(list, i);
                    if (g_lan_rejoin_host.empty() ? key == want : key.substr(0, key.find('|')) == want)
                        found = int(i), count++;
                }
                if (count == 1) {  // that game, and only one like it
                    W32(list + 0x144, uint32_t(found));
                    g_lan_join_now = true;
                }
            }
        }
    }
    const bool code = Coding();
    if (code != g_list_titled) {
        const uint32_t tree = R32(self + 0x50);
        if (tree) {
            LogTree("games list", tree);
            SetText(ctx, Named(tree, "Title"), GameText(ctx, code ? kJoinGame : kGamesList));
            // Y (New) does nothing while joining by code: its button and word hidden then
            for (const char* name : {"Button Y", "create text"})
                if (const uint32_t w = Named(tree, name)) Show(w, !code);
            g_list_titled = code;
        }
    }
    if (code && !g_boxes && R32(self + 0x124) == 1 && online::LookupState() == online::Lookup::Removed) {
        // the server has the host's word that he stays out: the game's own join would go on asking for a while
        static std::chrono::steady_clock::time_point pressed{};
        if (const auto now = std::chrono::steady_clock::now(); now - pressed > std::chrono::seconds(2)) {
            pressed = now;
            input::QueueTaps("B");
        }
    }
    if (!code || g_boxes || R32(self + 0x124) == 1) return false;  // joining: the game's own join and messages
    const online::Lookup st = online::LookupState();
    if (st == online::Lookup::None || st == online::Lookup::Waiting || st == online::Lookup::Found) return false;
    if (Rejoining() && (st == online::Lookup::NoRoom || st == online::Lookup::Closed || st == online::Lookup::NoAnswer ||
                        st == online::Lookup::Full ||  // from Nik's Android port: his own place may not be free again yet
                        st == online::Lookup::Started)) {
        // the host is not back yet: asked again every 7 seconds (the server allows 10 lookups a minute)
        const auto now = std::chrono::steady_clock::now();
        if (now - g_rejoin_asked > std::chrono::seconds(7)) {
            g_rejoin_asked = now;
            g_auto_joined = false;
            online::LookUp(g_typed);
        }
        return false;
    }
    LOGI("online menu: the code found no game (%d)", int(st));
    online::LookUp("");
    Box(ctx, self, LookupText(ctx, st), GameText(ctx, kJoinGame), 1);
    // back to the keyboard, the code still there to correct: Back leads to Online Play's screen (the keyboard keeps
    // no place among the screens Back returns to), which passes straight on to the keyboard
    g_retype = true;
    ctx.eax = 2;
    return true;
}

// the games list's buttons (0x932F8): the code's game, once it is listed, is joined as if A were pressed on it
// (on_true goes to the join, 0x933C8)
bool MechAssaultGamesListJoin(X86Context& ctx, uint8_t*) {
    if (g_lan_join_now && !Coding()) {
        g_lan_join_now = false;
        g_lan_rejoin = false;
        if (mechassault::LanPickedOtherVersion(ctx.esi)) {
            LOGI("online menu: the LAN host's game is listed again, from another version now: not joined");
            return false;
        }
        LOGI("online menu: the LAN host's game is listed again: joining it");
        return true;
    }
    if (!Coding() || g_auto_joined || online::LookupState() != online::Lookup::Found) return false;
    const uint32_t list = R32(ctx.esi + 0x128);
    if (!list || ListCount(list) < 1 || int32_t(R32(list + 0x144)) < 0) return false;
    g_auto_joined = true;
    LOGI("online menu: the code's game is listed: joining it");
    return true;
}

// Y (New, a game of its own) does nothing while joining by code (0x9333E; on_true goes past it, 0x9334E)
bool MechAssaultGamesListNew(X86Context&, uint8_t*) { return Coding(); }

// the games list's line under the list (0x93792, its text at [esp]): "Connecting. . ." while the code's game is awaited
void MechAssaultGamesListStatus(X86Context& ctx, uint8_t*) {
    if (!Coding() && LanRejoining() && R32(ctx.esi + 0x124) != 1) {
        W32(ctx.esp, Wide(3, WaitingHostText()));
        return;
    }
    if (!Coding() && R32(ctx.esi + 0x124) != 1 && ListCount(R32(ctx.esi + 0x128)) == 0 &&
        mechassault::LanStatusText(ctx))
        return;
    if (!Coding() && mechassault::LanVersionStatus(ctx, ctx.esi)) return;
    if (!Coding() || R32(ctx.esi + 0x124) == 1) return;
    if (ListCount(R32(ctx.esi + 0x128)) == 0)
        W32(ctx.esp, online::HostAway() ? Wide(3, HostAwayText())
                     : Rejoining()    ? Wide(3, WaitingHostText())
                                      : GameText(ctx, kAnswering));
}

// developers' test only (XBE_TEST_STAGING_BOX=seconds; host approval, investigated 2026-12-11): once, that long after
// the host's Staging first came up, a yes/no box over it, as a host's answer to a player asking to come in would be;
// the log says how long it stayed up and the answer, and the players' logs whether anyone dropped meanwhile
void StagingBoxTest(X86Context& ctx, uint32_t self) {
    using Clock = std::chrono::steady_clock;
    static const char* const after = std::getenv("XBE_TEST_STAGING_BOX");
    static Clock::time_point since{};
    static bool done = false;
    if (!after || done || g_boxes) return;
    const Clock::time_point now = Clock::now();
    if (since == Clock::time_point{}) since = now;
    if (now - since < std::chrono::seconds(std::atoi(after))) return;
    done = true;
    LOGI("online: (test) a yes/no box over Staging");
    const uint32_t answer = Box(ctx, self, Wide(0, "Test: a player asks to join your game. Let them in?"),
                                Wide(1, "STAGING"), 0x12);
    LOGI("online: (test) the box was up %lld ms; answer %u",
         static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - now).count()),
         answer);
}

// Online Play over a relay server: the host's X in Staging (the keyboard's 1; the game leaves the host's X unused) sends a
// player out. One yes/no box for each player in turn until one is a yes, then one more, whether to block him for good
std::vector<std::pair<std::string, uint32_t>> StagingOthersNow(X86Context& ctx, uint32_t self) {
    static std::vector<std::pair<std::string, uint32_t>> last;
    static std::chrono::steady_clock::time_point at{};
    const auto now = std::chrono::steady_clock::now();
    if (now - at > std::chrono::milliseconds(500)) last = mechassault::StagingOthers(ctx, self), at = now;
    return last;
}
void StagingRemove(X86Context& ctx, uint32_t self, uint32_t next) {
    static bool was = false;
    bool x = false;
    for (int p = 0; p < 4; p++) x = x || input::LastTitleRead(p).analog[2] > 0x20;
    const bool pressed = x && !was;
    was = x;
    if (!pressed || g_boxes || next != 0 || kernel::G<uint8_t>(self + 0x160) || !online::CanRemove()) return;
    if (CallThis(ctx, self, kStagingBoxUp, {}) & 0xFF) return;
    for (const auto& [name, address] : mechassault::StagingOthers(ctx, self)) {
        if (Box(ctx, self, Wide(0, RemoveText(name)), Wide(1, "STAGING"), 0x12) != 1) continue;
        const bool block = Box(ctx, self, Wide(0, BlockText(name)), Wide(1, "STAGING"), 0x12) == 1;
        LOGI("online menu: remove a player%s: %s", block ? " and block" : "",
             online::Remove(address, name, block) ? "done" : "not in the match any more");
        break;
    }
    was = true;
}

// Staging, each frame (0xA6360, plain ret): the host's free line shows its game's code
bool MechAssaultStagingFrame(X86Context& ctx, uint8_t*) {
    static bool inside = false;
    if (inside) return false;
    mechassault::NetHandlerGuards();
    const uint32_t self = ctx.ecx;
    if (!Active()) {
        LanStagingFrame();
        const bool guest = !online::HostingNow();
        if (guest) g_guest_update_ms = SteadyNowMs();
        inside = true;
        const uint32_t r = CallThis(ctx, self, kStagingUpdate, {});
        inside = false;
        g_guest_update_ms = 0;
        mechassault::LanStagingAfter(ctx, self, r);
        mechassault::RememberStaging(ctx, self, r);
        mechassault::StagingMouse(ctx, self, r);  // the mouse on 'Mech and Skin (j 2026-12-20)
        mechassault::StagingStart(ctx, self, r);
        ctx.eax = r;
        return true;
    }
    if (!online::HostingNow()) {
        // a player who joined by code: the code on the line the host's shows it on (blank for a player otherwise),
        // and leaving this screen goes back to Online Play's screen rather than to a list of the one game
        if (!Coding() || g_typed.size() != kCodeLength) return false;
        if (!g_in_code_game) g_removed_out = false;
        g_in_code_game = true;
        g_rejoin_until = {};
        if (online::WasRemoved() && !g_removed_out && !(CallThis(ctx, self, kStagingBoxUp, {}) & 0xFF)) {
            g_removed_out = true;  // the host sent him out: he leaves at once, and is told why on the way (MechAssaultGamesListFrame)
            input::QueueTaps("B");
        }
        inside = true;
        const uint32_t r = CallThis(ctx, self, kStagingUpdate, {});
        inside = false;
        mechassault::RememberStaging(ctx, self, r);
        mechassault::StagingMouse(ctx, self, r);
        mechassault::StagingStart(ctx, self, r);
        const uint32_t tree = R32(self + 0x50);
        if (r == 0 && tree && !kernel::G<uint8_t>(self + 0x160))
            SetText(ctx, CallThis(ctx, tree, kFindWidget, {kStagingLine}), Wide(2, CodeLabel() + g_typed));
        ctx.eax = r;
        return true;
    }
    inside = true;
    const uint32_t r = CallThis(ctx, self, kStagingUpdate, {});
    inside = false;
    mechassault::RememberStaging(ctx, self, r);
    mechassault::StagingMouse(ctx, self, r);
    mechassault::StagingStart(ctx, self, r);
    const uint32_t tree = R32(self + 0x50);
    if (r == 0 && tree && !kernel::G<uint8_t>(self + 0x160)) {  // staying, and not leaving
        const std::string code = online::HostCode();
        uint32_t text;
        if (!code.empty()) {
            mechassault::OfferCopy(code);
            const bool copied = mechassault::CopiedWithin(3000);
            const bool others = online::CanRemove() && !StagingOthersNow(ctx, self).empty();
            text = Wide(2, CodeLabel() + code + (copied ? CopiedNote() : others ? RemoveHint() : input::AnyController() ? "" : CopyHint()));
        } else {
            const online::ServiceState s = online::ServerState();
            text = s == online::ServiceState::Unreachable ? Wide(2, NoServerShort())
                 : GameText(ctx, s == online::ServiceState::Paused  ? kUnavailable
                                 : s == online::ServiceState::Update  ? kUpdateNeeded
                                                                      : kAnswering);
        }
        SetText(ctx, CallThis(ctx, tree, kFindWidget, {kStagingLine}), text);
        StagingBoxTest(ctx, self);
        StagingRemove(ctx, self, r);
    }
    ctx.eax = r;
    return true;
}

// each pad poll on the game's thread (src/common/game_info.cpp), which goes on while a message box runs its own loop:
// a LAN player's Staging update that has not returned for 400 ms is running a box: "the host left" (a player's own B
// leaves with no box);
// it is answered for the player, who joins the host's game again once it is listed (LanStagingFrame's comment)
namespace mechassault {
void LanGuestPoll() {
    const uint64_t began = g_guest_update_ms.load();
    if (!began || Active() || g_lan_answered || input::Tapping() || SteadyNowMs() - began < 400) return;
    g_lan_answered = true;
    const std::string host = g_lan_seen.substr(0, g_lan_seen.find('|'));
    if (host.empty()) return;
    g_lan_rejoin_host = host;
    g_lan_rejoin = true;
    g_lan_rejoin_until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    input::QueueTaps("A");
    LOGI("online menu: a box over the LAN player's Staging (the host '%s' left it: changing its settings?): answered, "
         "joining that host's game again once it is listed", host.c_str());
}
}  // namespace mechassault
