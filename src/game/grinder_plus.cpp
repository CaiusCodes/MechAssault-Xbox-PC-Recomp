// Grinder+ (Rev 1): Grinder on the same arenas, played in waves. The original Grinder is left exactly as it is; every
// hook here asks Playing() first, and that is only true in a game hosted as Grinder+. docs/GRINDER_PLUS.md has the rules, the menus and what was tested.
//
// How it is told apart: Grinder+ is the game's own type 6 (Grinder), so its menus, maps, scoring and netcode all apply.
// Its options travel in the "points" number (the score limit), which the game's session create (0x1CC620) sets to 0
// for Grinder: a host with Grinder+ chosen puts Options::Pack() there instead (MechAssaultPlusCreate). The game
// announces that number with the game and every PC in it reads it back with the game's own 0x1C7500, so nothing new
// goes on the wire. It is far above any score, so it never ends a match as a score limit would.
//
// The waves: the host runs them (Director). The arena's own spawners (MASpawner) stay quiet (MechAssaultPlusSpawner),
// and each enemy is made from one of their ten 'Mechs, at one of their places, with the steps their update takes for
// one 'Mech (0x12A3C9 to 0x12A7E5), then told to the other PCs with the game's own spawn message (21). That message
// names the spawner it came from (+0x1C), which its handler only uses to look the spawner up and does without when
// there is none: Grinder+ sends the wave's number, its size and whether this one is the boss there (Tag), so each PC
// knows the wave, counts what is left and sees it cleared by itself.
//
// Respawning: a player who goes down in Grinder stays down as a one-hit spectator, and the match ends when all are
// down. With "every wave" and "always" the game's own respawn (the one Destruction uses) is switched on for type 6
// (the byte at 0x109E5E, back to Grinder's own outside Grinder+); "every wave" holds it until the wave is cleared
// (MechAssaultPlusRespawn), and the director ends the match when everyone is down.
#include <toml++/toml.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <random>
#include <string>
#include <vector>

#include "app/app.h"
#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "game/grinder_plus.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault::plus {

// --- options

// bits of the number: 0x5A at the top, then start wave (6), enemies (4), difficulty (2), respawns (2), repairs (2),
// bosses (2); bits 18 to 23 are 0 (a later version can use them, and this one refuses what it doesn't know)
uint32_t Options::Pack() const {
    return 0x5A000000u | uint32_t(start) | uint32_t(enemies) << 6 | uint32_t(difficulty) << 10 | uint32_t(respawn) << 12 |
           uint32_t(repairs) << 14 | uint32_t(bosses) << 16;
}
bool Options::Unpack(uint32_t v, Options& o) {
    if ((v & 0xFFFC0000u) != 0x5A000000u) return false;
    Options r;
    r.start = int(v & 63);
    r.enemies = int(v >> 6 & 15);
    r.difficulty = int(v >> 10 & 3);
    r.respawn = int(v >> 12 & 3);
    r.repairs = int(v >> 14 & 3);
    r.bosses = int(v >> 16 & 3);
    if (r.start < 1 || r.enemies < 1 || r.respawn > 2 || r.repairs > 2) return false;
    o = r;
    return true;
}

std::string Say(const char* en, const char* de, const char* fr) {
    const uint32_t lang = app::Get().language;
    return lang == 3 ? de : lang == 4 ? fr : en;
}

namespace {

using kernel::R32;
using kernel::W32;

// Rev 1
constexpr uint32_t kSession = 0x3B5770, kSessionVt = 0x337100;  // the network session: type +0x354, mode +0x35C
constexpr uint32_t kReadSettings = 0x1C7500, kGameKey = 0x3B5758;  // thiscall (session; out 7 words, key)
constexpr uint32_t kWorldPtr = 0x3B06F8, kSetup = 0xF0F90;       // the world; cdecl () -> the level's setup
constexpr uint32_t kIsHost = 0xCE840;                            // thiscall (world) -> this PC runs the game
constexpr uint32_t kPlayersBegin = 0x3B3A8C, kPlayersEnd = 0x3B3A90, kMechOf = 0xDDED0;  // thiscall (player)
constexpr uint32_t kGameTime = 0x38D758;                         // the game's time, a double, in seconds
constexpr uint32_t kMechVt = 0x31FCA0, kSpawnerClass = 0x3B49F8;
constexpr uint32_t kRespawns = 0x109E5E;  // Grinder's byte in 0x109E30's table: 0 players respawn, 1 they don't
constexpr uint32_t kEndMatch = 0x1CB600;  // thiscall (session; why, winner)
constexpr uint32_t kSounds = 0xDD870, kPlaySound = 0xDD6B0;  // cdecl (); thiscall (sounds; name, 0, 0): 0 if unknown

constexpr int kMostAlive = 12;           // enemies on the field at once (docs/GRINDER_PLUS.md, performance)
constexpr int kMostInWave = 40;
constexpr double kIntro = 4, kBreak = 9, kRepair = 3;  // seconds before the first wave, between two, and to the repairs

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }
uint32_t Bits(float v) {
    uint32_t b;
    std::memcpy(&b, &v, 4);
    return b;
}
float Float(uint32_t va) { return kernel::G<float>(va); }
uint32_t Call(X86Context& ctx, uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
double Now() { return kernel::G<double>(kGameTime); }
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
bool Place(uint32_t obj, float* xyz, float* heading = nullptr) {
    const uint32_t frame = Ok(obj, 0xA8) ? R32(obj + 0xA0) : 0;
    if (!Ok(frame, 0x78)) return false;
    const uint32_t body = R32(obj + 0xA4), at = Ok(body, 12) ? body : frame + 0x48;
    for (uint32_t i = 0; i < 3; i++) xyz[i] = Float(at + 4 * i);
    if (heading) *heading = Float(frame + 0x74);
    return true;
}
float Apart(const float* a, const float* b) { return std::hypot(a[0] - b[0], a[2] - b[2]); }
bool Down(uint32_t mech) { return !Ok(mech, 0x8C4) || R32(mech + 0x8C0) != 0 || kernel::G<uint8_t>(mech + 0x81) != 0; }
bool Spectator(uint32_t mech) { return R32(mech + 0x4C0) == 0x16; }

// --- the match

// what a spawn message says about its wave, in the word that names a spawner otherwise (no entity has such an id)
struct Tag {
    int wave = 0, size = 0, index = 0;
    bool boss = false;
    uint32_t Pack() const {
        return 0x90000000u | uint32_t(wave & 255) << 20 | uint32_t(size & 127) << 13 | uint32_t(index & 127) << 6 | (boss ? 1u : 0u);
    }
    static bool Unpack(uint32_t v, Tag& t) {
        if (v >> 28 != 9) return false;
        t.wave = int(v >> 20 & 255);
        t.size = int(v >> 13 & 127);
        t.index = int(v >> 6 & 127);
        t.boss = v & 1;
        return t.wave > 0 && t.size > 0 && t.index < t.size;
    }
};

struct Enemy {
    uint32_t id = 0;
    int wave = 0;
    bool boss = false, dressed = false, dead = false;
    float at[3] = {};
    double moved = 0;  // when it was last seen somewhere else
};

struct Spawner {
    uint32_t id = 0;
    double next = 0;
};

enum class Phase { kIntro, kFight, kBreak, kOver };

struct Match {
    bool on = false;      // a Grinder+ level is being played
    uint32_t key = 0;     // the level: its database and players
    double started = 0, seen = 0;
    Options o;
    bool host = false;
    Phase phase = Phase::kIntro;
    double at = 0;        // when the phase ends, or the match is ended
    int wave = 0, size = 0, made = 0, down = 0;
    bool boss = false, all_down = false, told_end = false;
    double next_spawn = 0, repair_at = 0;
    std::vector<Enemy> enemies;
    std::vector<Spawner> spawners;
    std::vector<uint32_t> roster;  // this wave's templates still to come
    std::string map;
    int best = 0;         // with these options, before this match
    int cleared = 0;      // the last wave cleared in this match
    bool new_best = false;
};
Match g;
std::mt19937 g_rng{std::random_device{}()};

int BossEvery(const Options& o) { return o.bosses == 1 ? 10 : o.bosses == 2 ? 5 : o.bosses == 3 ? 3 : 0; }
bool BossWave(const Options& o, int wave) { return BossEvery(o) && wave % BossEvery(o) == 0; }
int WaveSize(const Options& o, int wave) { return std::min(kMostInWave, o.enemies + (wave - 1)); }

// the options of the game this PC is in, when it is a Grinder+ one
bool Current(X86Context& ctx, Options& o) {
    static uint32_t out = 0;
    const uint32_t session = Session();
    if (!session || R32(session + 0x354) != 6) return false;
    if (!out && !(out = mem::AllocSystem(32))) return false;
    for (uint32_t i = 0; i < 7; i++) W32(out + 4 * i, 0);
    Call(ctx, kReadSettings, session, {out, kGameKey});
    return R32(out) == 6 && Options::Unpack(R32(out + 4), o);
}

// --- the best wave, per arena and options (settings\grinder_plus.toml; the game's saves are not touched)

std::filesystem::path File() {
    const int n = app::Instance();
    return app::Paths().settings / (n > 1 ? "grinder_plus-" + std::to_string(n) + ".toml" : std::string("grinder_plus.toml"));
}
toml::table& Kept() {
    static toml::table t = [] {
        toml::table read;
        std::error_code ec;
        if (!std::filesystem::exists(File(), ec)) return read;
        try {
            std::ifstream in(File(), std::ios::binary);
            read = toml::parse(in);
        } catch (const std::exception& e) {
            LOGW("grinder+: %s not readable, starting afresh (%s)", File().filename().string().c_str(), e.what());
        }
        return read;
    }();
    return t;
}
void Write() {
    std::filesystem::path part = File();
    part += ".new";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << "# Grinder+: the best wave cleared on each arena with each set of options. Delete this file to start over.\n" << Kept() << "\n";
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(part, File(), ec);
    if (ec) LOG_FIRST(3, "grinder+: the best waves were not written (%s)", ec.message().c_str());
}
std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(uint8_t(c)));
    return s;
}
std::string OptionsKey(const Options& o) {
    char b[32];
    std::snprintf(b, sizeof b, "%06X", o.Pack() & 0xFFFFFF);
    return b;
}

// --- the enemies

// the arena's 'Mechs from light to heavy, by the game's template ids (GlobalEntities.wdf); the last is the Ragnarok
constexpr uint32_t kLadder[] = {27269, 27273, 27265, 27261, 27257, 27283, 27275, 27279, 27285, 28206};
constexpr int kKinds = int(std::size(kLadder)), kAtlas = 8, kRagnarok = 9;
constexpr float kBossHealth = 2.5f, kWaveHealth = 0.04f;  // more health per wave, up to twice
// the campaign's own scales for Easy, Normal, Hard and its hardest (0x3B5198)
constexpr float kAccuracy[4] = {0.75f, 1.0f, 1.25f, 1.5f}, kDelay[4] = {1.5f, 1.0f, 0.75f, 0.5f}, kFire[4] = {1.0f, 1.0f, 1.25f, 1.5f},
                kHealth[4] = {0.75f, 1.0f, 1.15f, 1.3f};
constexpr float kSight = 3000;  // the arena's own enemies see 400 units and wait at their gate

// that 'Mech of the ladder from the spawner's own list, or the nearest to it that the list has (a lighter one first)
uint32_t TemplateOf(uint32_t spawner, int kind) {
    const uint32_t b = R32(spawner + 0xF4), e = R32(spawner + 0xF8);
    if (!Ok(b, 4) || e <= b || e - b > 4 * 64) return 0;
    uint32_t have[kKinds] = {};
    for (uint32_t p = b; p < e; p += 4) {
        const uint32_t t = Find(R32(p));
        if (!Ok(t, 0x9B4) || R32(t) != kMechVt) continue;
        for (int k = 0; k < kKinds; k++)
            if (R32(t + 0x2C) == kLadder[k]) have[k] = t;
    }
    for (int away = 0; away < kKinds; away++)
        for (int k : {kind - away, kind + away})
            if (k >= 0 && k < kKinds && have[k]) return have[k];
    return 0;
}

std::vector<uint32_t> Roster(const Options& o, int wave, int size) {
    // light 'Mechs first; a heavier one joins the draw with each wave, and the lightest leave it from wave 8 on
    const int most = std::clamp(2 + wave, 3, kAtlas + 1), least = std::clamp((wave - 6) / 2, 0, 4);
    std::vector<uint32_t> r;
    for (int i = 0; i < size; i++) r.push_back(uint32_t(std::uniform_int_distribution<int>(least, most - 1)(g_rng)));
    if (BossWave(o, wave)) r.push_back(uint32_t(wave / BossEvery(o) % 2 ? kAtlas : kRagnarok) | 0x100);
    return r;
}

// one enemy, as the arena's own spawner makes one (0x12A3C9 to 0x12A7E5), at that spawner's place
uint32_t Make(X86Context& ctx, uint32_t spawner, uint32_t tmpl, const Tag& tag) {
    const uint32_t db = Db(), world = World(), parent = R32(spawner + 8);
    if (!db || !world || !Ok(parent, 0xA4)) return 0;
    const uint32_t id = Call(ctx, 0x6D6C0, db, {});
    const uint32_t obj = Call(ctx, 0xD4FF0, world, {db, R32(tmpl + 0x2C), 1, 1, 0, id});
    if (!Ok(obj, 0x9B4) || R32(obj) != kMechVt) return 0;
    Call(ctx, 0x14980, obj, {R32(tmpl + 0x9B0)});  // the paint, which names the model
    Call(ctx, 0x6F240, obj, {0x6F2B0, 0, 0});
    const uint32_t nation = R32(tmpl + 0x90);
    W32(obj + 0x90, nation);
    // what it leaves behind (MAPowerupDrop)
    for (uint32_t c = R32(tmpl + 0x10), n = 0; Ok(c, 0x30) && n < 64; c = R32(c + 0xC), n++) {
        if (!(Call(ctx, 0x6EF50, c, {R32(0x3B52A0)}) & 0xFF)) continue;
        const uint32_t copy = Call(ctx, 0x6E5C0, db, {c, 0});
        if (!copy) continue;
        Call(ctx, 0x724A0, copy, {obj, 1});
        Call(ctx, 0x6F240, copy, {0x6F2B0, 0, 0});
    }
    const uint32_t root = Call(ctx, 0x23A850, db, {});
    if (const uint32_t group = Call(ctx, 0x6F010, root, {R32(0x3B3AC8)})) Call(ctx, 0x724A0, obj, {group, 0});
    Call(ctx, 0x129540, spawner, {parent, obj});  // its place, its flags and its physics
    const uint32_t frame = R32(obj + 0xA0);
    if (Ok(frame, 0x78)) {
        const uint32_t esp = ctx.esp;
        ctx.esp -= 0x20;
        const uint32_t pos = ctx.esp;
        for (uint32_t i = 0; i < 3; i++) W32(pos + 4 * i, R32(frame + 0x48 + 4 * i));
        Call(ctx, 0xCE950, world, {tag.Pack(), R32(tmpl + 0x28), R32(obj + 0x28), pos, R32(frame + 0x74), nation});
        ctx.esp = esp;
    }
    return R32(obj + 0x28);
}

// a 'Mech's five parts filled up to that share of their maximum (never less than they have); scale: a new enemy's
// maximum first, all of it its own
void Health(uint32_t mech, float scale, float fill) {
    const uint32_t parts = Ok(mech, 0x1E8) ? R32(mech + 0x1E4) : 0;
    if (!Ok(parts, 0x70)) return;
    for (uint32_t i = 0; i < 5; i++) {
        const uint32_t p = parts + 4 + 20 * i;
        if (int(R32(p)) <= 1) continue;  // the cockpit's 1: scaled down to 0 it is gone, and the 'Mech with it at its next bump
        const int most = int(float(int(R32(p))) * scale);
        if (scale != 1) {
            W32(p, uint32_t(most));
            W32(p + 4, uint32_t(most));
        } else {
            W32(p + 4, uint32_t(std::max(int(R32(p + 4)), int(float(most) * fill))));
        }
    }
}

// a new enemy's strength, on every PC (its health bar must agree); how well it fights only counts on the host
void Dress(Enemy& e) {
    const uint32_t m = Find(e.id);
    if (!Ok(m, 0x9B4) || !Ok(R32(m + 0x1E4), 0x70)) return;
    e.dressed = true;
    const int d = g.o.difficulty;
    const float wave = std::min(2.0f, 1 + kWaveHealth * float(e.wave - 1));
    Health(m, kHealth[d] * wave * (e.boss ? kBossHealth : 1.0f), 1);
    if (!g.host) return;
    kernel::G<float>(m + 0x18C) = std::min(100.0f, Float(m + 0x18C) * kAccuracy[d]);
    kernel::G<float>(m + 0x1A0) = kSight;
    kernel::G<float>(m + 0x1A4) = kSight;
    kernel::G<float>(m + 0x1AC) = Float(m + 0x1AC) * kFire[d];
    kernel::G<float>(m + 0x1B0) = Float(m + 0x1B0) * kDelay[d];
}

// --- on screen: two texts of ours in the game's HUD, made as the game makes its own (the time left, 0x869B8)

struct Label {
    uint32_t form = 0, widget = 0;
    std::string shown;
};
Label g_status, g_big;
std::string g_big_text;
double g_big_until = 0;

uint32_t WideText(const std::string& s) {
    static uint32_t base = 0;
    static int slot = 0;
    if (!base && !(base = mem::AllocSystem(4 * 512))) return 0;
    const uint32_t out = base + 512 * uint32_t(slot++ & 3);
    uint32_t n = 0;
    for (size_t i = 0; i < s.size() && n < 250;) {
        uint32_t c = uint8_t(s[i]);
        const size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : 3;
        if (len == 2 && i + 1 < s.size()) c = (c & 0x1F) << 6 | (uint8_t(s[i + 1]) & 0x3F);
        if (len == 3 && i + 2 < s.size()) c = (c & 0x0F) << 12 | (uint8_t(s[i + 1]) & 0x3F) << 6 | (uint8_t(s[i + 2]) & 0x3F);
        i += len;
        kernel::W16(out + 2 * n++, uint16_t(c));
    }
    kernel::W16(out + 2 * n, 0);
    return out;
}
uint32_t Ansi(const char* s) {  // the game wants its own copy of a name
    static uint32_t base = 0;
    if (!base && !(base = mem::AllocSystem(256))) return 0;
    const size_t n = std::min<size_t>(std::strlen(s), 255);
    std::memcpy(kernel::HostPtr(base), s, n);
    kernel::G<uint8_t>(base + uint32_t(n)) = 0;
    return base;
}

// the HUD's form while a level shows it: the world keeps the HUD's +0x50 at +0x58
uint32_t HudForm() {
    const uint32_t w = World(), hud = w ? R32(w + 0x58) : 0;
    if (!Ok(hud - 0x50, 0x94)) return 0;
    const uint32_t form = R32(hud - 0x50 + 0x58);
    return Ok(form, 0x34) ? form : 0;
}
void Show(X86Context& ctx, Label& l, const std::string& text, const char* font, uint32_t y, uint32_t rgba) {
    const uint32_t form = HudForm();
    if (!form) {
        l = {};
        return;
    }
    bool there = l.form == form && l.widget;
    if (there) {  // still under this form's root (a child at +0x1C, the next beside it at +0x18): each level makes its own
        there = false;
        const uint32_t root = R32(form + 0x2C);
        int guard = 0;
        for (uint32_t w = Ok(root, 0x94) ? R32(root + 0x1C) : 0; Ok(w, 0x94) && guard < 512; w = R32(w + 0x18), guard++) there = there || w == l.widget;
    }
    if (!there) {
        l = {};
        if (text.empty()) return;
        const uint32_t esp = ctx.esp;
        ctx.esp -= 0x20;
        W32(ctx.esp + 8, rgba);
        const uint32_t w = Call(ctx, 0x87FE0, 0, {form, 0x308604, ctx.esp + 8, Ansi(font)});
        ctx.esp = esp;
        if (!w) return;
        l.form = form;
        l.widget = w;
        W32(w + 0xD4, 1);  // centred
        W32(w + 0xD8, 0);
        W32(w + 0x58, 0);
        W32(w + 0x5C, y);
        W32(w + 0x60, 640);
        W32(w + 0x64, 60);
        Call(ctx, 0x23EE0, form, {w});  // started, as the HUD starts all of its own (0x85010)
    }
    if (l.shown == text) return;
    l.shown = text;
    Call(ctx, 0x8F520, l.widget, {WideText(text)});
}
void Announce(const std::string& text, double seconds) {
    g_big_text = text;
    g_big_until = Now() + seconds;
    LOGI("grinder+: \"%s\"", text.c_str());
}
void Voice(X86Context& ctx, const char* event) {
    const uint32_t sounds = Call(ctx, kSounds, 0, {});
    if (!sounds) return;
    if (!Call(ctx, kPlaySound, sounds, {Ansi(event), 0, 0})) LOG_FIRST(10, "grinder+: no sound %s", event);
}

// --- the match, step by step

std::vector<uint32_t> Players() {
    std::vector<uint32_t> out;
    const uint32_t b = R32(kPlayersBegin), e = R32(kPlayersEnd);
    if (!Ok(b, 4) || e <= b || e - b > 4 * 16) return out;
    for (uint32_t p = b; p < e; p += 4)
        if (const uint32_t player = R32(p); Ok(player, 0x198)) out.push_back(player);
    return out;
}

void WaveBegins(X86Context& ctx, int wave, int size, bool boss) {
    g.phase = Phase::kFight;
    g.wave = wave;
    g.size = size;
    g.boss = boss;
    g.made = g.down = 0;
    g.enemies.clear();
    char b[64];
    std::snprintf(b, sizeof b, Say("WAVE %d", "WELLE %d", "VAGUE %d").c_str(), wave);
    Announce(boss ? b + Say(" - BOSS", " - BOSS", " - BOSS") : std::string(b), 4);
    Voice(ctx, "MPVO-go");
    LOGI("grinder+: wave %d: %d enemies%s", wave, size, boss ? ", the last one a boss" : "");
}

void WaveCleared(X86Context& ctx) {
    g.phase = Phase::kBreak;
    g.at = Now() + kBreak;
    g.cleared = g.wave;
    char b[96];
    std::snprintf(b, sizeof b, Say("WAVE %d CLEARED", "WELLE %d GESCHAFFT", "VAGUE %d TERMINÉE").c_str(), g.wave);
    std::string line = b;
    if (g.wave > g.best) {
        if (g.best && !g.new_best) line += Say(" - NEW BEST", " - NEUER REKORD", " - NOUVEAU RECORD");
        g.new_best = true;
        if (!Kept()[g.map].is_table()) Kept().insert_or_assign(g.map, toml::table{});
        Kept()[g.map].as_table()->insert_or_assign(OptionsKey(g.o), int64_t(g.wave));
        Write();
    }
    Announce(line, 5);
    Voice(ctx, "MPVO-allattackersdest");
    g.repair_at = Now() + kRepair;
}

// every player's 'Mech, on every PC alike: a guest's own comes back to it from the host, but nobody is told of the
// host's. A moment after the last enemy went down, as that one blows up and takes much from whoever stands by
void Repair(X86Context& ctx) {
    g.repair_at = 0;
    if (!g.o.repairs) return;
    for (uint32_t player : Players())
        if (const uint32_t m = Call(ctx, kMechOf, player, {}); m && !Down(m) && !Spectator(m)) Health(m, 1, g.o.repairs == 2 ? 1.0f : 0.5f);
}

void Begin(X86Context& ctx, uint32_t key) {
    const uint32_t world = World();
    const Options o = g.o;
    g = {};
    g.o = o;
    g.on = true;
    g.key = key;
    g.started = g.seen = Now();
    g.host = (Call(ctx, kIsHost, world, {}) & 0xFF) != 0;
    g.phase = Phase::kIntro;
    g.at = Now() + kIntro;
    g.wave = o.start - 1;
    const uint32_t setup = kernel::CallGuest(ctx, kSetup, {});
    g.map = Ok(setup, 4) && Ok(R32(setup), 1) ? Lower(kernel::ReadCString(R32(setup), 64)) : std::string("arena");
    if (const size_t slash = g.map.find_last_of("\\/"); slash != std::string::npos) g.map = g.map.substr(slash + 1);
    if (const size_t dot = g.map.find('.'); dot != std::string::npos) g.map = g.map.substr(0, dot);
    g.best = BestWave(g.map, o);
    // every object of the level once: its spawners
    const uint32_t db = Db(), b0 = R32(db + 0x30), b1 = R32(db + 0x34);
    if (b0 && b1 > b0 && b1 - b0 <= 4 * 65536)
        for (uint32_t b = b0; b < b1; b += 4) {
            int guard = 0;
            for (uint32_t e = R32(b); Ok(e, 12) && guard < 4096; e = R32(e), guard++) {
                const uint32_t obj = R32(e + 8);
                if (Ok(obj, 0x104) && !(R32(obj + 4) & 0x10) && (Call(ctx, 0x6EF90, obj, {R32(kSpawnerClass)}) & 0xFF) && TemplateOf(obj, 0))
                    g.spawners.push_back({R32(obj + 0x28), 0});
            }
        }
    std::sort(g.spawners.begin(), g.spawners.end(), [](const Spawner& a, const Spawner& b) { return a.id < b.id; });
    kernel::G<uint8_t>(kRespawns) = o.respawn ? 0 : 1;
    LOGI("grinder+: %s, %s, start wave %d, enemies %d, difficulty %d, respawn %d, repairs %d, bosses %d, best %d, %zu spawners", g.map.c_str(),
         g.host ? "host" : "guest", o.start, o.enemies, o.difficulty, o.respawn, o.repairs, o.bosses, g.best, g.spawners.size());
}

void End() {
    if (!g.on) return;
    g = {};
    g_status = g_big = {};
    g_big_text.clear();
    kernel::G<uint8_t>(kRespawns) = 1;
    LOGI("grinder+: over");
}

// the host's part of a frame: the next enemy, when there is one to come and room for it
void SpawnNext(X86Context& ctx, double now) {
    if (g.roster.empty() || now < g.next_spawn || g.spawners.empty()) return;
    if (int(g.enemies.size()) - g.down >= kMostAlive) return;
    std::vector<float> taken;  // where 'Mechs stand
    const auto add = [&](uint32_t m) {
        float p[3];
        if (m && Place(m, p)) taken.insert(taken.end(), p, p + 3);
    };
    for (const Enemy& e : g.enemies)
        if (!e.dead) add(Find(e.id));
    for (uint32_t player : Players()) add(Call(ctx, kMechOf, player, {}));
    std::vector<Spawner*> free;
    for (Spawner& s : g.spawners) {
        const uint32_t sp = Find(s.id);
        float p[3];
        if (now < s.next || !sp || !Place(R32(sp + 8), p)) continue;
        bool clear = true;
        for (size_t i = 0; i + 2 < taken.size(); i += 3) clear = clear && Apart(p, &taken[i]) > 22;
        if (clear) free.push_back(&s);
    }
    if (free.empty()) return;
    Spawner& s = *free[std::uniform_int_distribution<size_t>(0, free.size() - 1)(g_rng)];
    const uint32_t sp = Find(s.id), pick = g.roster.front(), tmpl = TemplateOf(sp, int(pick & 0xFF));
    if (!tmpl) return;
    const Tag tag{g.wave, g.size, g.made, (pick & 0x100) != 0};
    const uint32_t id = Make(ctx, sp, tmpl, tag);
    s.next = now + 6;
    g.next_spawn = now + 0.8;
    if (!id) {
        LOG_FIRST(10, "grinder+: the game made nothing from template %u", R32(tmpl + 0x2C));
        return;
    }
    g.roster.erase(g.roster.begin());
    g.enemies.push_back({id, g.wave, tag.boss});
    g.made++;
    LOGR("grinder+: enemy %d/%d: %u from template %u at spawner %u%s", g.made, g.size, id, R32(tmpl + 0x2C), s.id, tag.boss ? ", the boss" : "");
}

// the host's: an enemy that has not got anywhere for a long time while no player is near (behind its gate, wedged in the
// ground, or pacing where it finds no way out) is put back at another gate, so a wave always can be finished
void Unstick(X86Context& ctx, double now, const std::vector<uint32_t>& players) {
    for (Enemy& e : g.enemies) {
        if (e.dead || !e.dressed) continue;
        const uint32_t m = Find(e.id);
        float p[3];
        if (!m || !Place(m, p)) continue;
        if (Apart(p, e.at) > 60 || !e.moved) {
            std::copy(p, p + 3, e.at);
            e.moved = now;
            continue;
        }
        if (now - e.moved < 45) continue;
        bool near = false;
        for (uint32_t player : players) {
            float q[3];
            const uint32_t pm = Call(ctx, kMechOf, player, {});
            near = near || (pm && !Down(pm) && Place(pm, q) && Apart(p, q) < 300);
        }
        e.moved = now;
        if (near) continue;
        for (int tries = 0; tries < 6; tries++) {
            const uint32_t sp = Find(g.spawners[std::uniform_int_distribution<size_t>(0, g.spawners.size() - 1)(g_rng)].id);
            float q[3];
            if (!sp || !Place(R32(sp + 8), q) || Apart(p, q) < 60) continue;
            const uint32_t esp = ctx.esp;
            ctx.esp -= 0x20;
            const uint32_t at = ctx.esp;
            q[1] += 1;
            for (uint32_t i = 0; i < 3; i++) W32(at + 4 * i, Bits(q[i]));
            Call(ctx, 0xF2E50, m, {at});
            ctx.esp = esp;
            LOGR("grinder+: enemy %u got nowhere at (%.0f, %.0f, %.0f) for 45 s: to (%.0f, %.0f, %.0f)", e.id, p[0], p[1], p[2], q[0], q[1], q[2]);
            break;
        }
    }
}

void Status(X86Context& ctx, double now) {
    char b[96];
    std::string line;
    if (g.wave >= g.o.start) {
        const int left = g.size - g.down;
        if (g.phase == Phase::kFight)
            std::snprintf(b, sizeof b, Say("WAVE %d    ENEMIES %d", "WELLE %d    GEGNER %d", "VAGUE %d    ENNEMIS %d").c_str(), g.wave, left);
        else if (g.phase == Phase::kBreak)
            std::snprintf(b, sizeof b, Say("NEXT WAVE IN %d", "NÄCHSTE WELLE IN %d", "PROCHAINE VAGUE DANS %d").c_str(),
                          std::max(1, int(std::ceil(g.at - now))));
        else
            std::snprintf(b, sizeof b, Say("WAVE %d", "WELLE %d", "VAGUE %d").c_str(), g.wave);
        line = b;
    }
    Show(ctx, g_status, line, "\\Fonts\\English\\EurostileXboxThin16.mgFont", 24, 0x80808080u);
    Show(ctx, g_big, now < g_big_until ? g_big_text : std::string(), "\\Fonts\\English\\EigenstateReg16.mgFont", 96, 0x80808080u);
}

void Frame(X86Context& ctx) {
    static uint64_t frames = 0;
    frames++;
    const uint32_t session = Session();
    const std::vector<uint32_t> players = session && R32(session + 0x354) == 6 && Db() ? Players() : std::vector<uint32_t>();
    if (players.empty()) return End();
    const uint32_t key = Db() ^ R32(kPlayersBegin) << 4;
    const double now = Now();
    if (!g.on || g.key != key || now < g.seen) {
        // a level is up once a player has a 'Mech
        bool ready = false;
        for (uint32_t player : players) ready = ready || Call(ctx, kMechOf, player, {});
        if (!ready || (frames % 8 && !g.on)) return;
        Options o;
        if (!Current(ctx, o)) return End();
        g.o = o;
        Begin(ctx, key);
    }
    g.seen = now;
    if (kernel::G<uint8_t>(session + 0x600) && g.phase != Phase::kOver) {  // the match has its result
        g.phase = Phase::kOver;
        LOGI("grinder+: the match is over in wave %d", g.wave);
    }

    for (Enemy& e : g.enemies) {
        if (e.dead) continue;
        if (!e.dressed) Dress(e);
        if (Down(Find(e.id))) {
            e.dead = true;
            g.down++;
        }
    }
    if (g.phase == Phase::kFight && g.made >= g.size && g.down >= g.size) WaveCleared(ctx);
    if (g.repair_at && now >= g.repair_at && g.phase != Phase::kOver) Repair(ctx);

    // the host's score screen comes when everyone is down and nobody comes back: in the original's way without
    // respawns, from here with them
    int up = 0;
    for (uint32_t player : players)
        if (const uint32_t m = Call(ctx, kMechOf, player, {}); m && !Down(m) && !Spectator(m)) up++;
    const bool all_down = up == 0 && g.o.respawn != Options::kAlways && g.phase == Phase::kFight;
    if (all_down && !g.all_down) {
        g.at = now + 2;
        char b[64];
        std::snprintf(b, sizeof b, Say("YOU REACHED WAVE %d", "DU HAST WELLE %d ERREICHT", "VOUS AVEZ ATTEINT LA VAGUE %d").c_str(), g.wave);
        Announce(b, 6);
    }
    g.all_down = all_down;
    if (all_down && g.o.respawn == Options::kEachWave && g.host && !g.told_end && now >= g.at) {
        g.told_end = true;
        g.phase = Phase::kOver;
        LOGI("grinder+: everyone is down in wave %d: the match ends", g.wave);
        Call(ctx, kEndMatch, session, {3, 0});
    }
    if (g.host && g.phase != Phase::kOver) {
        if ((g.phase == Phase::kIntro || g.phase == Phase::kBreak) && now >= g.at && up) {
            const int wave = g.wave + 1, size = WaveSize(g.o, wave);
            std::vector<uint32_t> roster = Roster(g.o, wave, size);
            WaveBegins(ctx, wave, int(roster.size()), BossWave(g.o, wave));
            g.roster = std::move(roster);
        }
        if (g.phase == Phase::kFight) {
            SpawnNext(ctx, now);
            if (frames % 32 == 0) Unstick(ctx, now, players);
        }
    }
    Status(ctx, now);
}

}  // namespace

int BestWave(const std::string& map, const Options& o) {
    const auto v = Kept()[Lower(map)][OptionsKey(o)].value<int64_t>();
    return v ? int(*v) : 0;
}

bool Playing() { return g.on; }

// the line of the Game Over screen, once a match here is over
std::string Result() {
    if (!g.on || g.phase != Phase::kOver) return {};
    char b[160];
    std::snprintf(b, sizeof b, Say("You reached wave %d.", "Welle %d erreicht.", "Vague %d atteinte.").c_str(), g.wave);
    std::string line = b;
    if (g.new_best)
        std::snprintf(b, sizeof b, Say(" New best: wave %d cleared.", " Neuer Rekord: Welle %d.", " Nouveau record : vague %d.").c_str(), g.cleared);
    else if (g.best)
        std::snprintf(b, sizeof b, Say(" Your best: wave %d cleared.", " Rekord: Welle %d.", " Record : vague %d.").c_str(), g.best);
    else
        return line;
    return line + b;
}

Options LastOptions() {
    Options o;
    Options::Unpack(uint32_t(Kept()["options"].value_or(int64_t(0))), o);
    return o;
}
void KeepOptions(const Options& o) {
    if (Kept()["options"].value_or(int64_t(0)) == int64_t(o.Pack())) return;
    Kept().insert_or_assign("options", int64_t(o.Pack()));
    Write();
}

}  // namespace mechassault::plus

namespace mechassault {
// each frame, before the game's update (MechAssaultWholeMs, src/game/frame_clock.cpp)
void GrinderPlusFrame(X86Context& ctx) {
    if (Rev1()) plus::Frame(ctx);
}
}  // namespace mechassault

using namespace mechassault::plus;

// the arena's own spawner is about to make its next 'Mech (0x12A2EB, after its limits and its clock; on_true 0x12A7F9
// leaves its update): not in Grinder+
bool MechAssaultPlusSpawner(X86Context& ctx, uint8_t*) {
    if (g.on) return true;
    // the level's first update can come before the first frame here
    const uint32_t session = Session();
    Options o;
    return mechassault::Rev1() && session && kernel::R32(session + 0x354) == 6 && Current(ctx, o);
}

// the session of a Grinder game is made (0x1CC679, ebx its settings: the score limit at +4 was just set to 0)
void MechAssaultPlusCreate(X86Context& ctx, uint8_t*) {
    Options o;
    if (!mechassault::Rev1() || !HostChose(o)) return;
    kernel::W32(ctx.ebx + 4, o.Pack());
    LOGI("grinder+: hosting (%08X)", o.Pack());
}

// the game's name for its type, after it was looked up for a screen (eax the text): GRINDER+ for the game this PC is in
// (Staging 0xA6CA3 and 0xA6CDF, the match's result 0xA30C8, the players' list in the match 0x86ABD) and for a game in
// the LAN list (0x92E08, that game's settings at [esp+0x40])
static uint32_t PlusName(uint32_t own) {
    static uint32_t text = 0;
    if (!text && !(text = mem::AllocSystem(64))) return own;
    uint32_t n = 0;
    for (; n < 28 && Ok(own + 2 * n, 2) && kernel::R16(own + 2 * n); n++) kernel::W16(text + 2 * n, kernel::R16(own + 2 * n));
    kernel::W16(text + 2 * n, '+');
    kernel::W16(text + 2 * n + 2, 0);
    return text;
}
void MechAssaultPlusName(X86Context& ctx, uint8_t*) {
    const uint32_t name = ctx.eax, ecx = ctx.ecx, edx = ctx.edx;
    Options o;
    const bool plus = mechassault::Rev1() && Current(ctx, o);
    ctx.eax = plus ? PlusName(name) : name;
    ctx.ecx = ecx;
    ctx.edx = edx;
}
void MechAssaultPlusListName(X86Context& ctx, uint8_t*) {
    Options o;
    if (kernel::R32(ctx.esp + 0x40) == 6 && Options::Unpack(kernel::R32(ctx.esp + 0x44), o)) ctx.eax = PlusName(ctx.eax);
}

// a spawn message was carried out (0x1D1015: esi the new 'Mech, ebx the message), on the other PCs
void MechAssaultPlusSpawned(X86Context& ctx, uint8_t*) {
    Tag t;
    if (!g.on || g.host || !ctx.esi || !ctx.ebx || !Tag::Unpack(kernel::R32(ctx.ebx + 0x1C), t)) return;
    if (t.wave != g.wave || g.phase != Phase::kFight) WaveBegins(ctx, t.wave, t.size, BossWave(g.o, t.wave));
    g.enemies.push_back({kernel::R32(ctx.esi + 0x28), t.wave, t.boss});
    g.made++;
}

// a player's 'Mech is down and its time to come back has passed (0xFF713, esi the 'Mech): held (on_true 0xFF811, asked
// again next frame) while its wave goes on, when players come back with the next one
bool MechAssaultPlusRespawn(X86Context&, uint8_t*) {
    return g.on && g.o.respawn == Options::kEachWave && (g.phase == Phase::kFight || g.phase == Phase::kOver);
}

// an AI 'Mech's choice of weapon (0x1A2F00) keeps the best of each kind in four places on its stack (kinds 0 to 3), but
// lets the weapon in use through whatever its kind (0x1A3106): one of kind 4 or more was written past them, over the
// function's return address. Such a weapon is passed by (0x1A3154, on_true 0x1A3165)
bool MechAssaultAiWeaponGuard(X86Context& ctx, uint8_t*) { return kernel::R32(ctx.esi + 0xA8) > 3; }
