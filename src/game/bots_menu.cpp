// AI bots in the game's own New Game screen (Rev 1, Local and LAN alike): for the game types bots can play, the row the
// screen leaves free (the public places on one console, the private ones over LAN, as Grinder+ uses it) becomes
// AI 'MECHS, and A or X on it turns the screen's rows into the bots' options: how many, how well they fight and, in a
// team game, how many play for the first team. B or A takes the screen back. The choice is kept (src/game/bots.cpp).
//
// The barrels are taken over as Grinder+ does it (src/game/grinder_plus_menu.cpp): their own vectors of choices kept
// aside and put back before the screen reads them. Two places in the screen's update: its start (0x9425C), before it
// reads the buttons, for the options and the presses meant for them; and after it has read them (0x94502), where a new
// game type has just been chosen, for the row: given back as soon as the type has no bots, so that Grinder+ (whose row
// it is with GRINDER+) finds the screen's own barrel at its next frame, and shown only once Grinder+ has given it back.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "common/release.h"
#include "core/input.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "game/bots.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault {
bool MenuCursor(float& mx, float& my);  // src/game/prompts.cpp: the cursor in the menus' 640x480, false without one
}  // namespace mechassault
namespace mechassault::plus {
bool MenuIsPlus(uint32_t self);  // src/game/grinder_plus_menu.cpp: GRINDER+ is chosen (its row is up)
bool MenuOptionsUp();
}  // namespace mechassault::plus

namespace {

using kernel::R32;
using kernel::W32;
using mechassault::bots::Options;
using mechassault::bots::Say;

constexpr uint32_t kNewGameVt = 0x313A18;
constexpr uint32_t kType = 0x12C, kMap = 0x128, kPublic = 0x13C, kPrivate = 0x138, kScore = 0x130, kTime = 0x134;
constexpr uint32_t kTree = 0x50, kFocus = 0x10;
constexpr uint32_t kChoices = 0x98, kChosen = 0x150, kListener = 0x94, kFlags = 0x70, kBounded = 0x1A0;
constexpr uint32_t kShown = 2;                                            // in a barrel's flags
constexpr uint32_t kAdd = 0xC1D60, kClear = 0xC1EA0;                     // thiscall (barrel; ...)
constexpr uint32_t kGameText = 0x84D30;                                  // cdecl (string id) -> wide text
constexpr uint32_t kSetFocus = 0x6A2A0, kSetText = 0x8F520;              // thiscall (menu; widget, 0), (widget; text)
constexpr uint32_t kSession = 0x3B5770;
constexpr uint32_t kButtons = 0x37ED08, kClock = 0x37F66C;  // 12 bytes a button (+4 pressed, +8 let go, when), 20 a pad
constexpr uint32_t kDown = 4, kUp = 8;

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }
uint32_t Call(X86Context& ctx, uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
std::u16string From(const std::string& s) {  // UTF-8 (the strings here) to the game's wide text
    std::u16string w;
    for (size_t i = 0; i < s.size();) {
        uint32_t c = uint8_t(s[i]);
        const size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : 3;
        if (len == 2 && i + 1 < s.size()) c = (c & 0x1F) << 6 | (uint8_t(s[i + 1]) & 0x3F);
        if (len == 3 && i + 2 < s.size()) c = (c & 0x0F) << 12 | (uint8_t(s[i + 1]) & 0x3F) << 6 | (uint8_t(s[i + 2]) & 0x3F);
        i += len;
        w += char16_t(c);
    }
    return w;
}
uint32_t Wide(const std::string& text) {  // for the game to copy (a few slots, used in turn)
    static uint32_t base = 0;
    static int slot = 0;
    if (!base && !(base = mem::AllocSystem(4 * 1024))) return 0;
    const std::u16string s = From(text);
    const uint32_t out = base + 1024 * uint32_t(slot++ & 3);
    const size_t n = std::min<size_t>(s.size(), 511);
    for (size_t i = 0; i < n; i++) kernel::W16(out + 2 * uint32_t(i), uint16_t(s[i]));
    kernel::W16(out + 2 * uint32_t(n), 0);
    return out;
}
uint32_t Named(uint32_t tree, const char* name) {
    int guard = 0;
    for (uint32_t w = Ok(tree, 0x34) ? R32(tree + 0x30) : 0; Ok(w, 0x94) && guard < 256; guard++, w = R32(w + 0x40))
        if (const uint32_t n = R32(w + 0x24); Ok(n, 1) && kernel::ReadCString(n, 40) == name) return w;
    return 0;
}
uint32_t Count(uint32_t barrel) { return (R32(barrel + kChoices + 4) - R32(barrel + kChoices)) / 0x18; }
uint32_t ValueAt(uint32_t barrel, uint32_t i) { return R32(R32(barrel + kChoices) + i * 0x18 + 0xC); }

struct Row {
    uint32_t at;        // the barrel's place in the menu
    const char* label;  // its label's name in the layout
    uint32_t text;      // and the game's own words for it
};
constexpr Row kRows[6] = {{kType, "Game Text", 32045},     {kMap, "Mission Text", 32046},         {kPublic, "Public Text", 32041},
                          {kPrivate, "Private Text", 32042}, {kScore, "Kill/Scores Text", 32039}, {kTime, "Time Limit", 32040}};

struct Kept {  // a barrel as the game had it
    uint32_t barrel = 0, choices[3] = {}, chosen = 0, listener = 0, shown = 0;
};
struct Choice {
    std::string text;
    int value;
};
struct Setting {
    std::string label, help;
    std::vector<Choice> choices;
    int Options::*value;
};

struct Screen {
    uint32_t self = 0;
    uint32_t type = 0;       // the game type chosen when the options were opened
    bool options = false;    // the rows are the options
    bool plus_row = false;   // Grinder+ had its row up at the start of this frame
    Kept row;                // AI 'MECHS' barrel as the game had it, while the row shows
    uint32_t row_at = 0;
    Kept rows[6];
    int used = 0;            // rows the options use
    Options o;
};
Screen s;

Kept Take(uint32_t barrel) {
    Kept k;
    k.barrel = barrel;
    for (uint32_t i = 0; i < 3; i++) {
        k.choices[i] = R32(barrel + kChoices + 4 * i);
        W32(barrel + kChoices + 4 * i, 0);
    }
    k.chosen = R32(barrel + kChosen);
    k.listener = R32(barrel + kListener);
    k.shown = R32(barrel + kFlags) & kShown;
    W32(barrel + kChosen, 0xFFFFFFFFu);
    W32(barrel + kListener, 0);  // a change here is not the screen's business
    W32(barrel + kFlags, R32(barrel + kFlags) | kShown);
    return k;
}
void GiveBack(X86Context& ctx, Kept& k) {
    if (!k.barrel) return;
    Call(ctx, kClear, k.barrel, {});  // our texts back to the game's heap
    for (uint32_t i = 0; i < 3; i++) W32(k.barrel + kChoices + 4 * i, k.choices[i]);
    W32(k.barrel + kChosen, k.chosen);
    W32(k.barrel + kListener, k.listener);
    W32(k.barrel + kFlags, (R32(k.barrel + kFlags) & ~kShown) | k.shown);
    k = {};
}
void Label(X86Context& ctx, int row, const std::string& text) {
    if (const uint32_t w = Named(R32(s.self + kTree), kRows[row].label)) Call(ctx, kSetText, w, {Wide(text)});
}
void OwnLabel(X86Context& ctx, int row) {
    if (const uint32_t w = Named(R32(s.self + kTree), kRows[row].label))
        Call(ctx, kSetText, w, {kernel::CallGuest(ctx, kGameText, {kRows[row].text})});
}
void Fill(X86Context& ctx, uint32_t barrel, const std::vector<Choice>& choices, int value) {
    int chosen = 0;
    for (size_t i = 0; i < choices.size(); i++) {
        Call(ctx, kAdd, barrel, {Wide(choices[i].text), 0, 0xFFFFFFFFu, 1});
        if (choices[i].value == value) chosen = int(i);
    }
    W32(barrel + kChosen, uint32_t(chosen));
}

std::vector<Choice> Skills() {
    return {{Say("Easy", "Leicht", "Facile"), 0}, {Say("Normal", "Normal", "Normal"), 1},
            {Say("Hard", "Schwer", "Difficile"), 2}, {Say("Expert", "Experte", "Expert"), 3}};
}
std::vector<Setting> Settings(bool team) {
    std::vector<Choice> count{{Say("None", "Keine", "Aucun"), 0}}, red{{Say("Even", "Ausgeglichen", "Équilibré"), -1}};
    for (int n = 1; n < mechassault::bots::kMostPlayers; n++) count.push_back({std::to_string(n), n});
    for (int n = 0; n < mechassault::bots::kMostPlayers; n++) red.push_back({std::to_string(n), n});
    std::vector<Setting> all{
        {Say("AI 'Mechs:", "KI-Mechs:", "Mechs IA :"),
         Say("Computer-controlled 'Mechs that join the match. People always get their places first: there are never more than 8 players.",
             "Computergesteuerte Mechs, die mitspielen. Menschen haben immer Vorrang: Es sind nie mehr als 8 Spieler.",
             "Des Mechs contrôlés par l'ordinateur rejoignent la partie. Les joueurs passent toujours en premier : jamais plus de 8 en tout."),
         count, &Options::count},
        {Say("Skill:", "Können:", "Niveau :"),
         Say("How well the AI 'Mechs aim and how quickly they fire again.", "Wie gut die KI-Mechs zielen und wie schnell sie wieder feuern.",
             "La précision des Mechs IA et la vitesse à laquelle ils tirent à nouveau."),
         Skills(), &Options::skill},
    };
    if (team)
        all.push_back({Say("Red Team:", "Team Rot:", "Équipe rouge :"),
                       Say("How many of the AI 'Mechs play for Red; the others play for Blue. Even: each one joins the smaller team.",
                           "Wie viele KI-Mechs für Rot spielen; die anderen spielen für Blau. Ausgeglichen: Jeder geht ins kleinere Team.",
                           "Le nombre de Mechs IA dans l'équipe rouge, les autres jouent pour les bleus. Équilibré : chacun rejoint l'équipe la plus petite."),
                       red, &Options::red});
    return all;
}

uint32_t ChosenType(uint32_t self) {
    const uint32_t type = R32(self + kType), i = Ok(type, 0x1A4) ? R32(type + kChosen) : 0xFFFFFFFFu;
    return i < Count(type) ? ValueAt(type, i) : 0xFFFFFFFFu;
}
bool BotsHere(uint32_t self) {
    // GRINDER+ is a second Grinder in the list, never a type with bots
    return mechassault::bots::TypeHasBots(ChosenType(self)) && !mechassault::plus::MenuIsPlus(self);
}

std::string Summary(const Options& o) {
    if (o.count <= 0) return Say("None", "Keine", "Aucun");
    const std::vector<Choice> k = Skills();
    return std::to_string(o.count) + ", " + k[size_t(std::clamp(o.skill, 0, 3))].text;
}

// --- the row on the screen's first page

void ShowRow(X86Context& ctx) {
    if (s.row.barrel) return;
    const uint32_t session = R32(kSession);
    s.row_at = session && R32(session + 0x35C) == 2 ? kPublic : kPrivate;
    const uint32_t barrel = R32(s.self + s.row_at);
    if (!Ok(barrel, 0x1A4)) return;
    s.row = Take(barrel);
    Fill(ctx, barrel, {{Summary(s.o), 0}}, 0);
    Label(ctx, s.row_at == kPublic ? 2 : 3, Say("AI 'Mechs:", "KI-Mechs:", "Mechs IA :"));
}
void HideRow(X86Context& ctx) {
    if (!s.row.barrel) return;
    if (R32(s.self + kFocus) == s.row.barrel) Call(ctx, kSetFocus, s.self, {R32(s.self + kType), 0});
    GiveBack(ctx, s.row);
    OwnLabel(ctx, s.row_at == kPublic ? 2 : 3);
}

// --- the options

void Title(X86Context& ctx, bool options) {
    if (const uint32_t w = Named(R32(s.self + kTree), "Title"))
        Call(ctx, kSetText, w, {options ? Wide(Say("AI 'MECHS", "KI-MECHS", "MECHS IA")) : kernel::CallGuest(ctx, kGameText, {6})});
}
void OpenOptions(X86Context& ctx) {
    HideRow(ctx);
    s.type = ChosenType(s.self);
    const std::vector<Setting> all = Settings(mechassault::bots::TeamType(s.type));
    s.used = int(all.size());
    for (int i = 0; i < 6; i++) {
        const uint32_t barrel = R32(s.self + kRows[i].at);
        s.rows[i] = Take(barrel);
        if (i < s.used) {
            Fill(ctx, barrel, all[size_t(i)].choices, s.o.*all[size_t(i)].value);
            Label(ctx, i, all[size_t(i)].label);
        } else {
            W32(barrel + kFlags, R32(barrel + kFlags) & ~kShown);  // a row the options do not use
        }
    }
    Title(ctx, true);
    Call(ctx, kSetFocus, s.self, {R32(s.self + kType), 0});
    s.options = true;
}
void CloseOptions(X86Context& ctx) {
    const std::vector<Setting> all = Settings(mechassault::bots::TeamType(s.type));
    for (int i = 0; i < s.used; i++) {
        const uint32_t n = R32(s.rows[i].barrel + kChosen);
        if (n < all[size_t(i)].choices.size()) s.o.*all[size_t(i)].value = all[size_t(i)].choices[n].value;
    }
    for (int i = 0; i < 6; i++) {
        GiveBack(ctx, s.rows[i]);
        OwnLabel(ctx, i);
    }
    Title(ctx, false);
    s.options = false;
    mechassault::bots::Choose(s.o);
    ShowRow(ctx);
    Call(ctx, kSetFocus, s.self, {R32(s.self + kType), 0});  // so that the next A goes on to Staging, not here again
}

// one of the buttons (4 and 8 accept, 5 and 9 go back) on any pad went down or was let go in this frame; taken: the
// screen no longer sees it
bool Button(std::initializer_list<int> which, uint32_t edge, bool take) {
    const uint32_t clock = R32(kClock);
    bool hit = false;
    for (int b : which)
        for (uint32_t pad = 0; pad < 5; pad++) {
            const uint32_t at = kButtons + 12 * (uint32_t(b) + 20 * pad) + edge;
            if (R32(at) <= clock) continue;
            hit = true;
            if (take) W32(at, 0);
        }
    return hit;
}
void Sound(X86Context& ctx, const char* name) {
    static uint32_t text = 0;
    if (!text && !(text = mem::AllocSystem(64))) return;
    std::memcpy(kernel::HostPtr(text), name, std::strlen(name) + 1);
    if (const uint32_t sounds = kernel::CallGuest(ctx, 0xDD870, {})) Call(ctx, 0xDD6B0, sounds, {text, 0, 0});
}

bool Usable(uint32_t self) {
    if (!mechassault::Rev1() || !self || R32(self) != kNewGameVt || !R32(self + kTree)) return false;
    for (const Row& r : kRows)
        if (!Ok(R32(self + r.at), 0x1A4)) return false;
    return true;
}

// A Start Game button (j 2026-12-28: "when making a new game in multiplayer it's a bit confusing because you left click
// to select options but also left click to create the game"). The screen's A prompt, A Select, becomes A Start Game:
// a click on it starts the game as A does (the prompts take clicks, src/game/prompts.cpp); a click on a row now steps
// that row's setting as its >> does, and a click anywhere else does nothing (src/common/keyboard_pad.cpp, NewGameClick).
// Where A does something else, the prompt says so and a click is A as before: on the AI 'MECHS or WAVE OPTIONS row (A
// opens their options: Select), in the bots' options (A takes the screen back: Done) and in Grinder+'s wave options.
std::atomic<int64_t> g_click_at{-100000};  // when the screen last said what a click is, in ms
std::atomic<int> g_click{-1};               // -1 A, as the game had it; 0 nothing; 1 the row's >>
int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void StartGameButton(X86Context& ctx, uint32_t self) {
    const uint32_t focus = R32(self + kFocus);
    const uint32_t session = R32(kSession);
    const uint32_t free_at = session && R32(session + 0x35C) == 2 ? kPublic : kPrivate;
    const bool special = (s.row.barrel || s.plus_row) && !s.options && focus && focus == R32(self + free_at);
    const bool plus_options = mechassault::plus::MenuOptionsUp();
    enum Label { kOwn, kStart, kDone };
    const Label want = special ? kOwn : plus_options || s.options ? kDone : kStart;  // A in Grinder+'s wave options takes the screen back too
    // the click: on a row (level with the highlighted barrel, which the hover has put under the cursor) its >>
    int click = -1;
    float mx, my;
    if (!plus_options && !special && mechassault::MenuCursor(mx, my)) {
        click = 0;
        if (mx >= 48 && mx < 592 && Ok(focus, 0x80)) {
            const float y = float(int32_t(R32(focus + 0x5C))), h = float(int32_t(R32(focus + 0x64)));
            if (my >= y - 4 && my < y + h + 4) click = 1;
        }
    }
    static int logged = -2;
    if (click != logged) LOGR("bots menu: New Game: a click is %s", click < 0 ? "A" : click ? "the row's >>" : "nothing");
    logged = click;
    g_click.store(click);
    g_click_at.store(NowMs());
    // the prompt's word; the game's own kept to give back
    static uint32_t widget = 0;
    static Label shown = kOwn;
    static std::u16string own;
    const uint32_t w = Named(R32(self + kTree), "select text");
    if (!w || !Ok(w, 0xB0)) return;
    if (w != widget) {
        widget = w;
        shown = kOwn;
        own.clear();
        const uint32_t t = R32(w + 0xAC);
        for (uint32_t i = 0; t && i < 64 && Ok(t + 2 * i, 2) && kernel::R16(t + 2 * i); i++)
            own += char16_t(kernel::R16(t + 2 * i));
    }
    if (want == shown) return;
    uint32_t text = 0;
    if (want == kStart) text = Wide(Say("Start Game", "Spiel starten", "Lancer"));
    else if (want == kDone) text = Wide(Say("Done", "Fertig", "OK"));
    else if (!own.empty()) {
        static uint32_t buf = 0;
        if (!buf && !(buf = mem::AllocSystem(160))) return;
        size_t i = 0;
        for (; i < own.size() && i < 78; i++) kernel::W16(buf + 2 * uint32_t(i), uint16_t(own[i]));
        kernel::W16(buf + 2 * uint32_t(i), 0);
        text = buf;
    }
    if (!text) return;
    Call(ctx, kSetText, w, {text});
    shown = want;
}

// the start of the screen's update
void Start(X86Context& ctx, uint32_t self) {
    if (!Usable(self)) return;
    // the same address can be a later New Game (the last one went without A/B/Start): our kept barrels must still be
    // this screen's, else the state is dropped without giving anything back
    bool stale = s.self == self && s.row.barrel && R32(self + s.row_at) != s.row.barrel;
    for (int i = 0; i < 6 && s.self == self && s.options; i++)
        stale = stale || (s.rows[i].barrel && R32(self + kRows[i].at) != s.rows[i].barrel);
    if (s.self != self || stale) {
        s = {};
        s.self = self;
        s.o = mechassault::bots::Chosen();
    }
    s.plus_row = mechassault::plus::MenuIsPlus(self) || mechassault::plus::MenuOptionsUp();
    StartGameButton(ctx, self);
    if (s.options) {
        for (int i = 0; i < 6; i++) kernel::G<uint8_t>(R32(self + kRows[i].at) + kBounded) = 0;  // the places' limits are not ours
        Button({4, 5, 8, 9}, kDown, true);
        if (Button({4, 5, 8, 9}, kUp, true)) {
            CloseOptions(ctx);
            Sound(ctx, "FE_Back");
        }
        return;
    }
    if (!s.row.barrel) return;
    static bool x_was = false;
    bool x = false;
    for (int p = 0; p < 4; p++) x = x || input::LastTitleRead(p).analog[2] > 0x20;
    const bool pressed_x = x && !x_was;
    x_was = x;
    const bool on_row = R32(self + kFocus) == s.row.barrel;
    if (on_row) Button({4, 8}, kDown, true);
    if (pressed_x || (on_row && Button({4, 8}, kUp, true))) {
        OpenOptions(ctx);
        Sound(ctx, "FE_Activate");
        return;
    }
    // about to start, or to leave: the screen's own rows again for it, and this screen's state is done with (the next
    // New Game may be made where this one was)
    if (Button({4, 5, 8, 9}, kUp, false)) {
        HideRow(ctx);
        s.self = 0;
    }
}

// the game type is being steered to another (the barrel takes the new one after this update, so a row of ours could
// still be up when Grinder+ wants the barrel for GRINDER+): the row stays down while it is
bool Steering(uint32_t self) {
    if (R32(self + kFocus) != R32(self + kType)) return false;
    for (int p = 0; p < 4; p++) {
        const input::Pad pad = input::LastTitleRead(p);
        if ((pad.buttons & 0xC) || pad.lx > 12000 || pad.lx < -12000) return true;
    }
    return false;
}

// the screen has read the buttons: the row follows the game type
void After(X86Context& ctx, uint32_t self) {
    if (!Usable(self) || s.self != self || s.options) return;
    if (!BotsHere(self) || Steering(self) || Button({4, 5, 8, 9}, kUp, false)) return HideRow(ctx);
    if (!s.plus_row) ShowRow(ctx);
    if (s.row.barrel) W32(s.row.barrel + kFlags, R32(s.row.barrel + kFlags) | kShown);
}

std::string Help(uint32_t focus) {
    if (s.options) {
        const std::vector<Setting> all = Settings(mechassault::bots::TeamType(s.type));
        for (int i = 0; i < s.used; i++)
            if (focus == s.rows[i].barrel) return all[size_t(i)].help;
        return {};
    }
    if (s.row.barrel && focus == s.row.barrel)
        return Say("Computer-controlled 'Mechs that fill the empty places. Press A to choose how many and how well they fight.",
                   "Computergesteuerte Mechs füllen die freien Plätze. Drücken Sie A, um ihre Anzahl und ihr Können zu wählen.",

                   "Des Mechs contrôlés par l'ordinateur prennent les places libres. Appuyez sur A pour choisir leur nombre et leur niveau.");
    return {};
}

}  // namespace

namespace mechassault {
// what a left click on New Game is (src/common/keyboard_pad.cpp): -1 A, as anywhere else (not New Game, or A is the
// row's own), 0 nothing, 1 the highlighted row's >>
int NewGameClick() { return NowMs() - g_click_at.load() < 200 ? g_click.load() : -1; }
}  // namespace mechassault

// New Game's update, past its prologue (0x9425C, ecx the screen)
void MechAssaultBotsNewGame(X86Context& ctx, uint8_t*) { Start(ctx, ctx.ecx); }

// New Game's update, the buttons read (0x94502, esi the screen, al what the read said: kept)
void MechAssaultBotsNewGameRead(X86Context& ctx, uint8_t*) {
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    After(ctx, ctx.esi);
    ctx.eax = eax;
    ctx.ecx = ecx;
    ctx.edx = edx;
}

// the help line is about to be set (0x944F4: its text at [esp], esi the screen)
void MechAssaultBotsHelp(X86Context& ctx, uint8_t*) {
    if (!s.self || ctx.esi != s.self) return;
    const std::string text = Help(R32(s.self + kFocus));
    if (!text.empty()) W32(ctx.esp, Wide(text));
}
