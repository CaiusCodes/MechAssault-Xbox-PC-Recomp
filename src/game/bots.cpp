// AI bots in multiplayer matches (Rev 1): computer-driven 'Mechs fill the places people leave free in Destruction, Team
// Destruction and the two Last Man Standing types, on one console and over System Link. docs/BOTS.md has the rules,
// the menus and what was tested.
//
// A bot is a player like any other. When a level starts, the game makes a player for each person in the session
// (0x1C5980 through the player maker 0x1CDD20, from 0x1CE0F0); right after that every PC makes the same bots with the
// same maker, from the same options, in the same order (MechAssaultBotsMake). So each bot has a name, a side, a
// colour, a place in the score table, a level start and a 'Mech of its own, made, painted, scored and brought back
// after a kill by the game itself, and named in the game's own messages by its network word (pad + 1 | slot << 8), which
// the bots take from the slots no person has. The PC that runs the game (the host; on one console that console) then
// hands each bot's 'Mech to the campaign's AI (Frame), again after every respawn, which gives a 'Mech back to its
// player as a puppet. The other PCs see a bot as they see a person on another PC: through the host's player messages.
// Nothing new goes over the network during a match.
//
// The options travel with the game: on one console they are the host's own choice; over System Link the host puts
// them in the game's "user2" setting (MechAssaultBotsAnnounce), which the game announces and copies to every PC in the
// game but never reads itself, and each PC reads them back from the game it is in.
//
// The arenas come without the map of ways the campaign's AI walks by (only the missions and the two Grinder arenas
// have one). The game still holds the tool that made those maps (0x1AA190, called by nothing): the host builds one
// when the match begins, over the box the level starts span. Some arenas carry a "no-go" bitmap that cuts their map
// into pieces with no way between the bases (Icepack, River City); there the map is built without it, and a bot may
// step wherever a person may (MechAssaultBotsStep).
#include <toml++/toml.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/app.h"
#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "game/bots.h"
#include "game/bots_move.h"
#include "game/bots_pickups.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault::bots {

// --- options

// the number: 0xB7 in the top byte, then the count (3 bits), the skill (2) and the first team's bots plus one (4; 0
// shares them out). Bits 9 to 23 are 0: a later version can use them, and this one refuses what it doesn't know
uint32_t Options::Pack() const {
    if (count <= 0) return 0;
    return 0xB7000000u | uint32_t(std::min(count, 7)) | uint32_t(skill & 3) << 3 | uint32_t(std::clamp(red + 1, 0, 8)) << 5;
}
bool Options::Unpack(uint32_t v, Options& o) {
    if ((v & 0xFFFFFE00u) != 0xB7000000u) return false;
    Options r;
    r.count = int(v & 7);
    r.skill = int(v >> 3 & 3);
    r.red = int(v >> 5 & 15) - 1;
    if (r.count < 1 || r.red > 7) return false;
    o = r;
    return true;
}

// Destruction (10), Team Destruction (3), Last Man Standing (9) and Team Last Man Standing (1)
bool TypeHasBots(uint32_t type) { return type == 10 || type == 3 || type == 9 || type == 1; }
bool TeamType(uint32_t type) { return type == 3 || type == 1; }

std::string Say(const char* en, const char* de, const char* fr) {
    const uint32_t lang = app::Get().language;
    return lang == 3 ? de : lang == 4 ? fr : en;
}

// --- the choice, kept in settings\bots.toml (the game's saves are not touched)

namespace {

std::filesystem::path File() {
    const int n = app::Instance();
    return app::Paths().settings / (n > 1 ? "bots-" + std::to_string(n) + ".toml" : std::string("bots.toml"));
}
Options& Kept() {
    static Options o = [] {
        Options r;
        std::error_code ec;
        if (!std::filesystem::exists(File(), ec)) return r;
        try {
            std::ifstream in(File(), std::ios::binary);
            const toml::table t = toml::parse(in);
            r.count = int(std::clamp<int64_t>(t["count"].value_or(int64_t(0)), 0, 7));
            r.skill = int(std::clamp<int64_t>(t["skill"].value_or(int64_t(1)), 0, 3));
            r.red = int(std::clamp<int64_t>(t["first_team"].value_or(int64_t(-1)), -1, 7));
        } catch (const std::exception& e) {
            LOGW("bots: %s not readable, starting afresh (%s)", File().filename().string().c_str(), e.what());
        }
        return r;
    }();
    return o;
}

}  // namespace

Options Chosen() { return Kept(); }
void Choose(const Options& o) {
    Options& k = Kept();
    if (k.count == o.count && k.skill == o.skill && k.red == o.red) return;
    k = o;
    std::filesystem::path part = File();
    part += ".new";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << "# AI bots in multiplayer: the host's last choice (count 0 to 7; skill 0 easy to 3 expert; first_team -1 shares them out)\n"
            << "count = " << o.count << "\nskill = " << o.skill << "\nfirst_team = " << o.red << "\n";
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(part, File(), ec);
    if (ec) LOG_FIRST(3, "bots: the choice was not written (%s)", ec.message().c_str());
}

namespace {

using kernel::R32;
using kernel::W32;

// Rev 1
constexpr uint32_t kSession = 0x3B5770, kSessionVt = 0x337100;  // the network session: type +0x354, mode +0x35C (2 one console)
constexpr uint32_t kWorldPtr = 0x3B06F8, kIsHost = 0xCE840;      // the world; thiscall (world) -> this PC runs the game
constexpr uint32_t kSetupPtr = 0x3B3B00;                         // the level's setup: +0x134 the 'Mechs the level offers
constexpr uint32_t kPlayersBegin = 0x3B3A8C, kPlayersEnd = 0x3B3A90, kMechOf = 0xDDED0;
constexpr uint32_t kMakePlayer = 0x1CDD20;                       // cdecl (player info, session)
constexpr uint32_t kGameInfo = 0x1C5530, kGameKey = 0x3B5758;    // (key) -> the game this PC is in; its settings
constexpr uint32_t kIntSetting = 0x1E4380, kUser2 = 0x337144;    // thiscall (game; name) -> the number; "user2"
constexpr uint32_t kSeed = 0x1C75F0;                             // thiscall (session) -> the game's shared random seed
constexpr uint32_t kCountPlayers = 0x1C5FC0;                     // thiscall (session) -> people in Staging
constexpr uint32_t kMechVt = 0x31FCA0;
constexpr uint32_t kStarts = 0x3B50E0;                           // the level starts' ids: begin, end
constexpr uint32_t kPaths = 0x3B3880, kPathDbVt = 0x328930;      // the level's ways: +0xA4 for 'Mechs, +0xB4 the other
constexpr uint32_t kGround = 0x3B4C88;                           // +0xA4 the no-go bitmap
constexpr uint32_t kBuildWays = 0x1AA190, kWaysInit = 0x1A8C40;  // thiscall (map; entities, x0, z0, width, depth)
constexpr uint32_t kAlloc = 0x1E020, kFree = 0x1E060;            // the game's heap, cdecl
constexpr uint32_t kElemental = 0x7E33;
constexpr float kSight = 3000;  // how far a bot looks for someone to fight (an arena is about 2000 across)

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }
float Float(uint32_t va) { return kernel::G<float>(va); }
uint32_t Call(X86Context& ctx, uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
uint32_t Session() {
    const uint32_t s = R32(kSession);
    return Ok(s, 0x700) && R32(s) == kSessionVt ? s : 0;
}
uint32_t World() {
    const uint32_t w = R32(kWorldPtr);
    return Ok(w, 0xAC) ? w : 0;
}
uint32_t Db() {
    const uint32_t w = World(), db = w ? R32(w + 0xA8) : 0;
    return Ok(db, 0x60) ? db : 0;
}
uint32_t Find(uint32_t id) {
    const uint32_t db = Db();
    if (!db || !id) return 0;
    const uint32_t b0 = R32(db + 0x30), b1 = R32(db + 0x34);
    if (!b0 || b1 <= b0) return 0;
    int guard = 0;
    for (uint32_t e = R32(b0 + 4 * (id % ((b1 - b0) / 4))); Ok(e, 12) && guard < 4096; e = R32(e), guard++)
        if (R32(e + 4) == id) return R32(e + 8);
    return 0;
}
std::vector<uint32_t> Players() {
    std::vector<uint32_t> out;
    const uint32_t b = R32(kPlayersBegin), e = R32(kPlayersEnd);
    if (!Ok(b, 4) || e <= b || e - b > 4 * 16) return out;
    for (uint32_t p = b; p < e; p += 4)
        if (const uint32_t player = R32(p); Ok(player, 0x198)) out.push_back(player);
    return out;
}
// the players made so far, before the level lists them (it does once they are placed): every entity of the player
// class in the level's table, but the template they are made from
constexpr uint32_t kPlayerClass = 0x3B3A84, kIsA = 0x6EF90;  // thiscall (entity; class) -> it is one
std::vector<uint32_t> PlayersMade(X86Context& ctx) {
    std::vector<uint32_t> out;
    const uint32_t db = Db(), b0 = db ? R32(db + 0x30) : 0, b1 = db ? R32(db + 0x34) : 0;
    if (!b0 || b1 <= b0 || b1 - b0 > 4 * 65536) return out;
    for (uint32_t b = b0; b < b1; b += 4) {
        int guard = 0;
        for (uint32_t e = R32(b); Ok(e, 12) && guard < 4096; e = R32(e), guard++) {
            const uint32_t obj = R32(e + 8);
            if (!Ok(obj, 0x198) || (R32(obj + 4) & 0x10) || !kernel::G<uint8_t>(obj + 0xC3) || !kernel::G<uint16_t>(obj + 0xB4)) continue;
            if (Call(ctx, kIsA, obj, {R32(kPlayerClass)}) & 0xFF) out.push_back(obj);
        }
    }
    return out;
}
uint16_t Word(uint32_t player) { return kernel::G<uint16_t>(player + 0xB4); }
bool Place(uint32_t obj, float* xyz) {
    const uint32_t frame = Ok(obj, 0xA8) ? R32(obj + 0xA0) : 0;
    if (!Ok(frame, 0x78)) return false;
    const uint32_t body = R32(obj + 0xA4), at = Ok(body, 12) ? body : frame + 0x48;
    for (uint32_t i = 0; i < 3; i++) xyz[i] = Float(at + 4 * i);
    return true;
}
float Apart(const float* a, const float* b) { return std::hypot(a[0] - b[0], a[2] - b[2]); }
bool Down(uint32_t mech) { return !Ok(mech, 0x8C4) || R32(mech + 0x8C0) != 0 || kernel::G<uint8_t>(mech + 0x81) != 0; }
bool Spectator(uint32_t mech) { return R32(mech + 0x4C0) == 0x16; }  // Last Man Standing's stand-in after a death

// the same numbers on every PC, whatever its C++ library (Windows and Linux PCs play together)
struct Dice {
    uint32_t s;
    uint32_t Next() {
        s = s * 1664525u + 1013904223u;
        return s >> 8;
    }
    int Below(int n) { return n > 0 ? int(Next() % uint32_t(n)) : 0; }
};

// callsigns of our own, one per bot, drawn anew for each match from the game's seed
constexpr const char* kCallsigns[] = {"Anvil",  "Brimstone", "Cinder", "Dagger", "Ember",   "Flint",  "Gauntlet", "Havoc",
                                      "Ironside", "Jackal",  "Kestrel", "Lancer", "Mauler", "Nomad",  "Onyx",     "Piston",
                                      "Quarry", "Rampart",   "Sable",  "Talon",  "Umbra",   "Vandal", "Warden",   "Zephyr"};

// how a bot fights at each skill: the section "skill" below (ApplySkill)

struct Base {  // a 'Mech's own AI settings, before a skill was applied to them
    float aim, burst, pause;
};

struct Match {
    bool active = false;   // this level has bots
    bool host = false;     // and this PC drives them
    bool local = false;    // one console
    Options o;
    std::vector<uint16_t> words;  // the bots' network words
    std::vector<std::string> names;  // and their names, in the same order
    bool ways = false;     // the map of ways was seen to
    bool open = false;     // built without the no-go bitmap: bots step anywhere
    bool teams = false;    // a team game
    uint32_t db = 0;       // the level's ways object while we made it (a stand-in in an arena)
    std::unordered_map<uint32_t, Base> base;  // by 'Mech id: also the 'Mechs this PC drives
    double begun = 0;
    struct Still {
        float at[3];
        double since;
    };
    std::unordered_map<uint16_t, Still> still;  // by network word: where each bot was last seen getting somewhere
    std::vector<std::array<float, 3>> starts;   // the level's start places
    uint32_t frames = 0;
};
Match g;
uint32_t g_map = 0, g_standin = 0;  // what we built for the last level, freed once a new one starts

double Now() { return kernel::G<double>(0x38D758); }

// --- making the bots (every PC)

uint32_t Wide(const std::string& s) {  // the player maker copies the name
    static uint32_t base = 0;
    if (!base && !(base = mem::AllocSystem(128))) return 0;
    const size_t n = std::min<size_t>(s.size(), 31);
    for (size_t i = 0; i < n; i++) kernel::W16(base + 2 * uint32_t(i), uint16_t(uint8_t(s[i])));
    kernel::W16(base + 2 * uint32_t(n), 0);
    return base;
}

void FreeWays(X86Context& ctx) {
    if (g_map) Call(ctx, R32(R32(g_map)), g_map, {1});  // its destructor, which frees it
    if (g_standin && R32(kPaths) == g_standin) W32(kPaths, 0);  // the game would leave it pointing there
    if (g_standin) kernel::CallGuest(ctx, kFree, {g_standin});
    g_map = g_standin = 0;
}

void Forget();
void SkillsMade();
uint32_t TestMech(uint32_t mech);
void Make(X86Context& ctx) {
    g = {};
    Forget();
    FreeWays(ctx);  // the last level is gone by now
    const uint32_t session = Session();
    if (!Rev1() || !session || !Db()) return;
    const uint32_t type = R32(session + 0x354);
    if (!TypeHasBots(type)) return;
    Options o;
    const bool local = R32(session + 0x35C) == 2;
    if (local) {
        o = Chosen();
    } else {
        const uint32_t game = kernel::CallGuest(ctx, kGameInfo, {kGameKey});
        if (!game || !Options::Unpack(Call(ctx, kIntSetting, game, {kUser2}), o)) return;
    }
    if (o.count <= 0) return;  // a match without bots: nothing more is looked at
    const std::vector<uint32_t> people = PlayersMade(ctx);

    const int n = std::min(o.count, kMostPlayers - int(people.size()));
    if (n <= 0 || people.empty()) return;
    const bool teams = TeamType(type);

    bool slot_used[8] = {}, colour_used[12] = {};
    int side[4] = {};
    for (uint32_t p : people) {
        slot_used[kernel::G<uint8_t>(p + 0xB5) & 7] = true;
        const uint32_t c = R32(p + 0xD8);
        if (c < 12) colour_used[c] = true;
        if (teams && c < 4) side[c]++;
    }
    // the 'Mechs the level offers (all 21 in an arena), but the Elemental, which is no 'Mech
    std::vector<uint32_t> mechs;
    const uint32_t setup = R32(kSetupPtr);
    if (Ok(setup, 0x140)) {
        const uint32_t b = R32(setup + 0x134), e = R32(setup + 0x138);
        if (Ok(b, 4) && e > b && e - b <= 4 * 64)
            for (uint32_t p = b; p < e; p += 4)
                if (R32(p) != kElemental) mechs.push_back(R32(p));
    }
    if (mechs.empty()) mechs = {0x6A85, 0x6A7D, 0x6A79, 0x6A93, 0x6A8B, 0x6A8F};  // Uller, Uziel, Vulture, Catapult, Thor, Mad Cat
    Dice dice{Call(ctx, kSeed, session, {}) ^ 0x5B07u};
    std::vector<int> names(std::size(kCallsigns));
    for (size_t i = 0; i < names.size(); i++) names[i] = int(i);
    for (size_t i = names.size() - 1; i > 0; i--) std::swap(names[i], names[size_t(dice.Below(int(i) + 1))]);

    // the sides: as the host chose, or each bot to the side with the fewest so far; never everyone on one side
    std::vector<int> sides;
    for (int i = 0; i < n; i++) {
        int t = 0;
        if (o.red >= 0) {
            t = i < o.red ? 0 : 1;
        } else {
            for (int k = 1; k < 4; k++)
                if ((k == 1 || side[k]) && side[k] < side[t]) t = k;
        }
        sides.push_back(t);
        side[t]++;
    }
    if (teams) {
        int used = 0;
        for (int k = 0; k < 4; k++) used += side[k] > 0;
        if (used < 2) {  // all on one side: the bots go to another, as many as it takes to even them out
            const int full = sides.empty() ? 0 : sides[0], other = full == 0 ? 1 : 0;
            for (int i = 0; i < n && side[other] < side[full]; i++)
                if (sides[size_t(i)] == full) sides[size_t(i)] = other, side[full]--, side[other]++;
        }
    }

    const uint32_t info = mem::AllocSystem(0x40);
    if (!info) return;
    const uint32_t regs[] = {ctx.eax, ctx.ecx, ctx.edx};
    int slot = 7, colour = 0;
    for (int i = 0; i < n; i++) {
        while (slot > 0 && slot_used[slot]) slot--;
        if (slot <= 0 || slot_used[slot]) break;
        slot_used[slot] = true;
        while (colour < 11 && colour_used[colour]) colour++;
        colour_used[colour] = true;
        std::memset(kernel::HostPtr(info), 0, 0x34);
        const std::string name = kCallsigns[names[size_t(i)]];
        W32(info + 0x00, Wide(name));
        W32(info + 0x04, 0xFFFFFFFFu);  // on no PC: a person leaving takes no bot with them
        W32(info + 0x08, uint32_t(slot));
        W32(info + 0x0C, 0);            // pad 0: its word is 1 | slot << 8
        W32(info + 0x10, TestMech(mechs[size_t(dice.Below(int(mechs.size())))]));
        W32(info + 0x14, teams ? uint32_t(sides[size_t(i)]) : uint32_t(colour));  // the side, or the colour
        W32(info + 0x1C, uint32_t(people.size()) + uint32_t(i));                 // its place, which picks its nation
        kernel::CallGuest(ctx, kMakePlayer, {info, session});
        g.words.push_back(uint16_t(1 | slot << 8));
        g.names.push_back(name);
        LOGI("bots: %s, slot %d, 'Mech %u, %s %u", name.c_str(), slot, R32(info + 0x10), teams ? "side" : "colour", R32(info + 0x14));
    }
    ctx.eax = regs[0], ctx.ecx = regs[1], ctx.edx = regs[2];
    if (g.words.empty()) return;
    g.active = true;
    g.local = local;
    g.o = o;
    g.teams = teams;
    g.host = local || (Call(ctx, kIsHost, World(), {}) & 0xFF) != 0;
    g.begun = Now();
    SkillsMade();
    LOGI("bots: %zu in game type %u with %zu %s, skill %d, %s", g.words.size(), type, people.size(), people.size() == 1 ? "person" : "people",
         o.skill, g.host ? "driven here" : "driven by the host");
}

// --- the map of ways (the host)

struct Way {
    uint32_t node;
    float x, z;
};
std::vector<Way> Nodes(uint32_t map) {
    std::vector<Way> out;
    const uint32_t a = R32(map + 4), b = R32(map + 8);
    if (!Ok(a, 4) || b <= a || b - a > 4 * 40000 || !Ok(a, b - a)) return out;
    for (uint32_t p = a; p < b; p += 4)
        if (const uint32_t n = R32(p); Ok(n, 0x34)) out.push_back({n, Float(n + 0xC), Float(n + 0x14)});
    return out;
}
// how many of the places reach the first one's piece of the map
int Joined(uint32_t map, const std::vector<std::array<float, 3>>& at) {
    const std::vector<Way> ways = Nodes(map);
    if (ways.empty() || at.empty()) return 0;
    std::unordered_map<uint32_t, size_t> index;
    for (size_t i = 0; i < ways.size(); i++) index.emplace(ways[i].node, i);
    std::vector<size_t> near;
    for (const auto& p : at) {
        size_t best = 0;
        float d = 1e30f;
        for (size_t i = 0; i < ways.size(); i++) {
            const float e = std::hypot(ways[i].x - p[0], ways[i].z - p[2]);
            if (e < d) d = e, best = i;
        }
        near.push_back(best);
    }
    std::vector<char> seen(ways.size(), 0);
    std::vector<size_t> todo{near[0]};
    seen[near[0]] = 1;
    while (!todo.empty()) {
        const uint32_t n = ways[todo.back()].node;
        todo.pop_back();
        const uint32_t l = R32(n + 0x18), stop = R32(n + 0x1C);
        if (!l || stop <= l || stop - l > 4 * 256 || !Ok(l, stop - l)) continue;
        for (uint32_t q = l; q < stop; q += 4)
            if (const auto it = index.find(R32(q)); it != index.end() && !seen[it->second]) seen[it->second] = 1, todo.push_back(it->second);
    }
    int joined = 0;
    for (size_t i : near) joined += seen[i];
    return joined;
}
uint32_t Build(X86Context& ctx, uint32_t x0, uint32_t z0, uint32_t w, uint32_t d) {
    const uint32_t map = kernel::CallGuest(ctx, kAlloc, {0x3C});
    if (!map) return 0;
    Call(ctx, kWaysInit, map, {});
    if (!(Call(ctx, kBuildWays, map, {Db(), x0, z0, w, d}) & 0xFF) || Nodes(map).empty()) {
        Call(ctx, R32(R32(map)), map, {1});
        return 0;
    }
    return map;
}

void Ways(X86Context& ctx) {
    g.ways = true;
    std::vector<std::array<float, 3>> starts;
    const uint32_t b = R32(kStarts), e = R32(kStarts + 4);
    if (Ok(b, 4) && e > b && e - b <= 4 * 64)
        for (uint32_t p = b; p < e; p += 4)
            if (const uint32_t s = Find(R32(p)); Ok(s, 0xA8)) starts.push_back({Float(s + 0x98), Float(s + 0x9C), Float(s + 0xA0)});
    g.starts = starts;
    // the level's own ways object (MAPathDB), if [0x3B3880] holds one: the game sets it when one loads and never clears
    // it at a level's end, so only one of the right kind is taken
    const uint32_t level = R32(kPaths);
    if (Ok(level, 0xB8) && R32(level) == kPathDbVt && Ok(R32(level + 0xA4), 0x3C) && R32(R32(level + 0xA4) + 8) != R32(R32(level + 0xA4) + 4)) {
        g.db = level;  // the level has its own (a Grinder arena, a downloaded map with one)
        LOGI("bots: the level has its own map of ways");
        return;
    }
    if (starts.size() < 2) {
        LOGW("bots: %zu level starts, no map of ways", starts.size());
        return;
    }
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (const auto& s : starts)
        for (int k = 0; k < 2; k++) lo[k] = std::min(lo[k], s[k * 2]), hi[k] = std::max(hi[k], s[k * 2]);
    const uint32_t x0 = uint32_t(std::max(0, int(lo[0]) / 20 * 20 - 260)), z0 = uint32_t(std::max(0, int(lo[1]) / 20 * 20 - 260));
    const uint32_t w = uint32_t(std::max(100, int(hi[0]) + 260 - int(x0))), d = uint32_t(std::max(100, int(hi[1]) + 260 - int(z0)));
    const double t0 = Now();
    const uint32_t ground = R32(kGround), bits = Ok(ground, 0xA8) ? R32(ground + 0xA4) : 0;
    uint32_t map = Build(ctx, x0, z0, w, d);
    int joined = map ? Joined(map, starts) : 0;
    if (map && joined < int(starts.size()) && bits) {
        // the no-go bitmap cut the ways between the starts: again without it, and the bots may step anywhere
        W32(ground + 0xA4, 0);
        const uint32_t open = Build(ctx, x0, z0, w, d);
        W32(ground + 0xA4, bits);
        const int open_joined = open ? Joined(open, starts) : 0;
        if (open && open_joined > joined) {
            Call(ctx, R32(R32(map)), map, {1});
            map = open, joined = open_joined;
            g.open = true;
        } else if (open) {
            Call(ctx, R32(R32(open)), open, {1});
        }
    }
    if (!map) {
        LOGW("bots: no map of ways was made");
        return;
    }
    // a stand-in ways object with only our map in it, also over a level's own whose 'Mech map is empty: the game's
    // object keeps its own maps and frees them itself (the level's end puts 0 in [0x3B3880])
    const uint32_t db = kernel::CallGuest(ctx, kAlloc, {0xC0});
    if (!db) {
        Call(ctx, R32(R32(map)), map, {1});
        return;
    }
    std::memset(kernel::HostPtr(db), 0, 0xC0);
    W32(kPaths, db);
    g_standin = db;
    W32(db + 0xA4, map);
    W32(db + 0xB4, map);
    g_map = map;
    g.db = db;
    LOGI("bots: map of ways %u,%u %ux%u: %zu places, %d of %zu starts joined%s, %.0f ms", x0, z0, w, d, Nodes(map).size(), joined, starts.size(),
         g.open ? ", without the no-go bitmap" : "", (Now() - t0) * 1000);
}

// --- skill (the host)
//
// A 'Mech's own AI settings ("Mover AI" in the game's editor names) sit at +0x18C in the 'Mech, read by the campaign
// AI's aim (0x1A4340) and its may-fire check (0x1A4AA0):
//   +0x18C Base Accuracy: the chance in 100 that a shot goes where it is aimed; every other shot lands somewhere
//          within the Max Miss Radius of the target instead (and a missile's or shell's splash may still catch it)
//   +0x190 Per Shot Bonus: added to the chance for every shot in a row (the AI counts them at AI +0x18C, last at +0x190)
//   +0x194 Shot Bonus Timeout: seconds without a shot before the count starts again
//   +0x198 Max Miss Radius: how far off a missed shot may land
//   +0x19C Override Radius: within it every shot goes where it is aimed
//   +0x1A0 / +0x1A4 Engagement / Disengage Radius (the bots' sight, kSight), +0x1A8 Preferred Range
//   +0x1AC Fire Time: how long a burst of a quick weapon lasts (weapons that fire slower than twice a second ignore it)
//   +0x1B0 Fire Delay: the pause between bursts (a random share of it, plus the weapon's reload)
// The arena 'Mechs have 20 or 50 in 100, 2 more a shot for 10 s, a Max Miss Radius of 5 and an Override Radius of 20:
// a miss lands so near that it mostly hits a 'Mech all the same, so the accuracy alone hardly told the skills apart.
// The skill scales all of them from the 'Mech's own values, the miss radius most of all, and adds a reaction time: after a bot turns to a foe it has not fought in the last few seconds (one it picked, or
// one that shot it) it waits that long before its first shot.
//
// Easy, Normal, Hard, Expert: shares of the 'Mech's own values (react in seconds)
float kSkill[7][4] = {
    {0.6f, 1.0f, 1.8f, 3.0f},     // aim: Base Accuracy (20 becomes 12, 20, 36, 60)
    {0.5f, 0.75f, 1.6f, 3.5f},    // bonus: Per Shot Bonus
    {3.5f, 1.6f, 0.9f, 0.5f},     // miss: Max Miss Radius (5 units becomes 17.5, 8, 4.5, 2.5: at 5 a miss still hits)
    {0.5f, 1.0f, 2.0f, 5.0f},     // sure: Override Radius (20 units becomes 10, 20, 40, 100)
    {0.7f, 1.0f, 1.2f, 1.4f},     // burst: Fire Time
    {2.0f, 1.4f, 0.8f, 0.45f},    // pause: Fire Delay
    {1.2f, 0.8f, 0.4f, 0.1f},     // react: seconds before the first shot at a new foe
};
enum { kAimRow, kBonusRow, kMissRow, kSureRow, kBurstRow, kPauseRow, kReactRow };
constexpr double kFoughtWithin = 4;  // a foe fought this recently is no new foe

std::unordered_map<uint16_t, int> skill_of;  // by network word: each bot's skill
std::unordered_map<uint32_t, std::array<float, 10>> skill_base;  // by 'Mech id: its own settings +0x18C..+0x1B0
// what each bot did this match, for the log (SkillFrame)
struct Tally {
    double shots = 0, dealt = 0, taken = 0;
    float count = 0;          // the AI's shots in a row (AI +0x18C), as last seen
    uint32_t target = 0;      // the AI's target (AI +0x88), as last seen
    std::unordered_map<uint32_t, double> fought;  // foes' 'Mechs: last seen as its target
    int waits = 0;            // reaction waits
};
std::unordered_map<uint16_t, Tally> tally;
// Test only: XBE_BOTS_SKILLS gives the bots of one match skills of their own (digits, in the order the bots are made,
// "0123" repeats), so one match measures the levels against each other; XBE_BOTS_TUNE replaces the table (7 rows of
// 4 numbers, rows split by '/', numbers by ','). Neither is read when not set
void SkillsMade() {
    skill_of.clear();
    skill_base.clear();
    const char* each = std::getenv("XBE_BOTS_SKILLS");
    for (size_t i = 0; i < g.words.size(); i++)
        skill_of[g.words[i]] = each && *each ? std::clamp(each[i % std::strlen(each)] - '0', 0, 3) : std::clamp(g.o.skill, 0, 3);
    tally.clear();
    for (uint16_t w : g.words) tally[w];
    if (const char* tune = std::getenv("XBE_BOTS_TUNE"); tune && *tune) {
        std::string s(tune);
        for (int r = 0; r < 7 && !s.empty(); r++) {
            const size_t end = s.find('/');
            const std::string row = s.substr(0, end);
            float v[4];
            if (std::sscanf(row.c_str(), "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]) == 4) std::copy(v, v + 4, kSkill[r]);
            s = end == std::string::npos ? std::string() : s.substr(end + 1);
        }
        LOGI("bots: skill table from XBE_BOTS_TUNE");
    }
    if (each && *each) LOGI("bots: skills by bot from XBE_BOTS_SKILLS (%s)", each);
}
// Test only: XBE_BOTS_MECH puts every bot in this 'Mech (its template number), so a test compares skills, not 'Mechs
uint32_t TestMech(uint32_t mech) {
    const char* want = std::getenv("XBE_BOTS_MECH");
    return want && *want ? uint32_t(std::strtoul(want, nullptr, 10)) : mech;
}
int SkillOf(uint16_t word) {
    const auto it = skill_of.find(word);
    return it != skill_of.end() ? it->second : std::clamp(g.o.skill, 0, 3);
}
void ApplySkill(uint32_t mech, uint16_t word) {
    const uint32_t id = R32(mech + 0x28);
    auto [it, fresh] = skill_base.try_emplace(id);
    if (fresh) {
        for (uint32_t i = 0; i < 10; i++) it->second[i] = Float(mech + 0x18C + 4 * i);
        const auto& b = it->second;
        LOG_FIRST(64, "bots: 'Mech %u own AI: accuracy %.1f bonus %.2f timeout %.2f miss %.1f sure %.1f engage %.0f/%.0f range %.0f fire %.2f "
                      "delay %.2f", id, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9]);
    }
    const auto& b = it->second;
    const int s = SkillOf(word);
    kernel::G<float>(mech + 0x18C) = std::clamp(b[0] * kSkill[kAimRow][s], 0.0f, 100.0f);
    kernel::G<float>(mech + 0x190) = b[1] * kSkill[kBonusRow][s];
    kernel::G<float>(mech + 0x198) = b[3] * kSkill[kMissRow][s];
    kernel::G<float>(mech + 0x19C) = b[4] * kSkill[kSureRow][s];
    kernel::G<float>(mech + 0x1AC) = b[8] * kSkill[kBurstRow][s];
    kernel::G<float>(mech + 0x1B0) = b[9] * kSkill[kPauseRow][s];
}

// Each frame: the reaction time, and the tally the log reports (shots, the damage each bot dealt, by skill). A hit on
// an AI 'Mech goes through 0x1A45F0, which notes who shot it (AI +0xC8) and when (+0xD0, the game's clock); a 'Mech's
// health falling just then is put down to that one
int Health(uint32_t mech);
struct Hurt {
    int hp = -1;
};
std::unordered_map<uint32_t, Hurt> hurt;  // by 'Mech id: every 'Mech in the match
double skill_report = 0, unknown_damage = 0;
void SkillReport(const char* when) {
    double shots[4] = {}, dealt[4] = {}, taken[4] = {};
    int n[4] = {};
    for (const auto& [word, t] : tally) {
        const int s = SkillOf(word);
        shots[s] += t.shots, dealt[s] += t.dealt, taken[s] += t.taken, n[s]++;
        if (when[0] == 'a') LOGI("bots: skill: bot %04X skill %d shots %.0f dealt %.0f taken %.0f waits %d", word, s, t.shots, t.dealt, t.taken, t.waits);
    }
    std::string line;
    char b[160];
    for (int s = 0; s < 4; s++)
        if (n[s]) {
            std::snprintf(b, sizeof b, " | skill %d (%d): shots %.0f dealt %.0f taken %.0f", s, n[s], shots[s], dealt[s], taken[s]);
            line += b;
        }
    LOGI("bots: skill %s:%s | not known %.0f", when, line.c_str(), unknown_damage);
}
void SkillFrame(X86Context& ctx, const std::vector<uint32_t>& players) {
    const double now = Now();
    if (now >= skill_report) {
        if (skill_report > 0) SkillReport("so far");
        skill_report = now + 60;
    }
    std::unordered_map<uint32_t, uint16_t> word_of;  // 'Mech id -> network word
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        if (Ok(m, 0x8C8) && R32(m) == kMechVt) word_of[R32(m + 0x28)] = Word(p);
    }
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        if (!Ok(m, 0x8C8) || R32(m) != kMechVt) continue;
        const uint32_t id = R32(m + 0x28);
        Hurt& h = hurt[id];
        if (Down(m) || Spectator(m)) {
            h.hp = -1;
            continue;
        }
        const int hp = Health(m);
        const uint32_t ai = Call(ctx, R32(R32(m) + 0xA8), m, {});
        if (h.hp >= 0 && hp < h.hp) {
            const int lost = h.hp - hp;
            const uint32_t by = Ok(ai, 0x160) && now - kernel::G<float>(ai + 0xD0) < 0.3 ? R32(ai + 0xC8) : 0;
            const auto it = word_of.find(by);
            if (it != word_of.end() && by != id && tally.count(it->second)) tally[it->second].dealt += lost;
            else if (by != id) unknown_damage += lost;
            if (tally.count(Word(p))) tally[Word(p)].taken += lost;
        }
        h.hp = hp;

        const uint16_t word = Word(p);
        if (!skill_of.count(word) || (R32(m + 4) & 0x30000) || !Ok(ai, 0x160)) continue;  // not ours, or not handed to the AI yet
        Tally& t = tally[word];
        const float count = kernel::G<float>(ai + 0x18C);
        if (count > t.count) t.shots += count - t.count;
        else if (count < t.count && count > 0) t.shots += count;
        t.count = count;
        const uint32_t target = R32(ai + 0x88);
        const uint32_t foe = Ok(target, 0x2C) ? R32(target + 0x28) : 0;
        if (foe && foe != t.target) {
            const auto f = t.fought.find(foe);
            const float react = kSkill[kReactRow][SkillOf(word)];
            if ((f == t.fought.end() || now - f->second > kFoughtWithin) && react > 0) {
                // no shot until then: the may-fire check sees a pause not over and no burst going on
                kernel::G<float>(ai + 0xE4) = 0;
                kernel::G<float>(ai + 0xEC) = 0;
                kernel::G<float>(ai + 0xE8) = std::max(kernel::G<float>(ai + 0xE8), float(now) + react);
                t.waits++;
            }
        }
        t.target = foe;
        if (foe) t.fought[foe] = now;
    }
}
void SkillEnd() {
    if (!tally.empty()) SkillReport("at the end");
    tally.clear();
    hurt.clear();
    skill_report = 0, unknown_damage = 0;
}

// --- driving them (the host)

void FightSettings(uint32_t mech, int skill);  // how it moves in a fight (below)
void Drive(X86Context& ctx, uint32_t session, uint32_t mech, uint16_t word) {
    const uint32_t id = R32(mech + 0x28);
    if (!g.base.count(id)) g.base[id] = {Float(mech + 0x18C), Float(mech + 0x1AC), Float(mech + 0x1B0)};
    ApplySkill(mech, word);
    kernel::G<float>(mech + 0x1A0) = kSight;
    kernel::G<float>(mech + 0x1A4) = kSight;
    FightSettings(mech, g.o.skill);
    W32(mech + 4, R32(mech + 4) & ~0x30000u);
    Call(ctx, R32(R32(session + 4) + 8), session + 4, {mech, 0});  // this PC sends it from now on
    const uint32_t ai = Call(ctx, R32(R32(mech) + 0xA8), mech, {});
    if (Ok(ai, 0x120)) {
        kernel::G<uint8_t>(ai + 0x84) = 1;
        if (g.db) W32(ai + 0x11C, g.db);
    }
    LOG_FIRST(64, "bots: 'Mech %u driven (aim %.1f, burst %.2f, pause %.2f)", id, Float(mech + 0x18C), Float(mech + 0x1AC), Float(mech + 0x1B0));
}

// A bot that has got nowhere for a long time with nobody near (it wants someone it has no way to, behind a wall, or it
// paces a corner it finds no way out of) is put at the start place farthest from every 'Mech, as if it came back there
constexpr double kStuckFor = 40;
constexpr float kStuckWithin = 60, kNobodyWithin = 250;
constexpr uint32_t kPutAt = 0xF2E50;  // thiscall ('Mech; position)
void Unstick(X86Context& ctx, const std::vector<uint32_t>& players) {
    if (g.starts.empty()) return;
    const double now = Now();
    std::vector<std::array<float, 3>> mechs;
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        float q[3];
        if (Ok(m, 0x8C8) && !Down(m) && !Spectator(m) && Place(m, q)) mechs.push_back({q[0], q[1], q[2]});
    }
    for (uint32_t p : players) {
        const uint16_t word = Word(p);
        if (std::find(g.words.begin(), g.words.end(), word) == g.words.end()) continue;
        const uint32_t m = Call(ctx, kMechOf, p, {});
        float at[3];
        if (!Ok(m, 0x8C8) || Down(m) || Spectator(m) || (R32(m + 4) & 0x30000) || !Place(m, at)) {
            g.still.erase(word);
            continue;
        }
        auto it = g.still.find(word);
        if (it == g.still.end() || Apart(at, it->second.at) > kStuckWithin || now < it->second.since) {
            g.still[word] = {{at[0], at[1], at[2]}, now};
            continue;
        }
        if (now - it->second.since < kStuckFor) continue;
        it->second.since = now;
        bool near = false;
        for (const auto& q : mechs) near = near || (Apart(at, q.data()) > 1 && Apart(at, q.data()) < kNobodyWithin);
        if (near) continue;
        const std::array<float, 3>* best = nullptr;
        float far = 0;
        for (const auto& s : g.starts) {
            float nearest = 1e9f;
            for (const auto& q : mechs) nearest = std::min(nearest, Apart(s.data(), q.data()));
            if (nearest > far) far = nearest, best = &s;
        }
        if (!best || far < 80) continue;
        const uint32_t esp = ctx.esp;
        ctx.esp -= 0x20;
        const uint32_t to = ctx.esp;
        for (uint32_t i = 0; i < 3; i++) kernel::G<float>(to + 4 * i) = (*best)[i] + (i == 1 ? 1.0f : 0.0f);
        Call(ctx, kPutAt, m, {to});
        ctx.esp = esp;
        std::copy(best->begin(), best->end(), it->second.at);
        LOGI("bots: 'Mech %u got nowhere at (%.0f, %.0f) for %.0f s: put at (%.0f, %.0f)", R32(m + 0x28), at[0], at[2], kStuckFor, (*best)[0], (*best)[2]);
    }
}

// --- the watch (the host): a bot that makes no headway for more than 10 s while it has nobody to fight is named in the
// log once, with what its AI was after, and again when it gets going; the match's count and longest at its end
constexpr double kStallAfter = 10;
constexpr float kHeadway = 40, kFightWithin = 400;
constexpr uint32_t kSees = 0x124610;  // cdecl (entity, 'Mech, range, 0) -> it is in sight within the range
int Health(uint32_t mech) {
    const uint32_t d = R32(mech + 0x1E4);
    return Ok(d, 0xC) ? int(R32(d + 8)) : 0;
}
struct Watched {
    float at[3];
    double since = 0, hurt = -100;
    int hp = 0;
    bool stalled = false;
};
struct Watch {
    std::unordered_map<uint16_t, Watched> bots;
    double next = 0, report = 0;
    int stalls = 0;

    double longest = 0;
    int on_person = 0, on_bot = 0, person_foes = 0, bot_foes = 0;  // samples of what the bots were after, and who was there
} w;
void EndStall(uint16_t word, Watched& b, double now, const char* why) {
    if (!b.stalled) return;
    b.stalled = false;
    w.longest = std::max(w.longest, now - b.since);
    LOGI("bots: watch: bot %04X going again after %.0f s (%s)", word, now - b.since, why);
}
void Look(X86Context& ctx, const std::vector<uint32_t>& players) {
    const double now = Now();
    if (now < w.next) return;
    w.next = now + 0.5;
    if (now >= w.report) {  // the counts so far, once a minute (a match can end without its last frame here)
        if (w.report > 0)
            LOGI("bots: watch so far: %d stalls over 10 s, longest %.0f s; after a person %.0f%% of the time a person was a foe, a bot %.0f%%",
                 w.stalls, w.longest, w.person_foes ? 100.0 * w.on_person / w.person_foes : 0.0,
                 w.bot_foes ? 100.0 * w.on_bot / w.bot_foes : 0.0);
        w.report = now + 60;
    }
    struct Up {
        uint32_t mech;
        float at[3];
        bool bot;
    };
    std::vector<Up> up;
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        Up u{m, {}, std::find(g.words.begin(), g.words.end(), Word(p)) != g.words.end()};
        if (Ok(m, 0x8C8) && R32(m) == kMechVt && !Down(m) && !Spectator(m) && Place(m, u.at)) up.push_back(u);
    }
    for (uint32_t p : players) {
        const uint16_t word = Word(p);
        if (std::find(g.words.begin(), g.words.end(), word) == g.words.end()) continue;
        const uint32_t m = Call(ctx, kMechOf, p, {});
        float at[3];
        if (!Ok(m, 0x8C8) || R32(m) != kMechVt || Down(m) || Spectator(m) || !Place(m, at)) {
            if (auto it = w.bots.find(word); it != w.bots.end()) EndStall(word, it->second, now, "down"), w.bots.erase(it);
            continue;
        }
        auto [it, fresh] = w.bots.try_emplace(word);
        Watched& b = it->second;
        const int hp = Health(m);
        if (fresh) {
            std::copy(at, at + 3, b.at), b.since = now, b.hp = hp;
            continue;
        }
        if (hp < b.hp) b.hurt = now;
        b.hp = hp;
        {
            const uint32_t ai = Call(ctx, R32(R32(m) + 0xA8), m, {});
            const uint32_t target = Ok(ai, 0x160) ? R32(ai + 0x88) : 0;
            for (const Up& u : up)
                if (u.mech != m && R32(u.mech + 0x90) != R32(m + 0x90)) {
                    (u.bot ? w.bot_foes : w.person_foes) += 1;
                    if (u.mech == target) (u.bot ? w.on_bot : w.on_person) += 1;
                }
        }
        // fighting: hit in the last 3 s, or a foe in sight within 400 units and a burst begun in the last 4 s (AI +0xE4,
        // the game's clock as a float); standing and staring at a foe it does not shoot at is no fight
        const uint32_t brain = Call(ctx, R32(R32(m) + 0xA8), m, {});
        const bool firing = Ok(brain, 0x160) && now - kernel::G<float>(brain + 0xE4) < 4;
        bool fighting = now - b.hurt < 3;
        const uint32_t nation = R32(m + 0x90);
        float nearest = 1e9f;
        for (const Up& u : up) {
            if (u.mech == m || R32(u.mech + 0x90) == nation) continue;
            const float d = Apart(at, u.at);
            nearest = std::min(nearest, d);
            if (!fighting && firing && d < kFightWithin) {
                float range = kFightWithin;
                uint32_t bits;
                std::memcpy(&bits, &range, 4);
                fighting = (kernel::CallGuest(ctx, kSees, {u.mech, m, bits, 0}) & 0xFF) != 0;
            }
        }
        if (fighting || Apart(at, b.at) > kHeadway || now < b.since) {
            EndStall(word, b, now, fighting ? "fighting" : "moving");
            std::copy(at, at + 3, b.at), b.since = now;
            continue;
        }
        if (!b.stalled && now - b.since > kStallAfter) {
            b.stalled = true;
            w.stalls++;
            const uint32_t ai = Call(ctx, R32(R32(m) + 0xA8), m, {});
            const uint32_t target = Ok(ai, 0x160) ? R32(ai + 0x88) : 0;
            float tat[3] = {};
            const bool has = Ok(target, 0xA8) && Place(target, tat);
            LOGI("bots: watch: bot %04X ('Mech %u) stalled at (%.0f, %.0f), nearest foe %.0f, target %u at %.0f, ai mode %u place %08X",
                 word, R32(m + 0x28), at[0], at[2], nearest, has ? R32(target + 0x28) : 0, has ? Apart(at, tat) : -1.0f,
                 Ok(ai, 0x160) ? R32(ai + 0x100) : 0, Ok(ai, 0x160) ? R32(ai + 0x150) : 0);
        }
    }
}
void WatchEnd() {
    const double now = Now();
    for (auto& [word, b] : w.bots) EndStall(word, b, now, "match over");
    LOGI("bots: watch: %d stalls over 10 s, longest %.0f s; after a person %.0f%% of the time a person was a foe, a bot %.0f%%", w.stalls,
         w.longest, w.person_foes ? 100.0 * w.on_person / w.person_foes : 0.0, w.bot_foes ? 100.0 * w.on_bot / w.bot_foes : 0.0);

    w = {};
}

// --- choosing whom to fight (the host)
//
// The game's AI picks its target by a score (0x1A5CF0: a 'Mech 6, the one that hit it last +6, the one it has +3, one
// in sight +6, by range +4/+2/+1) over every foe within its engagement radius, whether there is a way to it or not. A
// bot that picked one it had no way to (a person in a start room behind a wall, one across a no-go cut) asked the
// map of ways for a route again and again, and paced or stood. So every half second each bot is given the foe it
// should have: one it sees within fighting range, or one its piece of the map leads to, the nearest first (a person
// as much as a bot), kept unless another is clearly nearer. It is handed to the game's own choice as the one that hit it
// last (AI +0xC8 and +0xCC, which only the target score reads), except for a few seconds after a real hit, so a bot
// still turns on whoever shoots it.
struct Nav {
    uint32_t map = 0;
    std::vector<Way> ways;
    std::vector<float> y;
    std::vector<std::vector<uint32_t>> links;  // by index
    std::unordered_map<uint32_t, uint32_t> index;
    std::unordered_map<int64_t, std::vector<uint32_t>> cells;  // 50-unit squares
    double built = -100;
};
Nav nav;
constexpr float kCell = 50, kNearWay = 250, kSeeWithin = 450;
int64_t Cell(float x, float z) { return int64_t(std::floor(x / kCell)) * 1000003 + int64_t(std::floor(z / kCell)); }
uint32_t Map() { return Ok(g.db, 0xB8) && Ok(R32(g.db + 0xA4), 0x3C) ? R32(g.db + 0xA4) : 0; }
void ReadNav(double now) {  // again every few seconds: Grinder+'s way help strikes steps off the map (TurnBack)
    const uint32_t map = Map();
    if (!map || (map == nav.map && now - nav.built < 3 && now >= nav.built)) return;
    nav = {};
    nav.map = map, nav.built = now;
    nav.ways = Nodes(map);
    for (uint32_t i = 0; i < nav.ways.size(); i++) {
        nav.index.emplace(nav.ways[i].node, i);
        nav.y.push_back(Float(nav.ways[i].node + 0x10));
        nav.cells[Cell(nav.ways[i].x, nav.ways[i].z)].push_back(i);
    }
    nav.links.resize(nav.ways.size());
    for (uint32_t i = 0; i < nav.ways.size(); i++) {
        const uint32_t n = nav.ways[i].node, l = R32(n + 0x18), stop = R32(n + 0x1C);
        if (!l || stop <= l || stop - l > 4 * 256 || !Ok(l, stop - l)) continue;
        for (uint32_t q = l; q < stop; q += 4)
            if (const auto it = nav.index.find(R32(q)); it != nav.index.end()) nav.links[i].push_back(it->second);
    }
}
int NearestWay(const float* at) {  // as the game's nearest place (0x2383E0): straight distance, within kNearWay
    int best = -1;
    float d = kNearWay * kNearWay;
    const int r = int(std::ceil(kNearWay / kCell));
    const int64_t cx = int64_t(std::floor(at[0] / kCell)), cz = int64_t(std::floor(at[2] / kCell));
    for (int64_t i = cx - r; i <= cx + r; i++)
        for (int64_t k = cz - r; k <= cz + r; k++) {
            const auto it = nav.cells.find(i * 1000003 + k);
            if (it == nav.cells.end()) continue;
            for (uint32_t n : it->second) {
                const float dx = nav.ways[n].x - at[0], dy = nav.y[n] - at[1], dz = nav.ways[n].z - at[2];
                const float e = dx * dx + dy * dy + dz * dz;
                if (e < d) d = e, best = int(n);
            }
        }
    return best;
}
std::vector<char> Reach(int from) {
    std::vector<char> seen(nav.ways.size(), 0);
    if (from < 0) return seen;
    std::vector<uint32_t> todo{uint32_t(from)};
    seen[size_t(from)] = 1;
    while (!todo.empty()) {
        const uint32_t n = todo.back();
        todo.pop_back();
        for (uint32_t m : nav.links[n])
            if (!seen[m]) seen[m] = 1, todo.push_back(m);
    }
    return seen;
}
bool Sees(X86Context& ctx, uint32_t foe, uint32_t mech, float range) {
    uint32_t bits;
    std::memcpy(&bits, &range, 4);
    return (kernel::CallGuest(ctx, kSees, {foe, mech, bits, 0}) & 0xFF) != 0;
}
struct Mind {
    uint32_t target = 0;      // the foe's 'Mech id
    double hurt = -100;       // last hit taken
    int hp = 0;
    std::unordered_map<uint32_t, double> shun;  // foes it found no way to, until then
    float at[3] = {};         // where it last made headway, and since when
    double since = -100;
    int stage = 0;            // what was tried since
    float wedge[3] = {};      // where it was last held up (stage 1 or more), what had been tried, how long, until when
    int wedge_stage = 0;      // that counts: a bot that paces off and back to the spot carries on from there
    double wedge_for = 0, wedge_until = -100;
};
std::unordered_map<uint16_t, Mind> minds;
double next_choice = 0;
struct Body {
    uint32_t mech, player;
    float at[3];
    bool bot;
    uint16_t word;
};
std::vector<Body> Bodies(X86Context& ctx, const std::vector<uint32_t>& players) {
    std::vector<Body> out;
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        Body b{m, p, {}, std::find(g.words.begin(), g.words.end(), Word(p)) != g.words.end(), Word(p)};
        if (Ok(m, 0x8C8) && R32(m) == kMechVt && !Down(m) && !Spectator(m) && Place(m, b.at)) out.push_back(b);
    }
    return out;
}
int hops = 0;  // steps over a wedge this match
struct Picks {
    int given = 0, taken = 0, person_seen = 0, person_ok = 0;
    double report = 0;
} picks;
// The map of ways is built on a 20-unit grid with a small sphere for a 'Mech, so it leads through gaps and up banks a
// big 'Mech cannot pass. A bot wedged on its way strikes the steps from the last place it reached towards the next one
// (and those beside them, ahead) off the map, for every bot, as Grinder+'s TurnBack does for its enemies: the next
// way asked for goes round, and the map learns the arena's tight spots as the match goes on
constexpr uint32_t kLeadsNot = 0x239650;  // thiscall (place; another): no longer leads there
int strikes = 0;
void Strike(X86Context& ctx, uint32_t ai, const Body& me) {
    if (R32(ai + 0x100) != 1) return;
    const uint32_t begin = R32(ai + 0x120), end = R32(ai + 0x124), at = R32(ai + 0x12C);
    if (!begin || at <= begin || at >= end || !Ok(at - 4, 8)) return;
    const uint32_t from = R32(at - 4), to = R32(at);
    if (!Ok(from, 0x34) || !Ok(to, 0x34)) return;
    const float dx = Float(to + 0xC) - Float(from + 0xC), dz = Float(to + 0x14) - Float(from + 0x14);
    std::vector<uint32_t> steps;
    if (const uint32_t l = R32(from + 0x18), stop = R32(from + 0x1C); l && stop > l && stop - l <= 4 * 256 && Ok(l, stop - l))
        for (uint32_t i = l; i < stop; i += 4) {
            const uint32_t n = R32(i);
            if (!Ok(n, 0x34)) continue;
            const float x = Float(n + 0xC) - Float(from + 0xC), z = Float(n + 0x14) - Float(from + 0x14);
            if (n == to || x * dx + z * dz > 0.6f * std::hypot(x, z) * std::hypot(dx, dz)) steps.push_back(n);
        }
    for (const uint32_t n : steps) Call(ctx, kLeadsNot, from, {n});
    nav.built = -100;  // read again
    strikes++;
    LOG_FIRST(100, "bots: bot %04X wedged at (%.0f, %.0f): %zu steps from (%.0f, %.0f) towards (%.0f, %.0f) struck off", me.word, me.at[0],
              me.at[2], steps.size(), Float(from + 0xC), Float(from + 0x14), Float(to + 0xC), Float(to + 0x14));
}

// A bot that makes no headway with nobody to fight: asks for its way again (3 s), then gives up on the foe it is after
// for a while and asks again (5 s), and at last (7 s) steps over to a place on the map of ways a little way on, one
// its piece of the map holds, towards its target if it has one (what wedges it is a gap or bank the map leads
// through that a big 'Mech cannot pass, or another 'Mech)
constexpr float kHeadwayMin = 40;  // as the watch (kHeadway)
void Headway(X86Context& ctx, const Body& me, uint32_t ai, Mind& mind, bool fighting, const std::vector<char>& reach, double now) {
    if (fighting || Apart(me.at, mind.at) > kHeadwayMin || now < mind.since) {
        if (!fighting && mind.stage >= 1 && now >= mind.since)
            std::copy(mind.at, mind.at + 3, mind.wedge), mind.wedge_stage = mind.stage, mind.wedge_for = now - mind.since,
                                                         mind.wedge_until = now + 30;
        std::copy(me.at, me.at + 3, mind.at), mind.since = now, mind.stage = 0;
        if (!fighting && now < mind.wedge_until && Apart(me.at, mind.wedge) < kHeadwayMin)  // back where it was held up
            mind.since = now - mind.wedge_for, mind.stage = mind.wedge_stage;
        return;
    }

    const double e = now - mind.since;
    if (e > 3 && mind.stage < 1) {
        mind.stage = 1;
        const uint32_t mode = R32(ai + 0x100);
        W32(ai + 0x100, 4);  // stands, and so asks for a way again (as Grinder+'s TurnBack)
        LOG_FIRST(200, "bots: bot %04X no headway at (%.0f, %.0f) for 3 s: asks its way again (mode was %u)", me.word, me.at[0], me.at[2], mode);
    } else if (e > 5 && mind.stage < 2) {
        mind.stage = 2;
        Strike(ctx, ai, me);
        if (mind.target) mind.shun[mind.target] = now + 25;
        W32(ai + 0x100, 4);
        LOG_FIRST(200, "bots: bot %04X no headway for 5 s: leaves 'Mech %u be for 25 s", me.word, mind.target);
    } else if (e > 7 && mind.stage < 3) {
        mind.stage = 3;
        float to[3] = {};
        bool has = false;
        float goal[3] = {me.at[0], me.at[1], me.at[2]};
        if (const uint32_t t = mind.target ? Find(mind.target) : 0; t) has = Place(t, goal) && Apart(goal, me.at) > 150;  // towards it, unless near and still no use
        int pick = -1;
        for (int pass = 0; pass < 2 && pick < 0; pass++) {  // a place near and level first, then any within 200 units
            float best = 1e30f;
            for (uint32_t i = 0; i < nav.ways.size(); i++) {
                if (pass == 0 && !reach.empty() && !reach[i]) continue;
                const float p[3] = {nav.ways[i].x, nav.y[i], nav.ways[i].z};
                const float d = Apart(p, me.at);
                if (d < 45 || d > (pass ? 200 : 110) || (pass == 0 && std::fabs(p[1] - me.at[1]) > 25)) continue;
                const float score = has ? Apart(p, goal) : -d;
                if (score < best) best = score, pick = int(i);
            }
        }
        if (pick < 0) {
            mind.since = now, mind.stage = 0;  // nothing near: try it all again
            return;
        }
        to[0] = nav.ways[size_t(pick)].x, to[1] = nav.y[size_t(pick)] + 1, to[2] = nav.ways[size_t(pick)].z;
        const uint32_t esp = ctx.esp;
        ctx.esp -= 0x20;
        const uint32_t at = ctx.esp;
        for (uint32_t i = 0; i < 3; i++) kernel::G<float>(at + 4 * i) = to[i];
        Call(ctx, kPutAt, me.mech, {at});
        ctx.esp = esp;
        W32(ai + 0x100, 4);
        std::copy(to, to + 3, mind.at), mind.since = now, mind.stage = 0;
        hops++;
        LOGI("bots: bot %04X wedged at (%.0f, %.0f) for 7 s: stepped to (%.0f, %.0f)", me.word, me.at[0], me.at[2], to[0], to[2]);
    }
}

int held = 0;  // half seconds a bot held its fire for a teammate
// In a team game a bot holds its fire while a teammate is close to the foe it is shooting at, or in the line between
// them (the splash of missiles and shells hurt and killed teammates, which counts against the bot and its side). The
// game asks 0x1A4AA0 whether a 'Mech may fire: the end of its pause (AI +0xE8) not yet come and its burst (from +0xE4
// for +0xEC) over, it may not
constexpr float kSplash = 35, kLineWidth = 18;
void HoldFire(uint32_t ai, const Body& me, const std::vector<Body>& up, double now) {
    const uint32_t target = R32(ai + 0x88);
    float t[3];
    if (!Ok(target, 0xA8) || !Place(target, t)) return;
    const uint32_t side = R32(me.mech + 0x90);
    const float dx = t[0] - me.at[0], dz = t[2] - me.at[2], len = std::hypot(dx, dz);
    bool hold = false;
    for (const Body& b : up) {
        if (b.mech == me.mech || b.mech == target || R32(b.mech + 0x90) != side) continue;
        if (Apart(b.at, t) < kSplash) hold = true;
        if (len > 1) {
            const float along = ((b.at[0] - me.at[0]) * dx + (b.at[2] - me.at[2]) * dz) / len;
            const float off = std::fabs((b.at[0] - me.at[0]) * dz - (b.at[2] - me.at[2]) * dx) / len;
            if (along > 10 && along < len && off < kLineWidth) hold = true;
        }
    }
    if (!hold) return;
    kernel::G<float>(ai + 0xE4) = 0;
    kernel::G<float>(ai + 0xEC) = 0;
    kernel::G<float>(ai + 0xE8) = float(now) + 0.6f;
    held++;
}

// --- own goals (the host): who hurt and killed whom, to see why bots kill themselves and their teammates
//
// The game's AI is told of each hit on its 'Mech (0x1A45F0): the attacker's 'Mech id goes in AI +0xC8 (the one before
// it to +0xCC) and the time in +0xD0. PickTargets writes +0xC8/+0xCC too, but never +0xD0, so a new +0xD0 means a real
// hit and +0xC8 is then its attacker. A 'Mech that dies has its killer's player number in +0x110 (0x111109; -1 for
// none), which 0xDDDC0 turns back into the player. For every hit a bot takes from itself or a teammate, and every
// death, the log says where the shooter was, what it was shooting at, with what, and whether it saw it
constexpr uint32_t kPlayerAt = 0xDDDC0;     // cdecl (player number, 0) -> the player
constexpr uint32_t kWeaponGroup = 0xCC630;  // thiscall (loadout, 'Mech +0xBC; fire class, +0x104) -> group, its weapon +0x9C
constexpr const char* kWeaponName[] = {"autocannon", "crossbow", "gauss", "javelin", "laser", "machine gun",
                                       "PPC",        "pulse laser", "warhammer", "lava gun"};
int WeaponOf(X86Context& ctx, uint32_t mech) {  // the weapon a 'Mech has chosen, -1 none
    if (!Ok(mech, 0x8C8) || R32(mech) != kMechVt) return -1;
    const uint32_t loadout = R32(mech + 0xBC), fire_class = R32(mech + 0x104);
    if (!Ok(loadout, 0xAC) || fire_class > 3) return -1;
    const uint32_t group = Call(ctx, kWeaponGroup, loadout, {fire_class});
    const int k = Ok(group, 0xB4) ? int(R32(group + 0x9C)) : -1;
    return k >= 0 && k < int(std::size(kWeaponName)) ? k : -1;
}
const char* WeaponName(int k) { return k >= 0 ? kWeaponName[k] : "none"; }
struct Blamed {
    uint32_t mech = 0;
    int hp = 0;
    float hit_at = 0;
    bool dead = false;
    double last_hit = -100;
    int last_kind = -1;   // 0 itself, 1 a teammate, 2 a foe
};
struct Fall {
    double t;
    float at[3];
    uint32_t id;
};
struct Blame {
    std::unordered_map<uint32_t, Blamed> by_player;
    std::vector<Fall> falls;      // deaths in the last few seconds
    int hits[3] = {}, hurt[3] = {}, kills[4] = {};  // by kind: itself, a teammate, a foe (kills: and none)
    int own_weapon[16] = {};      // hits and kills on itself or a teammate by the shooter's weapon (+1)
    int untold = 0, untold_hp = 0, small_hp = 0;  // hp a bot lost with no hit told to its AI (small: under 50 at a time, burning)
    int own_near = 0, own_blind = 0, own_line = 0, own_boom = 0, own_dead = 0;
    double report = 0;
} blame;
const char* Kinds(int k) { return k == 0 ? "itself" : k == 1 ? "teammate" : k == 2 ? "foe" : "none"; }
// what the shooter was doing: its target, how far, whether it saw it, its weapon, how far the victim was from the target
// and from the line to it, and whether the victim was close to a 'Mech that had just died (its blast)
std::string Shooter(X86Context& ctx, uint32_t shooter, uint32_t victim, bool own) {
    char buf[320];
    float s[3], v[3];
    if (!Ok(shooter, 0x8C8) || R32(shooter) != kMechVt || !Place(shooter, s)) return "shooter gone";
    const bool have_v = Ok(victim, 0xA8) && Place(victim, v);
    const int weapon = WeaponOf(ctx, shooter);
    const uint32_t ai = Down(shooter) ? 0 : Call(ctx, R32(R32(shooter) + 0xA8), shooter, {});
    const uint32_t target = Ok(ai, 0x160) ? R32(ai + 0x88) : 0;
    float t[3] = {};
    const bool have_t = Ok(target, 0xA8) && R32(target) == kMechVt && Place(target, t);
    const float st = have_t ? std::hypot(Apart(s, t), s[1] - t[1]) : -1;
    const bool sees = have_t && Sees(ctx, target, shooter, std::max(st + 50, 100.0f));
    const float firing = Ok(ai, 0x160) ? float(Now()) - kernel::G<float>(ai + 0xE4) : -1;
    float vt = -1, off = -1, along = -1, sv = have_v ? std::hypot(Apart(s, v), s[1] - v[1]) : -1;
    if (have_t && have_v) {
        vt = std::hypot(Apart(v, t), v[1] - t[1]);
        const float dx = t[0] - s[0], dz = t[2] - s[2], len = std::hypot(dx, dz);
        if (len > 1) along = ((v[0] - s[0]) * dx + (v[2] - s[2]) * dz) / len, off = std::fabs((v[0] - s[0]) * dz - (v[2] - s[2]) * dx) / len;
    }
    float boom = -1;
    double boom_age = -1;
    if (have_v)
        for (const Fall& f : blame.falls)
            if (Now() - f.t < 3 && (boom < 0 || Apart(f.at, v) < boom)) boom = Apart(f.at, v), boom_age = Now() - f.t;
    if (own) {
        blame.own_weapon[weapon + 1]++;
        if (have_t && st < 60) blame.own_near++;
        if (have_t && !sees) blame.own_blind++;
        if (vt >= 0 && vt < 40 && victim != shooter) blame.own_near++;
        if (off >= 0 && off < 20 && along > 0 && along < st && victim != shooter) blame.own_line++;
        if (boom >= 0 && boom < 60) blame.own_boom++;
        if (Down(shooter)) blame.own_dead++;
    }
    std::snprintf(buf, sizeof buf,
                  "shooter %u%s weapon %s, target %u at %.0f %s, last burst %.1f s ago; victim %.0f from shooter, %.0f from target, "
                  "%.0f along / %.0f off the line; nearest death %.0f away %.1f s ago",
                  R32(shooter + 0x28), Down(shooter) ? " (down)" : "", WeaponName(weapon), have_t ? R32(target + 0x28) : 0, st,
                  sees ? "seen" : "not seen", firing, sv, vt, along, off, boom, boom_age);
    return buf;
}
std::string BlastCounts();
void BlameReport(const char* when) {
    std::string w;
    for (int k = 0; k < 11; k++)
        if (blame.own_weapon[k]) w += std::string(" ") + WeaponName(k - 1) + " " + std::to_string(blame.own_weapon[k]);
    LOGI("bots: own goals %s: hits on bots by itself %d (%d hp), a teammate %d (%d hp), a foe %d (%d hp); kills of itself %d, a teammate %d, "
         "a foe %d, none %d; own goals: target within 60 or victim within 40 of it %d, not seen %d, in the line %d, near a death %d, "
         "shooter down %d; hp lost with no hit told %d times (%d hp, %d of it under 50 at a time); weapons:%s; %s",
         when, blame.hits[0], blame.hurt[0], blame.hits[1], blame.hurt[1], blame.hits[2], blame.hurt[2], blame.kills[0], blame.kills[1],
         blame.kills[2], blame.kills[3], blame.own_near, blame.own_blind, blame.own_line, blame.own_boom, blame.own_dead, blame.untold, blame.untold_hp, blame.small_hp, w.c_str(), BlastCounts().c_str());
}
void Blames(X86Context& ctx, const std::vector<uint32_t>& players) {
    const double now = Now();
    if (now >= blame.report) {
        if (blame.report > 0) BlameReport("so far");
        blame.report = now + 60;
    }
    blame.falls.erase(std::remove_if(blame.falls.begin(), blame.falls.end(), [&](const Fall& f) { return now - f.t > 3 || now < f.t; }),
                      blame.falls.end());
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        if (!Ok(m, 0x8C8) || R32(m) != kMechVt || Spectator(m)) continue;
        Blamed& b = blame.by_player[p];
        const bool bot = std::find(g.words.begin(), g.words.end(), Word(p)) != g.words.end();
        const uint32_t ai = bot && !(R32(m + 4) & 0x30000) ? Call(ctx, R32(R32(m) + 0xA8), m, {}) : 0;
        const int hp = Health(m);
        if (b.mech != m || (b.dead && !Down(m) && hp > 0)) {  // a new 'Mech (a respawn)
            b = {};
            b.mech = m, b.hp = hp;
            if (Ok(ai, 0x160)) b.hit_at = kernel::G<float>(ai + 0xD0);
            continue;
        }
        if (b.dead) continue;
        const uint32_t side = R32(m + 0x90);
        auto kind_of = [&](uint32_t other) { return other == m ? 0 : (Ok(other, 0x94) && R32(other + 0x90) == side) ? 1 : 2; };
        if (Ok(ai, 0x160) && kernel::G<float>(ai + 0xD0) != b.hit_at) {
            b.hit_at = kernel::G<float>(ai + 0xD0);
            const uint32_t by = Find(R32(ai + 0xC8));
            const int kind = by ? kind_of(by) : 2;
            const int lost = std::max(0, b.hp - hp);
            blame.hits[kind]++, blame.hurt[kind] += lost;
            b.last_hit = now, b.last_kind = kind;
            if (kind < 2)
                LOG_FIRST(400, "bots: own goal: bot %04X ('Mech %u) hit by %s, -%d hp to %d; %s", Word(p), R32(m + 0x28), Kinds(kind), lost, hp,
                          Shooter(ctx, by, m, true).c_str());
        } else if (bot && hp < b.hp) {  // hurt with no hit told: say what was near
            blame.untold++, blame.untold_hp += b.hp - hp;
            if (b.hp - hp < 50) blame.small_hp += b.hp - hp;
            float at[3], q[3], near_same = -1, near_other = -1;
            if (b.hp - hp >= 50 && Place(m, at))  // the big ones (burning takes 2 at a time)
                for (uint32_t o : players) {
                    const uint32_t om = o == p ? 0 : Call(ctx, kMechOf, o, {});
                    if (!Ok(om, 0x8C8) || R32(om) != kMechVt || Spectator(om) || !Place(om, q)) continue;
                    float& n = R32(om + 0x90) == side ? near_same : near_other;
                    if (n < 0 || Apart(at, q) < n) n = Apart(at, q);
                }
            if (b.hp - hp >= 50 || hp <= 0)
                LOG_FIRST(400, "bots: untold hurt: bot %04X -%d hp to %d, heat %u%%, nearest same side %.0f, other %.0f; %s", Word(p), b.hp - hp, hp, R32(m + 0x5A0), near_same,
                          near_other, Shooter(ctx, m, m, false).c_str());
        }
        b.hp = hp;
        if (hp > 0 && !Down(m)) continue;
        b.dead = true;
        const int32_t k = int32_t(R32(m + 0x110));
        const uint32_t kp = k >= 0 && k < 12 ? kernel::CallGuest(ctx, kPlayerAt, {uint32_t(k), 0}) : 0;
        const uint32_t km = Ok(kp, 0x198) ? Call(ctx, kMechOf, kp, {}) : 0;
        const int kind = !kp ? 3 : kp == p ? 0 : (g.teams && R32(kp + 0xD8) == R32(p + 0xD8)) ? 1 : 2;
        const bool killer_bot = kp && std::find(g.words.begin(), g.words.end(), Word(kp)) != g.words.end();
        blame.kills[kind]++;
        float at[3] = {};
        Place(m, at);
        LOGI("bots: death: %s %04X ('Mech %u) killed by %s %04X (%s, player %d), last hit %.1f s ago by %s; %s", bot ? "bot" : "person", Word(p),
             R32(m + 0x28), killer_bot ? "bot" : kp ? "person" : "nobody", kp ? Word(kp) : 0, Kinds(kind), k, now - b.last_hit,
             Kinds(b.last_kind), km ? Shooter(ctx, km, m, kind < 2).c_str() : "");
        blame.falls.push_back({now, {at[0], at[1], at[2]}, R32(m + 0x28)});
    }
}

// --- blasts (the host): a bot walks away from a 'Mech that has just gone down
//
// A 'Mech that is destroyed falls, and about 2.2 s later its reactor blows up and hurts every 'Mech within about 50
// units (1,000 to 3,000 hit points: enough to finish most). The game puts that damage down to whoever made the kill
// (the dead 'Mech's +0x110), so the bot that made the kill up close died by its own hand, and a teammate fighting
// beside it was its teammate kill: 10 of the 12 own goals in 8 test matches (docs/BOTS.md). So for 3 s after a
// 'Mech goes down, every bot within kBlastNear of it is sent to a place on its piece of the map of ways farther off,
// with the AI's own "go to a place" (mode 3: the place in +0x150, its position in +0x104, which the AI walks to; the
// AI's own choice puts it back now and then, so it is set again every frame), and is given back its own choice (mode
// 4, which asks the way again) once the blast is past
constexpr double kBlastAfter = 3.0;     // the blast comes about 2.2 s after the 'Mech goes down
constexpr float kBlastNear = 75;        // bots this close walk away
constexpr float kBlastClear = 95;       // to a place at least this far from the wreck (the blast reaches about 50)
constexpr float kBlastTurn = 90;        // a place behind it counts as this much farther
// Heat: each shot adds to a 'Mech's heat (+0x59C, up to 1.2 times its most, +0x594); past 75% of its most (+0x5A0, the
// percent) the 'Mech's setter (0xFABD0) gives it a rate of damage (+0x1C8) and it burns, a few hit points at a time,
// which is put down to itself (one bot in the test matches burnt itself out firing its Gauss rifle). So a bot holds its
// fire while its heat is at kHotAt percent or more, until it has cooled; the game's own AI does not look at the heat
constexpr uint32_t kHotAt = 70;
struct Wreck {
    float at[3];
    double t;
};
struct Dodging {
    uint32_t mech = 0, node = 0;
    double until = -100;
    float to[3] = {};
    float wreck[3] = {};
    double wreck_t = 0;
    bool told = false, clear = false;
};
struct Blasts {
    std::unordered_map<uint32_t, bool> down;  // by 'Mech: down when last seen
    std::vector<Wreck> wrecks;
    std::unordered_map<uint16_t, Dodging> dodging;  // by bot
    int dodges = 0, clear = 0, close_at_blast = 0, hot = 0;  // hot: frames a bot held its fire for its heat
} blasts;
std::string BlastCounts() {
    char buf[160];
    std::snprintf(buf, sizeof buf, "walks from a wreck %d (%d still within 60 at the blast), frames held for heat %d", blasts.dodges,
                  blasts.close_at_blast, blasts.hot);
    return buf;
}
// a place the bot's piece of the map reaches, at least `clear` from `from`, as near the bot as can be and never towards
// `from` (the walk there must not pass nearer it than the bot is now), and one it need not turn far for: a 'Mech that
// has just shot at `from` faces it, and turning its legs right round takes about a second (its legs' heading: frame
// +0x74, degrees, as atan2(dx, dz)); -1 for none
int AwayPlace(uint32_t m, const float* at, const float* from, float clear) {
    const uint32_t frame = R32(m + 0xA0);
    const float legs = Ok(frame, 0x78) ? Float(frame + 0x74) * 0.017453293f : 0;
    const std::vector<char> reach = Reach(NearestWay(at));
    int pick = -1;
    float best = 1e30f;
    const float wx = at[0] - from[0], wz = at[2] - from[2], len = std::hypot(wx, wz);
    for (uint32_t i = 0; i < nav.ways.size(); i++) {
        if (!reach.empty() && !reach[i]) continue;
        const float p[3] = {nav.ways[i].x, nav.y[i], nav.ways[i].z};
        const float from_it = Apart(p, from), from_me = Apart(p, at);
        if (from_it < clear || from_me > 220 || from_me < 1 || std::fabs(p[1] - at[1]) > 40) continue;
        if (len > 1 && ((p[0] - at[0]) * wx + (p[2] - at[2]) * wz) / (len * from_me) < 0.17f) continue;
        const float turn = std::fabs(std::remainder(std::atan2(p[0] - at[0], p[2] - at[2]) - legs, 6.2831853f));  // 0 to pi
        const float score = from_me + kBlastTurn * turn / 3.1415927f;
        if (score < best) best = score, pick = int(i);
    }
    return pick;
}
void Dodge(X86Context& ctx, const std::vector<uint32_t>& players) {
    const double now = Now();
    blasts.wrecks.erase(std::remove_if(blasts.wrecks.begin(), blasts.wrecks.end(), [&](const Wreck& w) { return now - w.t > kBlastAfter || now < w.t; }),
                        blasts.wrecks.end());
    std::vector<std::pair<uint16_t, uint32_t>> bots;
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        if (!Ok(m, 0x8C8) || R32(m) != kMechVt || Spectator(m)) continue;
        const bool down = Down(m) || Health(m) <= 0;
        auto [it, fresh] = blasts.down.try_emplace(m, down);
        if (!fresh && down && !it->second) {
            Wreck w{{}, now};
            if (Place(m, w.at)) blasts.wrecks.push_back(w);
        }
        it->second = down;
        if (!down && std::find(g.words.begin(), g.words.end(), Word(p)) != g.words.end() && !(R32(m + 4) & 0x30000)) bots.push_back({Word(p), m});
    }
    for (const auto& [word, m] : bots) {
        const uint32_t ai = Call(ctx, R32(R32(m) + 0xA8), m, {});
        if (!Ok(ai, 0x160)) continue;
        float at[3];
        if (!Place(m, at)) continue;
        if (R32(m + 0x5A0) >= kHotAt) {  // too hot to fire (as HoldFire: the burst over, the pause not ended)
            kernel::G<float>(ai + 0xE4) = 0;
            kernel::G<float>(ai + 0xEC) = 0;
            kernel::G<float>(ai + 0xE8) = std::max(kernel::G<float>(ai + 0xE8), float(now) + 0.3f);
            blasts.hot++;
        }
        Dodging& d = blasts.dodging[word];
        if (d.mech != m) d = {}, d.mech = m;
        if (now < d.until) {
            if (!d.told && now - d.wreck_t > 2.3) {
                d.told = true;
                blasts.close_at_blast += Apart(at, d.wreck) < 60;
                LOG_FIRST(300, "bots: blast: bot %04X %.0f from the wreck at the blast", word, Apart(at, d.wreck));
            }
            if (!d.clear && Apart(at, d.wreck) > kBlastClear) d.clear = true, blasts.clear++;  // it stays there until the blast
            for (uint32_t i = 0; i < 3; i++) kernel::G<float>(ai + 0x104 + 4 * i) = d.to[i];
            W32(ai + 0x150, d.node), W32(ai + 0x100, 3);
            continue;
        }
        if (d.until > -100) {  // the blast is past
            d.until = -100;
            W32(ai + 0x100, 4);
        }
        const Wreck* near = nullptr;
        for (const Wreck& w : blasts.wrecks)
            if (Apart(at, w.at) < kBlastNear && (!near || Apart(at, w.at) < Apart(at, near->at))) near = &w;
        if (!near || nav.ways.empty()) continue;
        const int pick = AwayPlace(m, at, near->at, kBlastClear + 15);
        if (pick < 0) continue;
        d.node = nav.ways[size_t(pick)].node;
        d.to[0] = nav.ways[size_t(pick)].x, d.to[1] = nav.y[size_t(pick)], d.to[2] = nav.ways[size_t(pick)].z;
        std::copy(near->at, near->at + 3, d.wreck);
        d.until = near->t + kBlastAfter, d.wreck_t = near->t, d.told = false, d.clear = false;
        blasts.dodges++;
        for (uint32_t i = 0; i < 3; i++) kernel::G<float>(ai + 0x104 + 4 * i) = d.to[i];
        W32(ai + 0x150, d.node), W32(ai + 0x100, 3);
        LOG_FIRST(300, "bots: blast: bot %04X %.0f from a wreck %.1f s old walks to (%.0f, %.0f), %.0f from it", word, Apart(at, near->at),
                  now - near->t, d.to[0], d.to[2], Apart(d.to, near->at));
    }
}

// --- moving in a fight (the host)
//
// The campaign AI already fights with its feet. Its attack behaviour (0x1B64A0, the "Mech Attack" think) picks one of
// six actions each time it thinks, and keeps the last in AI +0x1B4:
//   0 close in: the foe is out of sight or out of its preferred range ('Mech +0x1A8, or its weapon's range when 0)
//   1 evade: it stands in the foe's line of fire (0x1247D0: within the 'Mech's evasion arc, +0x7A0 degrees, of where the
//     foe aims): it runs sideways (0x125DC0 picks a place 32 to 65 units off), changing sides now and then (+0x1A9)
//   2 back off: the foe is nearer than a third of the preferred range; at most once in 7 s (+0xB0)
//   3 stand and shoot: in range, not too near and out of the foe's line of fire (or a 'Mech that slows to fire)
//   4 follow its way to a foe it does not see
// and while it closes in or evades, it may use its jump jets: to dodge a hit of at least +0x57C damage (+0x574 percent,
// tested twice a second, +0x578 s apart) or to jump over its foe (+0x580 percent, once a second, +0x584 s apart), when
// the jets are charged (+0x510 above 1). The 'Mechs' own data sets all of these: the evasion arc is 50 to 180 degrees,
// the jump chances 15 and 5 percent for a 'Mech with jets and 0 for the others.
//
// In a match a foe is rarely aiming at a bot (it fights others), so the bot stood and shot (action 3, standing 86% of
// the time it took it), and its preferred range, set for the campaign, took it close. From Normal up a bot gets the
// evasion arc of 180 degrees (it always counts as being aimed at, so it keeps moving sideways while it shoots, which
// takes it round its foe), runs while it does, and keeps a share of its weapon's range (FightRange); from Hard up a
// 'Mech with jets dodges and jumps more often. Easy keeps its 'Mech's own settings. Nothing new steers it: the game's
// own actions do, and a bot hands back nothing, as nothing was taken (what the AI does next is still its own choice).
// Much of what still looks like standing is a 'Mech turning its legs: it walks only forwards, so going sideways or
// back means turning first.
constexpr float kFightArc[4] = {0, 180, 180, 180};          // the evasion arc at least this (0: the 'Mech's own)
constexpr float kJetDodge[4] = {1.0f, 1.0f, 2.0f, 3.0f};    // jump jet dodge chance, times the 'Mech's own
constexpr float kJetDodgeHit[4] = {1.0f, 1.0f, 0.5f, 0.35f};  // the least damage it dodges, times its own
constexpr float kJetOver[4] = {1.0f, 1.0f, 2.0f, 3.0f};     // jump over a foe, times its own
constexpr float kJetWait[4] = {1.0f, 1.0f, 0.7f, 0.5f};     // the wait between jumps, times its own
constexpr float kRangeShare[4] = {0, 0.55f, 0.6f, 0.6f};    // preferred range at least this share of its weapon's (0: own)
constexpr float kRangeMost = 320;                            // but no farther
struct FightBase {
    float arc, dodge, dodge_wait, dodge_hit, over, over_wait, range;
    uint8_t only_shot, walk;
};
std::unordered_map<uint32_t, FightBase> fight_base;  // by 'Mech id, as Match::base
void FightSettings(uint32_t mech, int skill) {
    const uint32_t id = R32(mech + 0x28);
    if (!fight_base.count(id))
        fight_base[id] = {Float(mech + 0x7A0), Float(mech + 0x574), Float(mech + 0x578), Float(mech + 0x57C), Float(mech + 0x580),
                          Float(mech + 0x584), Float(mech + 0x1A8), kernel::G<uint8_t>(mech + 0x7A4), kernel::G<uint8_t>(mech + 0x7A5)};
    const FightBase& b = fight_base[id];
    const int s = std::clamp(skill, 0, 3);
    kernel::G<float>(mech + 0x7A0) = std::max(b.arc, kFightArc[s]);
    kernel::G<uint8_t>(mech + 0x7A4) = s ? 0 : b.only_shot;  // evades whether shot or not
    kernel::G<uint8_t>(mech + 0x7A5) = s ? 0 : b.walk;       // and runs
    kernel::G<float>(mech + 0x574) = std::min(100.0f, b.dodge * kJetDodge[s]);
    kernel::G<float>(mech + 0x57C) = b.dodge_hit * kJetDodgeHit[s];
    kernel::G<float>(mech + 0x578) = b.dodge_wait * kJetWait[s];
    kernel::G<float>(mech + 0x580) = std::min(100.0f, b.over * kJetOver[s]);
    kernel::G<float>(mech + 0x584) = b.over_wait * kJetWait[s];
}

// what the bots do while a foe is in sight (within kSeeWithin), sampled every half second: standing still (under kStill
// units in the half second), the action the AI took, how near the foe was, and the HP lost per minute; in the log once
// a minute and at the match's end ("bots: fight")
constexpr float kStill = 4;
struct Fighter {
    float at[3];
    int hp = 0;
    bool fresh = true;
    float dodge = 0, over = 0;  // when it last jumped to dodge or over a foe (AI +0x1DC, +0x1E4)
};
struct FightCount {
    std::unordered_map<uint16_t, Fighter> bots;
    int seen = 0, still = 0, acts[8] = {}, still_acts[8] = {}, near = 0, jumps = 0, armed = 0;
    double range = 0, hp_lost = 0, secs = 0, report = 0, reach = 0, wanted = 0;
} fc;
void FightReport(const char* when) {
    LOGI("bots: fight%s: foe in sight %.0f%% of %.0f bot-s, standing %.0f%% of it; actions close/evade/back/stand/way %d/%d/%d/%d/%d "
         "(standing %d/%d/%d/%d/%d); foe within 60 units %.0f%%, mean %.0f; HP lost %.0f per bot-minute; %d jumps; weapon range %.0f, "
         "preferred %.0f",
         when, fc.secs > 0 ? 50.0 * fc.seen / fc.secs : 0.0, fc.secs, fc.seen ? 100.0 * fc.still / fc.seen : 0.0, fc.acts[0], fc.acts[1],
         fc.acts[2], fc.acts[3], fc.acts[4], fc.still_acts[0], fc.still_acts[1], fc.still_acts[2], fc.still_acts[3], fc.still_acts[4],
         fc.seen ? 100.0 * fc.near / fc.seen : 0.0, fc.seen ? fc.range / fc.seen : 0.0, fc.secs > 0 ? fc.hp_lost * 60 / fc.secs : 0.0,
         fc.jumps, fc.armed ? fc.reach / fc.armed : 0.0, fc.armed ? fc.wanted / fc.armed : 0.0);
}
// the range of the weapon a 'Mech has in hand (its weapon +0x10, the weapon's settings: +0xF8), 0 if none
float WeaponRange(uint32_t mech) {
    const uint32_t arms = R32(mech + 0xBC), w = Ok(arms, 0x9C) ? R32(arms + 0x98) : 0, data = Ok(w, 0x14) ? R32(w + 0x10) : 0;
    return Ok(data, 0xFC) ? Float(data + 0xF8) : 0;
}
// how near a bot wants to be: its 'Mech's own preferred range (+0x1A8) is set for the campaign, where most foes are
// tanks and turrets, and is 90 units for some 'Mechs whose weapons reach 400: they walked into their foes' faces. From
// Normal up a bot keeps at least a share of the range of the weapon it has in hand (picked up weapons change it)
void FightRange(uint32_t mech, int skill) {
    const auto b = fight_base.find(R32(mech + 0x28));
    const int s = std::clamp(skill, 0, 3);
    const float reach = WeaponRange(mech);
    if (b == fight_base.end() || !kRangeShare[s] || reach <= 0) return;
    const float want = std::max(b->second.range, std::min(kRangeMost, reach * kRangeShare[s]));
    kernel::G<float>(mech + 0x1A8) = want;
}
bool Sees(X86Context& ctx, uint32_t foe, uint32_t mech, float range);
void FightLook(X86Context& ctx, const Body& me, uint32_t ai, const std::vector<Body>& up, double now) {
    if (now >= fc.report) {
        if (fc.report > 0) FightReport(" so far");
        fc.report = now + 60;
    }
    FightRange(me.mech, g.o.skill);
    if (const float reach = WeaponRange(me.mech); reach > 0) fc.armed++, fc.reach += reach, fc.wanted += Float(me.mech + 0x1A8);
    Fighter& f = fc.bots[me.word];
    const int hp = Health(me.mech);
    const bool fresh = f.fresh || hp > f.hp;  // first seen, or back after a kill
    const float moved = fresh ? 0 : std::hypot(Apart(me.at, f.at), me.at[1] - f.at[1]);
    if (!fresh) fc.hp_lost += f.hp - hp, fc.secs += 0.5;
    std::copy(me.at, me.at + 3, f.at), f.hp = hp, f.fresh = false;
    const float dodge = kernel::G<float>(ai + 0x1DC), over = kernel::G<float>(ai + 0x1E4);
    if (!fresh) fc.jumps += (dodge != f.dodge) + (over != f.over);
    f.dodge = dodge, f.over = over;
    if (fresh) return;
    const uint32_t nation = R32(me.mech + 0x90);
    float nearest = 1e9f;
    for (const Body& foe : up) {
        if (foe.mech == me.mech || R32(foe.mech + 0x90) == nation) continue;
        const float d = std::hypot(Apart(me.at, foe.at), me.at[1] - foe.at[1]);
        if (d < kSeeWithin && d < nearest && Sees(ctx, foe.mech, me.mech, kSeeWithin)) nearest = d;
    }
    if (nearest > kSeeWithin) return;
    const uint32_t act = std::min<uint32_t>(R32(ai + 0x1B4), 7);
    fc.seen++, fc.acts[act]++, fc.range += nearest, fc.near += nearest < 60;
    if (moved < kStill) fc.still++, fc.still_acts[act]++;
}

void PickTargets(X86Context& ctx, const std::vector<uint32_t>& players) {
    const double now = Now();
    if (now < next_choice) return;
    next_choice = now + 0.5;
    if (now >= picks.report) {
        if (picks.report > 0)
            LOGI("bots: the game's AI took the foe given %d of %d times; a person was in reach or sight %d of %d times; %d steps over a "
                 "wedge, %d ways struck off, %d holds for a teammate",
                 picks.taken, picks.given, picks.person_ok, picks.person_seen, hops, strikes, held);
        picks.report = now + 60;
    }

    ReadNav(now);
    const std::vector<Body> up = Bodies(ctx, players);
    for (const Body& me : up) {
        if (!me.bot || (R32(me.mech + 4) & 0x30000)) continue;  // not ours, or not handed to the AI yet
        const uint32_t ai = Call(ctx, R32(R32(me.mech) + 0xA8), me.mech, {});
        if (!Ok(ai, 0x160)) continue;
        Mind& mind = minds[me.word];
        const int hp = Health(me.mech);
        if (hp < mind.hp) mind.hurt = now;
        mind.hp = hp;
        const std::vector<char> reach = nav.ways.empty() ? std::vector<char>() : Reach(NearestWay(me.at));
        const uint32_t nation = R32(me.mech + 0x90);
        const bool firing = now - kernel::G<float>(ai + 0xE4) < 4;
        bool anyone = now - mind.hurt < 3;
        uint32_t best = 0, kept = 0;
        float best_score = 1e30f, kept_score = 1e30f;
        for (const Body& foe : up) {
            if (foe.mech == me.mech || R32(foe.mech + 0x90) == nation) continue;
            const uint32_t id = R32(foe.mech + 0x28);
            const float d = std::hypot(Apart(me.at, foe.at), me.at[1] - foe.at[1]);
            const bool sees = d < kSeeWithin && Sees(ctx, foe.mech, me.mech, kSeeWithin);
            bool way = reach.empty();
            if (!way) {
                const int n = NearestWay(foe.at);
                way = n >= 0 && reach[size_t(n)];
            }
            if (const auto s = mind.shun.find(id); s != mind.shun.end() && now < s->second && !(sees && firing)) continue;  // seen but not shot at: no use either
            if (sees && firing && d < kFightWithin) anyone = true;
            if (!foe.bot) picks.person_seen++, picks.person_ok += sees || way;
            if (!sees && !way) continue;
            const float score = d * (sees ? 0.6f : 1.0f);
            if (score < best_score) best_score = score, best = id;
            if (id == mind.target) kept = id, kept_score = score;
        }
        if (kept && kept_score < best_score * 1.4f + 60) best = kept;
        if (best != mind.target) LOG_FIRST(200, "bots: bot %04X goes after 'Mech %u", me.word, best);
        mind.target = best;
        if (best) {  // how often the game's choice is the one given (the log's count, once a minute)
            const uint32_t t = R32(ai + 0x88);
            picks.given++;
            if (Ok(t, 0x2C) && R32(t + 0x28) == best) picks.taken++;
        }
        if (now - mind.hurt > 4) W32(ai + 0xC8, best), W32(ai + 0xCC, best);  // 0: no foe it can reach or see, none favoured
        if (g.teams) HoldFire(ai, me, up, now);
        FightLook(ctx, me, ai, up, now);
        Headway(ctx, me, ai, mind, anyone, reach, now);
    }
}

void Forget() {
    minds.clear();
    fc = {};
    fight_base.clear();
    nav = {};
    next_choice = 0;
    hops = 0;
    strikes = 0;
    picks = {};
    held = 0;
    blame = {};
    blasts = {};
    MoveForget();
    PickupsForget();
    SetRetreatGoal(PickupRetreatGoal);  // a hurt bot breaking off goes to a repair when there is one
}

void Frame(X86Context& ctx) {
    if (!g.active) return;
    const uint32_t session = Session();
    const std::vector<uint32_t> players = session && Db() ? Players() : std::vector<uint32_t>();
    if (players.empty()) {  // the level is over
        g.active = false;
        if (g.host) {
            BlameReport("at the end");
            LOGI("bots: blasts: %d walks away from a wreck, %d clear in time, %d still within 60 at the blast; %d frames held for heat",
                 blasts.dodges, blasts.clear, blasts.close_at_blast, blasts.hot);
            SkillEnd(), PickupsEnd(), WatchEnd(), MoveEnd(), FightReport(""), LOGI("bots: %d steps over a wedge, %d ways struck off, %d holds for a teammate", hops, strikes, held);
        }
        LOGI("bots: the match is over");
        return;
    }
    if (!g.host) return;
    const uint32_t regs[] = {ctx.eax, ctx.ecx, ctx.edx};
    bool ready = true;
    for (uint32_t p : players) ready = ready && Call(ctx, kMechOf, p, {});
    if (!g.ways && ready) Ways(ctx);
    if (g.ways)
        for (uint32_t p : players) {
            if (std::find(g.words.begin(), g.words.end(), Word(p)) == g.words.end()) continue;
            const uint32_t mech = Call(ctx, kMechOf, p, {});
            if (!Ok(mech, 0x8C8) || R32(mech) != kMechVt || !(R32(mech + 4) & 0x30000) || Down(mech) || Spectator(mech)) continue;
            Drive(ctx, session, mech, Word(p));
        }
    if (g.ways && ++g.frames % 64 == 0) Unstick(ctx, players);
    if (g.ways) SkillFrame(ctx, players);
    if (g.ways) PickTargets(ctx, players);
    if (g.ways) PickupsFrame(ctx, players);  // pick-ups (bots_pickups.cpp)
    if (g.ways) MoveFrame(ctx, players);  // errands and retreats (bots_move.cpp), after the targets and the unstick help
    if (g.ways) Look(ctx, players);
    if (g.ways) Dodge(ctx, players);
    if (g.ways) Blames(ctx, players);
    ctx.eax = regs[0], ctx.ecx = regs[1], ctx.edx = regs[2];
}

}  // namespace

bool Active() { return g.active; }
int Skill() { return g.o.skill; }
// every place on the piece of the map of ways `from` is on, for bots_move.cpp
std::vector<WayPlace> WaysReached(const float from[3]) {
    std::vector<WayPlace> out;
    if (!g.active || !g.host) return out;
    ReadNav(Now());
    if (nav.ways.empty()) return out;
    const std::vector<char> seen = Reach(NearestWay(from));
    for (uint32_t i = 0; i < nav.ways.size(); i++)
        if (seen[i]) out.push_back({nav.ways[i].node, {nav.ways[i].x, nav.y[i], nav.ways[i].z}});
    return out;
}
bool Drives(uint32_t obj) {
    return g.active && g.host && Ok(obj, 0x2C) && R32(obj) == kMechVt && g.base.count(R32(obj + 0x28)) != 0;
}

}  // namespace mechassault::bots

namespace mechassault {
// each frame, before the game's update (MechAssaultWholeMs, src/game/frame_clock.cpp)
void BotsFrame(X86Context& ctx) {
    if (Rev1()) bots::Frame(ctx);
}
}  // namespace mechassault

using namespace mechassault::bots;

// the session's players are made at the level's start (0x1CE0FD, after 0x1C5980): the bots after them
void MechAssaultBotsMake(X86Context& ctx, uint8_t*) {
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;  // the game's calls made here leave them as they were
    Make(ctx);
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
}

// a System Link game's settings are announced (0x1CC8F9: "user2" pushed at [esp], 0 there unless the game came from
// Xbox Live matchmaking; ebx the settings, the game type at +0)
void MechAssaultBotsAnnounce(X86Context& ctx, uint8_t*) {
    if (!mechassault::Rev1() || !ctx.ebx || kernel::R32(ctx.esp) != 0 || !TypeHasBots(kernel::R32(ctx.ebx))) return;
    const uint32_t v = Chosen().Pack();
    if (!v) return;
    kernel::W32(ctx.esp, v);
    LOGI("bots: hosting with %d bots (%08X)", Chosen().count, v);
}

// Staging's launch counts the sides people are on (eax), and refuses a team game with one: the bots take the other
void MechAssaultBotsSides(X86Context& ctx, uint8_t*) {
    const uint32_t session = Session();
    if (!mechassault::Rev1() || !session || ctx.eax >= 2) return;
    const uint32_t type = kernel::R32(session + 0x354);
    if (!TeamType(type)) return;
    Options o;  // as the bots will be made (Make): the host's choice on one console, the game's announced one over LAN
    if (R32(session + 0x35C) == 2) {
        o = Chosen();
    } else {
        const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
        const uint32_t game = kernel::CallGuest(ctx, kGameInfo, {kGameKey});
        if (game) Options::Unpack(Call(ctx, kIntSetting, game, {kUser2}), o);
        ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx;
    }

    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    const int people = int(Call(ctx, kCountPlayers, session, {}));
    ctx.ecx = ecx, ctx.edx = edx;
    if (o.count > 0 && people < kMostPlayers) ctx.eax = 2;
    else ctx.eax = eax;
}

// A player's name for the game's messages (0x1CCD80, thiscall (session; network word) -> wide text) comes from the
// session's list of people only, so a bot's is empty: "%s destroyed %s." (0x1D0A7F) read " destroyed ." when a bot
// destroyed another and "destroyed <name>." when a bot destroyed a person. At its return (0x1CCDCA, the word at
// [esp+4], eax the name) an empty name for a bot's word becomes the bot's own. The bots are made alike on every PC, so
// every PC finds the same names.
void MechAssaultBotsName(X86Context& ctx, uint8_t*) {
    if (!g.active || !ctx.eax || kernel::R16(ctx.eax) != 0) return;
    const uint16_t word = kernel::R16(ctx.esp + 4);
    const auto it = std::find(g.words.begin(), g.words.end(), word);
    if (it == g.words.end()) return;
    const size_t i = size_t(it - g.words.begin());
    if (i >= g.names.size()) return;
    static uint32_t buf = 0;  // one name at a time: each caller copies it before asking again
    if (!buf && !(buf = mem::AllocSystem(128))) return;
    const std::string& n = g.names[i];
    const size_t len = std::min<size_t>(n.size(), 31);
    for (size_t k = 0; k < len; k++) kernel::W16(buf + 2 * uint32_t(k), uint16_t(uint8_t(n[k])));
    kernel::W16(buf + 2 * uint32_t(len), 0);
    ctx.eax = buf;
}

// an AI 'Mech's step asks the no-go bitmap (0x1A19BC): in an arena whose map was made without it, a bot steps anywhere
// A bot on an errand (bots_move.cpp) gets "no good" from the attack behaviour's check: it keeps walking its path (the
// check then falls through to "test esi, eax", which with both 1 returns 0)
bool MechAssaultBotsStep(X86Context& ctx, uint8_t*) {
    if (g.active && g.host && MoveHoldsStep(ctx)) {
        ctx.esi = 1, ctx.eax = 1;
        return false;
    }
    return g.active && g.open;
}

