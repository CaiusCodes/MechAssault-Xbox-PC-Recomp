// Grinder+ in the game's own New Game screen (Rev 1, Local and LAN alike): GRINDER+ is a game type beside GRINDER, with a
// row of its own, WAVE OPTIONS, that turns the screen's six rows into the options of the waves and back. There are more
// options than rows: X turns to the next page of them.
//
// The screen (MAMenuNetNewGame, vtable 0x313A18) is its layout's six rows, each a barrel (a widget with a vector of
// choices at +0x98, 0x18 bytes each with the value at +0xC, the chosen one's index at +0x150 and the listener told of a
// change at +0x94) with its label, focus bar and arrows as children. GRINDER+ is a second entry of value 6 (Grinder) in
// the game type's barrel, so the screen treats it as Grinder throughout; only its place in the list tells it apart.
// The options take the barrels over by swapping the vectors: the game's own choices are kept aside untouched and put
// back before the screen sees A, B or Start again. Everything runs at the start of the screen's own update (0x94240);
// the help line is replaced where the screen sets it (0x944F6).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#include "common/release.h"
#include "core/input.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "game/grinder_plus.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault::plus {
Options LastOptions();               // grinder_plus.cpp: as last hosted
void KeepOptions(const Options& o);
std::string Result();                // the match that just ended, in a line; empty when it was no Grinder+ one
}  // namespace mechassault::plus

namespace {

using kernel::R32;
using kernel::W32;
using mechassault::plus::Options;
using mechassault::plus::Say;

constexpr uint32_t kNewGameVt = 0x313A18;
constexpr uint32_t kType = 0x12C, kMap = 0x128, kPublic = 0x13C, kPrivate = 0x138, kScore = 0x130, kTime = 0x134;
constexpr uint32_t kTree = 0x50, kFocus = 0x10;
constexpr uint32_t kChoices = 0x98, kChosen = 0x150, kListener = 0x94, kFlags = 0x70, kBounded = 0x1A0;
constexpr uint32_t kShown = 2;  // in a barrel's flags
constexpr uint32_t kAdd = 0xC1D60, kClear = 0xC1EA0, kChoose = 0xBE430;  // thiscall (barrel; ...)
constexpr uint32_t kTypeName = 0x109A60, kGameText = 0x84D30;            // cdecl (type), (string id) -> wide text
constexpr uint32_t kSetFocus = 0x6A2A0;                                  // thiscall (menu; widget, 0)
constexpr uint32_t kSession = 0x3B5770;
constexpr uint32_t kButtons = 0x37ED08, kClock = 0x37F66C;  // 12 bytes a button (+4 pressed, +8 let go, when), 20 a pad
constexpr uint32_t kSetText = 0x8F520;

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }
uint32_t Call(X86Context& ctx, uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
// a wide string of ours for the game to copy (a few slots, used in turn)
uint32_t Wide(const std::u16string& s) {
    static uint32_t base = 0;
    static int slot = 0;
    if (!base && !(base = mem::AllocSystem(4 * 1024))) return 0;
    const uint32_t out = base + 1024 * uint32_t(slot++ & 3);
    const size_t n = std::min<size_t>(s.size(), 511);
    for (size_t i = 0; i < n; i++) kernel::W16(out + 2 * uint32_t(i), uint16_t(s[i]));
    kernel::W16(out + 2 * uint32_t(n), 0);
    return out;
}
std::u16string From(const std::string& s) {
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
std::u16string Read(uint32_t va) {
    std::u16string s;
    for (uint32_t i = 0; i < 64 && Ok(va + 2 * i, 2) && kernel::R16(va + 2 * i); i++) s += char16_t(kernel::R16(va + 2 * i));
    return s;
}
uint32_t Named(uint32_t tree, const char* name) {
    int guard = 0;
    for (uint32_t w = Ok(tree, 0x34) ? R32(tree + 0x30) : 0; Ok(w, 0x94) && guard < 256; guard++, w = R32(w + 0x40))
        if (const uint32_t n = R32(w + 0x24); Ok(n, 1) && kernel::ReadCString(n, 40) == name) return w;
    return 0;
}
uint32_t Count(uint32_t barrel) { return (R32(barrel + kChoices + 4) - R32(barrel + kChoices)) / 0x18; }
uint32_t ValueAt(uint32_t barrel, uint32_t i) { return R32(R32(barrel + kChoices) + i * 0x18 + 0xC); }

// --- the rows

struct Row {
    uint32_t at;          // the barrel's place in the menu
    const char* label;    // its label's name in the layout
    uint32_t text;        // and the game's own words for it
};
constexpr Row kRows[6] = {{kType, "Game Text", 32045},     {kMap, "Mission Text", 32046},         {kPublic, "Public Text", 32041},
                          {kPrivate, "Private Text", 32042}, {kScore, "Kill/Scores Text", 32039}, {kTime, "Time Limit", 32040}};

// a barrel as the game had it
struct Kept {
    uint32_t barrel = 0, choices[3] = {}, chosen = 0, listener = 0, shown = 0, state = 0;
};
struct Choice {
    std::string text;
    int value;
};

struct Screen {
    uint32_t self = 0;      // the New Game screen these belong to
    bool plus = false;      // GRINDER+ is chosen
    bool options = false;   // the rows are the options
    Kept row;               // WAVE OPTIONS' barrel as it was, while the row shows
    uint32_t row_at = 0;
    Kept rows[6];
    int page = 0;           // of the options: rows 6 * page to 6 * page + 5 of Settings()
    Options o;
    int best = 0;
};
Screen s;
bool g_hosting = false;  // the last frame of New Game had GRINDER+ chosen

int PlusIndex(uint32_t type) {
    bool grinder = false;
    for (uint32_t i = 0; i < Count(type); i++) {
        if (ValueAt(type, i) != 6) continue;
        if (grinder) return int(i);
        grinder = true;
    }
    return -1;
}

Kept Take(uint32_t barrel) {
    Kept k;
    k.barrel = barrel;
    for (uint32_t i = 0; i < 3; i++) {
        k.choices[i] = R32(barrel + kChoices + 4 * i);
        W32(barrel + kChoices + 4 * i, 0);
    }
    k.chosen = R32(barrel + kChosen);
    k.listener = R32(barrel + kListener);
    k.shown = R32(barrel + kFlags) & 2;
    k.state = R32(barrel + 0x48);
    W32(barrel + kChosen, 0xFFFFFFFFu);
    W32(barrel + kListener, 0);  // a change here is not the screen's business
    W32(barrel + kFlags, R32(barrel + kFlags) | 2);
    return k;
}
void GiveBack(X86Context& ctx, Kept& k) {
    if (!k.barrel) return;
    Call(ctx, kClear, k.barrel, {});  // our texts back to the game's heap
    for (uint32_t i = 0; i < 3; i++) W32(k.barrel + kChoices + 4 * i, k.choices[i]);
    W32(k.barrel + kChosen, k.chosen);
    W32(k.barrel + kListener, k.listener);
    W32(k.barrel + kFlags, (R32(k.barrel + kFlags) & ~2u) | k.shown);
    k = {};
}
void Label(X86Context& ctx, int row, const std::u16string& text) {
    if (const uint32_t w = Named(R32(s.self + kTree), kRows[row].label)) Call(ctx, kSetText, w, {Wide(text)});
}
void OwnLabel(X86Context& ctx, int row) {
    const uint32_t w = Named(R32(s.self + kTree), kRows[row].label);
    if (w) Call(ctx, kSetText, w, {kernel::CallGuest(ctx, kGameText, {kRows[row].text})});
}
void Fill(X86Context& ctx, uint32_t barrel, const std::vector<Choice>& choices, int value) {
    int chosen = 0;
    for (size_t i = 0; i < choices.size(); i++) {
        // the mission's barrel holds pointers, which the screen follows: 0 there; the others' stay below 16
        Call(ctx, kAdd, barrel, {Wide(From(choices[i].text)), 0, 0xFFFFFFFFu, 1});
        if (choices[i].value <= value) chosen = int(i);
    }
    W32(barrel + kChosen, uint32_t(chosen));
}

std::vector<Choice> Numbers(std::initializer_list<int> v) {
    std::vector<Choice> c;
    for (int n : v) c.push_back({std::to_string(n), n});
    return c;
}
std::vector<Choice> Fields() {
    std::vector<Choice> c;
    for (int i = 0; i < int(std::size(mechassault::plus::kFieldSizes)); i++) c.push_back({std::to_string(mechassault::plus::kFieldSizes[i]), i});
    return c;
}
struct Setting {
    std::string label, help;
    std::vector<Choice> choices;
    int Options::*value;
};
std::vector<Setting> Settings() {
    return {
        {Say("Start Wave:", "Erste Welle:", "Première vague :"),
         Say("The wave the match begins with. Later waves bring more and heavier 'Mechs.",
             "Die Welle, mit der das Spiel beginnt. Spätere Wellen bringen mehr und schwerere Mechs.",
             "La vague par laquelle la partie commence. Les suivantes amènent des Mechs plus nombreux et plus lourds."),
         Numbers({1, 2, 3, 5, 8, 10, 15, 20, 25, 30}), &Options::start},
        {Say("Enemies:", "Gegner:", "Ennemis :"),
         Say("Enemy 'Mechs in wave 1. Each wave after it has one more.", "Gegnerische Mechs in Welle 1. Jede weitere Welle hat einen mehr.",
             "Mechs ennemis de la vague 1. Chaque vague suivante en compte un de plus."),
         Numbers({1, 2, 3, 4, 5, 6, 8, 10, 12, 15}), &Options::enemies},
        {Say("Difficulty:", "Schwierigkeit:", "Difficulté :"),
         Say("How well the enemy aims, how fast it fires and how much it can take.",
             "Wie gut der Gegner zielt, wie schnell er schießt und wie viel er aushält.",
             "La précision de l'ennemi, sa cadence de tir et sa résistance."),
         {{Say("Easy", "Leicht", "Facile"), 0}, {Say("Normal", "Normal", "Normal"), 1}, {Say("Hard", "Schwer", "Difficile"), 2}, {Say("Extreme", "Extrem", "Extrême"), 3}},
         &Options::difficulty},
        {Say("Respawns:", "Wiedereinstieg:", "Retour en jeu :"),
         Say("When a destroyed player comes back. Unless that is always, the match ends once every player is down.",
             "Wann ein zerstörter Spieler zurückkommt. Außer bei Immer endet das Spiel, sobald alle zerstört sind.",
             "Quand un joueur détruit revient. Sauf avec Toujours, la partie se termine quand tous sont détruits."),
         {{Say("Never", "Nie", "Jamais"), Options::kNever}, {Say("Next wave", "Nächste Welle", "Vague suivante"), Options::kEachWave}, {Say("Always", "Immer", "Toujours"), Options::kAlways}},
         &Options::respawn},
        {Say("Repairs:", "Reparatur:", "Réparations :"),
         Say("How far every player's 'Mech is repaired after each wave.", "Wie weit der Mech jedes Spielers nach jeder Welle repariert wird.",
             "Jusqu'où le Mech de chaque joueur est réparé après chaque vague."),
         {{Say("None", "Keine", "Aucune"), Options::kNone}, {Say("Half", "Halb", "Moitié"), Options::kHalf}, {Say("Full", "Voll", "Complètes"), Options::kFull}},
         &Options::repairs},
        {Say("Bosses:", "Bosse:", "Boss :"),
         Say("Waves that also bring a boss: an Atlas or a Ragnarok with far more armor.",
             "Wellen, die auch einen Boss bringen: einen Atlas oder Ragnarok mit weit mehr Panzerung.",
             "Les vagues qui amènent aussi un boss : un Atlas ou un Ragnarok bien mieux blindé."),
         {{Say("None", "Keine", "Aucun"), 0}, {Say("Every 10 waves", "Alle 10 Wellen", "Toutes les 10"), 1}, {Say("Every 5 waves", "Alle 5 Wellen", "Toutes les 5"), 2}, {Say("Every 3 waves", "Alle 3 Wellen", "Toutes les 3"), 3}},
         &Options::bosses},
        {Say("'Mechs:", "Mechs:", "Mechs :"),
         Say("Which 'Mechs come. Lighter first: light ones in the first waves, heavier ones later. Any: all ten from wave 1.",
             "Welche Mechs kommen. Leichte zuerst: leichte in den ersten Wellen, schwerere später. Alle: alle zehn ab Welle 1.",
             "Quels Mechs viennent. Légers d'abord : des légers au début, des plus lourds ensuite. Tous : les dix dès la vague 1."),
         {{Say("Lighter first", "Leichte zuerst", "Légers d'abord"), 0}, {Say("Any", "Alle", "Tous"), 1}},
         &Options::mechs},
        {Say("At Once:", "Gleichzeitig:", "En même temps :"),
         Say("The most enemy 'Mechs on the field at once. The rest of a wave comes as they fall.",
             "Die meisten gegnerischen Mechs gleichzeitig im Feld. Der Rest einer Welle kommt, wenn sie fallen.",
             "Le plus de Mechs ennemis en même temps sur le terrain. Le reste de la vague arrive quand ils tombent."),
         Fields(), &Options::field},
    };
}
int Pages() { return int(Settings().size() + 5) / 6; }

// --- the row on the screen's first page

void ShowRow(X86Context& ctx) {
    if (s.row.barrel) return;
    // the first of the screen's rows this kind of game does not use: the public places on one console, the private
    // ones over LAN
    const uint32_t session = R32(kSession);
    s.row_at = session && R32(session + 0x35C) == 2 ? kPublic : kPrivate;
    const uint32_t barrel = R32(s.self + s.row_at);
    s.row = Take(barrel);
    Fill(ctx, barrel, {{Say("Change", "Ändern", "Modifier"), 0}}, 0);
    Label(ctx, s.row_at == kPublic ? 2 : 3, From(Say("Wave Options:", "Wellen-Optionen:", "Options des vagues :")));
}
void HideRow(X86Context& ctx) {
    if (!s.row.barrel) return;
    if (R32(s.self + kFocus) == s.row.barrel) Call(ctx, kSetFocus, s.self, {R32(s.self + kType), 0});
    GiveBack(ctx, s.row);
    OwnLabel(ctx, s.row_at == kPublic ? 2 : 3);
}

// --- the options

void Title(X86Context& ctx, bool options) {
    char page[16];
    std::snprintf(page, sizeof page, " %d/%d", s.page + 1, Pages());
    if (const uint32_t w = Named(R32(s.self + kTree), "Title"))
        Call(ctx, kSetText, w, {options ? Wide(From(Say("GRINDER+ WAVES", "FLEISCHWOLF+ WELLEN", "VAGUES DE BROYEUR+") + page)) : kernel::CallGuest(ctx, kGameText, {6})});
}
// the rows as that page of the options (they are taken already); one past the last option, a row is hidden
void ShowPage(X86Context& ctx) {
    const std::vector<Setting> all = Settings();
    for (int i = 0; i < 6; i++) {
        const uint32_t barrel = s.rows[i].barrel;
        const size_t n = size_t(6 * s.page + i);
        Call(ctx, kClear, barrel, {});  // the last page's texts back to the game's heap
        W32(barrel + kChosen, 0xFFFFFFFFu);
        if (n < all.size()) {
            W32(barrel + kFlags, R32(barrel + kFlags) | kShown);
            Fill(ctx, barrel, all[n].choices, s.o.*all[n].value);
            Label(ctx, i, From(all[n].label));
        } else {
            W32(barrel + kFlags, R32(barrel + kFlags) & ~kShown);
        }
    }
    Title(ctx, true);
    Call(ctx, kSetFocus, s.self, {R32(s.self + kType), 0});
}
void OpenOptions(X86Context& ctx) {
    HideRow(ctx);
    for (int i = 0; i < 6; i++) s.rows[i] = Take(R32(s.self + kRows[i].at));
    s.page = 0;
    s.options = true;
    ShowPage(ctx);
}
void ReadOptions() {
    const std::vector<Setting> all = Settings();
    for (int i = 0; i < 6; i++) {
        const size_t at = size_t(6 * s.page + i);
        const uint32_t n = R32(s.rows[i].barrel + kChosen);
        if (at < all.size() && n < all[at].choices.size()) s.o.*all[at].value = all[at].choices[n].value;
    }
}
void NextPage(X86Context& ctx) {
    ReadOptions();
    s.page = (s.page + 1) % Pages();
    ShowPage(ctx);
}
void CloseOptions(X86Context& ctx) {
    ReadOptions();
    for (int i = 0; i < 6; i++) {
        GiveBack(ctx, s.rows[i]);
        OwnLabel(ctx, i);
    }
    s.page = 0;
    Title(ctx, false);
    s.options = false;
    mechassault::plus::KeepOptions(s.o);
    ShowRow(ctx);
    Call(ctx, kSetFocus, s.self, {R32(s.self + kType), 0});  // so that the next A goes on to Staging, not here again
}

// one of the buttons (4 and 8 accept, 5 and 9 go back) on any pad went down or was let go in this frame; taken: the screen
// no longer sees it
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
constexpr uint32_t kDown = 4, kUp = 8;

void Sound(X86Context& ctx, const char* name) {
    static uint32_t text = 0;
    if (!text && !(text = mem::AllocSystem(64))) return;
    std::memcpy(kernel::HostPtr(text), name, std::strlen(name) + 1);
    if (const uint32_t sounds = kernel::CallGuest(ctx, 0xDD870, {})) Call(ctx, 0xDD6B0, sounds, {text, 0, 0});
}

std::string MapFile(uint32_t self) {
    const uint32_t maps = R32(self + kMap), i = R32(maps + kChosen);
    if (i >= Count(maps)) return {};
    const uint32_t entry = ValueAt(maps, i), name = Ok(entry, 0x30) ? R32(entry) : 0;
    std::string f = Ok(name, 1) ? kernel::ReadCString(name, 128) : std::string();
    if (const size_t slash = f.find_last_of("\\/"); slash != std::string::npos) f = f.substr(slash + 1);
    if (const size_t dot = f.find('.'); dot != std::string::npos) f = f.substr(0, dot);
    return f;
}

// what the help line says instead of the game's, or nothing
std::string Help(uint32_t focus) {
    if (s.options) {
        const std::vector<Setting> all = Settings();
        char more[96];
        std::snprintf(more, sizeof more, Say("X: page %d of %d.", "X: Seite %d von %d.", "X : page %d sur %d.").c_str(), (s.page + 1) % Pages() + 1, Pages());
        for (int i = 0; i < 6; i++)
            if (const size_t at = size_t(6 * s.page + i); focus == s.rows[i].barrel && at < all.size()) return all[at].help + "\n" + more;
        return {};
    }
    if (!s.plus) return {};
    if (focus == R32(s.self + kType) || (s.row.barrel && focus == s.row.barrel)) {
        std::string t = focus == R32(s.self + kType)
                            ? Say("Fight wave after wave of enemy 'Mechs, alone or together. Set up the waves under Wave Options.",
                                  "Bekämpfe Welle um Welle gegnerischer Mechs, allein oder gemeinsam. Die Wellen stellst du unter Wellen-Optionen ein.",
                                  "Affrontez vague après vague de Mechs ennemis, seul ou ensemble. Réglez les vagues dans Options des vagues.")
                            : Say("Start wave, enemies, difficulty, respawns, repairs, bosses, 'Mechs and how many at once.",
                                  "Erste Welle, Gegner, Schwierigkeit, Wiedereinstieg, Reparatur, Bosse, Mechs und wie viele gleichzeitig.",
                                  "Première vague, ennemis, difficulté, retour en jeu, réparations, boss, Mechs et combien en même temps.");
        if (const int best = mechassault::plus::BestWave(MapFile(s.self), s.o)) {
            char b[96];
            std::snprintf(b, sizeof b, Say("Best on this arena with these options: wave %d.", "Rekord in dieser Arena mit diesen Optionen: Welle %d.", "Record dans cette arène avec ces options : vague %d.").c_str(), best);
            t += std::string("\n") + b;
        }
        return t;
    }
    return {};
}

}  // namespace

namespace mechassault::plus {

bool MenuIsPlus(uint32_t self) {
    const uint32_t type = R32(self + kType);
    const int at = Ok(type, 0x1A4) ? PlusIndex(type) : -1;
    return at >= 0 && R32(type + kChosen) == uint32_t(at);
}
bool MenuOptionsUp() { return s.options; }
// New Game as last hosted (src/game/remember.cpp): GRINDER+ instead of GRINDER
void MenuPick(X86Context& ctx, uint32_t self) {
    const uint32_t type = R32(self + kType);
    if (const int i = PlusIndex(type); i >= 0) Call(ctx, kChoose, type, {uint32_t(i), 1});
}

bool HostChose(Options& o) {
    if (const char* e = std::getenv("XBE_GRINDER_PLUS")) {  // tests: start,enemies,difficulty,respawn,repairs,bosses
        Options t;
        // and optionally ,mechs,field (0 lighter first, 1 any; an index into kFieldSizes)
        if (std::sscanf(e, "%d,%d,%d,%d,%d,%d,%d,%d", &t.start, &t.enemies, &t.difficulty, &t.respawn, &t.repairs, &t.bosses, &t.mechs, &t.field) >= 6 &&
            Options::Unpack(t.Pack(), t)) {
            o = t;
            return true;
        }
    }
    if (!g_hosting) return false;
    o = s.o;
    return true;
}

// every menu, each frame: New Game was left; and the Game Over screen (vtable 0x312280) gets how far the match went in the
// line where other games name their winner (its widget at +0x54, made empty at 0x8950E)
void MenuFrame(X86Context& ctx, uint32_t self) {
    if (!Rev1() || !self) return;
    if (R32(self) != kNewGameVt) g_hosting = false, s = {};
    static uint32_t line = 0;
    static std::string shown;
    if (R32(self) != 0x312280) {
        line = 0;
        return;
    }
    const uint32_t w = R32(self + 0x54);
    const std::string text = Ok(w, 0xE8) ? Result() : std::string();
    if (text.empty() || (w == line && text == shown)) return;
    line = w;
    shown = text;
    Call(ctx, kSetText, w, {Wide(From(text))});
}

// New Game, at the start of its update
static void NewGame(X86Context& ctx, uint32_t self) {
    if (!Rev1() || !self || R32(self) != kNewGameVt || !R32(self + kTree)) return;
    for (const Row& r : kRows)
        if (!Ok(R32(self + r.at), 0x1A4)) return;
    if (s.self != self) {
        s = {};
        s.self = self;
        s.o = LastOptions();
    }
    static bool x_was = false;
    bool x = false;
    for (int p = 0; p < 4; p++) x = x || input::LastTitleRead(p).analog[2] > 0x20;
    const bool pressed_x = x && !x_was;
    x_was = x;
    if (s.options) {
        for (const Row& r : kRows) kernel::G<uint8_t>(R32(self + r.at) + kBounded) = 0;  // the places' limits are not ours
        if (pressed_x) {
            NextPage(ctx);
            Sound(ctx, "FE_Activate");
        }
        Button({4, 5, 8, 9}, kDown, true);
        if (Button({4, 5, 8, 9}, kUp, true)) {
            CloseOptions(ctx);
            Sound(ctx, "FE_Back");
        }
        g_hosting = true;
        return;
    }
    s.plus = MenuIsPlus(self);
    g_hosting = s.plus;
    if (!s.plus) return HideRow(ctx);
    const bool on_row = s.row.barrel && R32(self + kFocus) == s.row.barrel;
    if (on_row) Button({4, 8}, kDown, true);
    if (pressed_x || (on_row && Button({4, 8}, kUp, true))) {
        OpenOptions(ctx);
        Sound(ctx, "FE_Activate");
        return;
    }
    // about to start, or to leave: the screen's own rows again for it
    if (Button({4, 5, 8, 9}, kUp, false)) HideRow(ctx);
    else ShowRow(ctx);
}

}  // namespace mechassault::plus

void MechAssaultPlusNewGame(X86Context& ctx, uint8_t*) { mechassault::plus::NewGame(ctx, ctx.ecx); }

// the New Game list was given one of its types (0x93A7D, esi the type, ebx the screen): GRINDER+ after GRINDER
void MechAssaultPlusTypes(X86Context& ctx, uint8_t*) {
    if (ctx.esi != 6 || !mechassault::Rev1()) return;
    const uint32_t type = R32(ctx.ebx + kType), n = Count(type);
    if (!n || ValueAt(type, n - 1) != 6 || PlusIndex(type) >= 0) return;
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    const std::u16string name = Read(Call(ctx, kTypeName, 0, {6}));
    Call(ctx, kAdd, type, {Wide(name + u"+"), 6, 0xFFFFFFFFu, 1});
    ctx.eax = eax;
    ctx.ecx = ecx;
    ctx.edx = edx;
}

// the help line is about to be set (0x944F6: its text at [esp])
void MechAssaultPlusHelp(X86Context& ctx, uint8_t*) {
    if (!s.self || ctx.esi != s.self) return;
    const std::string text = Help(R32(s.self + kFocus));
    if (!text.empty()) W32(ctx.esp, Wide(From(text)));
}
