// mechassault-recomp: the Remastered HUD (F1 > Display > HUD style, settings.toml hud_style; j picked the design
// 2026-12-22): the port's own drawing of the weapon gauge, the radar and the crosshairs, in the original's places. The
// original HUD is the default, and the two can be switched at any time.
//
// The artwork is the port's own, made of shapes (src/game/hud_art.h): nothing is taken or traced from the game's
// pictures, no picture or font is shipped, and it is drawn at the picture's own resolution.
//
// The game's HUD (\GUI\singlehud.ggf, multihud.ggf, multihud_horiz.ggf) is a form of components, each with its place at
// +0x58 (x, y, w, h in the 640 x 480 picture) and a value its update worked out from the player's 'Mech. Each hook
// below stands at one kind of component's draw: with the Remastered HUD on it draws that part's own version from the
// same value, at the same moment, so what the game draws later (a fade, a popup) still covers it, and what the game
// hides (a jump jet bar on a 'Mech without jets) stays hidden. Rev 1's addresses; the original 2002 release has the same
// code and the same offsets elsewhere (its hooks: config/2002/mechassault.toml).
//   Image 0x91690          the radar's and the gauge's backgrounds (told by their pictures' names, +0x94)
//   Slider 0xAE040         type +0xCC: 2 armour, 3 jump jets, 4 heat, 5 a charging PPC, 6 defence, 7 reload, 8 a
//                          Warhammer's fuse; its value 0 to 1 at +0xC0, its alpha at +0xA4 (0 to 128: it flashes)
//   SpriteStat 0xB4CF0     type +0xCC: 3 the weapon, 5 the jump jet symbol, 6 the defence symbol, 7 the barrels; shown at
//                          +0x104, player +0xC8, its alpha at +0xA8 (0 to 128: it flashes)
//   StatText 0x8F5A0       (every text's draw) the ammo count: stat +0x120 0, player +0x118
//   TargetingMode 0xB9FA0  single or multiple targeting (+0xCC)
//   Compass and the direction markers 0xC521D: the angle just worked out at [esp+0x30]
//   Radar 0xC728B          one contact: its place at [esp+0x38], its colour and fade at [esp+0x14], its picture's slot
//   PowerupIcon 0xA9D45    the salvage a 'Mech carries
//   the crosshair 0x1B28D9 its place, whether the target is an enemy or a friend, and how far its weapon has reloaded
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "common/release.h"
#include "cpu/x86_context.h"
#include "game/hud_art.h"
#include "kernel/kernel.h"
#include "xdk/d3d8.h"

namespace mechassault {
uint32_t g_hud_style = 0;  // settings.toml hud_style: 0 the original, 1 Remastered
}  // namespace mechassault

namespace {
using namespace hudart;
using kernel::G;
using kernel::R32;

float F32(uint32_t va) { return G<float>(va); }

bool EnvOn(const char* name) {
    const char* e = std::getenv(name);
    return e && *e && *e != '0';
}

// XBE_HUD_ALT=1 (tests): the two HUDs by turns, half a second of game time each, to compare them in one scene
bool On() {
    static const bool alt = EnvOn("XBE_HUD_ALT");
    if (alt) return R32(mechassault::Current().clock_ms) / 500 % 2 != 0;
    return mechassault::g_hud_style == 1;
}

// the game's functions and classes used here, Rev 1's or the 2002 release's (scripts/rev1/to2002.py; those it could not
// place by the calls to them in matching code)
using mechassault::ByRelease;
uint32_t FnShown() { return 0x11690; }  // the same place in both
uint32_t FnPlayer() { return ByRelease(0xDE520, 0xD2E70); }
uint32_t FnPlayers() { return ByRelease(0xDE570, 0xD2EC0); }
uint32_t FnPlayerMech() { return ByRelease(0xDDED0, 0xD2880); }
uint32_t FnWeaponGroup() { return ByRelease(0xCC630, 0xC5180); }
uint32_t FnBarrels() { return ByRelease(0xF1C90, 0xE6180); }
uint32_t FnAmmoMost() { return ByRelease(0xCD290, 0xC5D30); }
uint32_t FnAmmoLeft() { return ByRelease(0xCD1F0, 0xC5C90); }
uint32_t VtStatText() { return ByRelease(0x318968, 0x2F7380); }
uint32_t VtCompass() { return ByRelease(0x31A4F8, 0x2F89F0); }

// ---- drawing: one part at a time

// design units to the game's 640 x 480 picture; a splitscreen player's HUD is three quarters the size, its crosshair half
constexpr float kUnit = 480.0f / 658.7f;
constexpr float kSplitHud = 0.75f, kSplitAim = 0.5f;

struct Pen {
    float x = 0, y = 0;  // where the design's 0, 0 goes
    float scale = kUnit;
    gpu::ShapeBox box{};
    std::vector<gpu::ShapeVertex> out;

    // one shown pixel, in design units
    float Pixel() const {
        const float px = std::max(gpu::g_shape_pixels.load(std::memory_order_relaxed), 0.25f);
        return std::clamp(1.0f / (px * scale), 0.05f, 3.0f);
    }
    void Put(const Mesh& m, float dx = 0, float dy = 0, float deg = 0, float k = 1, float alpha = 1) {
        const float t = deg * kPi / 180.0f, c = std::cos(t) * k, s = std::sin(t) * k;
        const uint32_t a = uint32_t(std::clamp(alpha, 0.0f, 1.0f) * 256.0f + 0.5f);
        if (!a) return;
        for (const Vertex& v : m.v) {
            const uint32_t rgba = (v.rgba & 0xFFFFFF) | ((v.rgba >> 24) * a >> 8) << 24;
            out.push_back({x + scale * (dx + c * v.x - s * v.y), y + scale * (dy + s * v.x + c * v.y), rgba});
        }
    }
    void Flush() {
        if (!out.empty()) d3d::DrawShapes(out.data(), uint32_t(out.size()), box);
        out.clear();
    }
};

// shapes made once for a size and kept
const Mesh& Get(const Pen& pen, uint32_t id, const std::function<void(Mesh&, float aa)>& make) {
    static std::unordered_map<uint64_t, Mesh> kept;
    const float aa = std::round(pen.Pixel() * 256.0f) / 256.0f;
    uint32_t bits;
    std::memcpy(&bits, &aa, 4);
    const uint64_t key = uint64_t(id) << 32 | bits;
    auto it = kept.find(key);
    if (it != kept.end()) return it->second;
    if (kept.size() > 1500) kept.clear();  // sizes of a window being resized
    Mesh m;
    make(m, aa);
    return kept.emplace(key, std::move(m)).first->second;
}

// ids of the kept shapes
enum : uint32_t {
    kIdGauge = 1, kIdRadar, kIdCone, kIdOwn, kIdNorth, kIdPointer, kIdDirection, kIdInfinity,
    kIdArmour = 100,   // + cell, + 50 unlit
    kIdHeat = 200,     // + cell, + 50 unlit
    kIdArc = 300,      // + 10 * arc + cell, + 50 unlit
    kIdLamp = 400,     // + 10 red + 1 with three
    kIdWeapon = 500,   // + weapon
    kIdLevel = 520,    // + 10 * lit + bar
    kIdAbility = 540,  // + symbol
    kIdBlip = 560,     // + 10 * colour + kind
    kIdSalvage = 600,  // + kind
    kIdGlyph = 700,    // + character
    kIdAim = 1000,     // + 10 * weapon + state
    kIdCharge = 1200,  // + 20 * lit + 10 * side + step
    kIdFuse = 1300,    // + step, 0 to 100
};

void Text(Pen& pen, const std::string& s, float x, float y, float size, float alpha) {
    float w = 0;
    for (char c : s) w += Advance(c);
    float at = -w / 2;
    for (char c : s) {
        const Mesh& m = Get(pen, kIdGlyph + uint8_t(c), [&](Mesh& o, float aa) { Symbol(o, Glyph(c), kGold, aa, 0.10f); });
        pen.Put(m, x + (at + Advance(c) / 2) * size, y, 0, size, alpha);
        at += Advance(c);
    }
}

// ---- where the parts go: about the gauge's and the radar's backgrounds, which are drawn before their parts

struct Place {
    Pen pen;
    bool set = false;
};
Place g_gauge, g_radar;
bool g_split = false;  // two players side by side (multihud.ggf)

struct Rect {
    int32_t x, y, w, h;
};
Rect RectOf(uint32_t component) {
    return {G<int32_t>(component + 0x58), G<int32_t>(component + 0x5C), G<int32_t>(component + 0x60), G<int32_t>(component + 0x64)};
}
gpu::ShapeBox BoxOf(const Rect& r) {
    return {float(r.x), float(r.y), float(r.x + r.w), float(r.y + r.h), g_split ? 1u : 0u};
}

// the game's own test each draw begins with: the component and its form are shown
bool Shown(X86Context& ctx, uint32_t component) {
    ctx.ecx = component;
    return (kernel::CallGuest(ctx, FnShown(), {}) & 0xFF) != 0;
}

uint32_t MechOf(X86Context& ctx, uint32_t player) {
    const uint32_t p = kernel::CallGuest(ctx, FnPlayer(), {player});
    if (!p) return 0;
    ctx.ecx = p;
    return kernel::CallGuest(ctx, FnPlayerMech(), {});
}

// a 'Mech's chosen weapon; false with none
struct Chosen {
    uint32_t weapon = 0, level = 0, loadout = 0, fire_class = 0;
};
bool ChosenWeapon(X86Context& ctx, uint32_t mech, Chosen& c) {
    if (!mech) return false;
    c.loadout = R32(mech + 0xBC), c.fire_class = R32(mech + 0x104);
    if (!c.loadout) return false;
    ctx.ecx = c.loadout;
    const uint32_t group = kernel::CallGuest(ctx, FnWeaponGroup(), {c.fire_class});
    if (!group) return false;
    c.weapon = R32(group + 0x9C), c.level = R32(group + 0xB0);
    return c.weapon < kWeapons;
}

float Alpha128(int32_t v) { return std::clamp(float(v) / 128.0f, 0.0f, 1.0f); }

// ---- the parts

enum Piece { kNone, kRadarBack, kCompassRing, kRadarView, kWeaponBack };

// a name in the game's memory (a picture's), its letters' case aside
bool Named(uint32_t va, const char* want) {
    if (va < 0x10000 || va >= 0x8000000) return false;  // not in the console's memory
    const char* s = reinterpret_cast<const char*>(&G<uint8_t>(va));
    for (; *want; s++, want++)
        if (std::tolower(uint8_t(*s)) != std::tolower(uint8_t(*want))) return false;
    return true;
}

// the images the Remastered HUD stands in for, by their pictures' names (splitscreen's end in _SS); every image in the
// menus comes through here too
Piece PieceOf(uint32_t image) {
    const uint32_t name = R32(image + 0x94);
    static const std::string kDir = "\\Sprites\\HUD\\Background\\HUD_";
    if (!Named(name, kDir.c_str())) return kNone;
    const uint32_t rest = name + uint32_t(kDir.size());
    return Named(rest, "RadarBkg")      ? kRadarBack
           : Named(rest, "compassring") ? kCompassRing
           : Named(rest, "RadarFOV")    ? kRadarView
           : Named(rest, "weapon_area") ? kWeaponBack
                                        : kNone;
}

// which salvage a picture is of, by its file's name (z:\<cache>::\Sprites\HUD\Salvage\ArmorSalvage.tif); -1: another
int SalvageOf(uint32_t name) {
    static const char* const kNames[4] = {"\\ArmorSalvage", "\\BallisticSalvage", "\\EnergySalvage", "\\MissileSalvage"};
    if (name < 0x10000 || name >= 0x8000000) return -1;
    for (uint32_t at = name; at < name + 200 && G<uint8_t>(at); at++)
        for (int i = 0; i < 4; i++)
            if (Named(at, kNames[i])) return i;
    return -1;
}

void DrawGauge(const Rect& r) {
    // side by side: the first player's gauge is in the left half (238,305); in the other layouts the first one is on
    // the right and higher up (484,259 alone, 526,81 above the other player's), and a second player's is at 526,305
    if (r.x + r.w <= 320) g_split = true;
    else if (r.y != 305) g_split = false;
    Pen& pen = g_gauge.pen;
    pen.scale = kUnit * (r.w < 80 ? kSplitHud : 1.0f);
    pen.x = float(r.x) + 43.9f * float(r.w) / 88.0f;
    pen.y = float(r.y) + 128.4f * float(r.h) / 172.0f;
    pen.box = BoxOf(r);
    g_gauge.set = true;
    pen.Put(Get(pen, kIdGauge, GaugeMesh));
    for (int i = 0; i < kArmourCells; i++)
        pen.Put(Get(pen, kIdArmour + 50 + uint32_t(i), [&](Mesh& m, float aa) { Cell(m, ArmourCell(i), kArmourOff, false, aa); }));
    for (int i = 0; i < kHeatCells; i++)
        pen.Put(Get(pen, kIdHeat + 50 + uint32_t(i), [&](Mesh& m, float aa) { Cell(m, HeatCell(i), kHeatOff, false, aa); }));
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < kArcCells; i++)
            pen.Put(Get(pen, kIdArc + 50 + uint32_t(a * 10 + i),
                        [&](Mesh& m, float aa) { Cell(m, ArcCell(a, i), kArcOff[a], false, aa); }));
    pen.Flush();
}

void DrawRadar(const Rect& r) {
    Pen& pen = g_radar.pen;
    pen.scale = kUnit * (r.x == 47 ? 1.0f : kSplitHud);
    pen.x = float(r.x) + float(r.w) / 2;
    pen.y = float(r.y) + float(r.h) / 2;
    pen.box = BoxOf(r);
    g_radar.set = true;
    pen.Put(Get(pen, kIdRadar, RadarMesh));
    pen.Flush();
}

void DrawView() {
    if (!g_radar.set) return;
    Pen& pen = g_radar.pen;
    pen.Put(Get(pen, kIdCone, ConeMesh));
    pen.Put(Get(pen, kIdOwn, [](Mesh& m, float aa) {
        Symbol(m, {Shape(Path{{0, -3.9f}, {3.4f, 3.5f}, {0, 1.6f}, {-3.4f, 3.5f}})}, kGold, aa, 0.0f);
    }));
    pen.Flush();
}

// the lit cells of a bar at v (0 to 1), the last one as bright as it is full
void Cells(Pen& pen, uint32_t id, int count, float v, float alpha, const std::function<Path(int)>& cell,
           const std::function<Color(int)>& colour) {
    for (int i = 0; i < count; i++) {
        float on = std::clamp(v * float(count) - float(i), 0.0f, 1.0f);
        if (!i) on = std::max(on, 0.5f);  // anything left shows
        if (on <= 0) break;
        pen.Put(Get(pen, id + uint32_t(i), [&](Mesh& m, float aa) { Cell(m, cell(i), colour(i), true, aa); }), 0, 0, 0, 1, on * alpha);
    }
}

// a pen about the crosshair at x, y; r: the piece of the original's it stands for
Pen AimPen(float x, float y, const Rect& r) {
    Pen pen;
    pen.scale = kUnit * (r.w < 100 ? kSplitAim : 1.0f);
    pen.x = x, pen.y = y;
    pen.box = BoxOf(r);
    return pen;
}

void DrawCharge(const Rect& r, float v, float alpha) {
    Pen pen = AimPen(float(r.x) + float(r.w) / 2, float(r.y) + float(r.h) / 2, r);
    for (int lit = 0; lit < 2; lit++)
        for (int side = 0; side < 2; side++)
            for (int i = 0; i < 6; i++)
                pen.Put(Get(pen, kIdCharge + uint32_t(lit * 20 + side * 10 + i),
                            [&](Mesh& m, float aa) { ChargeMesh(m, aa, side, i, lit != 0); }),
                        0, 0, 0, 1, lit ? std::clamp(v * 6.0f - float(i), 0.0f, 1.0f) * alpha : 1.0f);
    pen.Flush();
}

void DrawFuse(const Rect& r, float v, float alpha) {
    Pen pen = AimPen(float(r.x) + float(r.w) / 2, float(r.y) + float(r.h) / 2, r);
    const int step = std::clamp(int(v * 100.0f + 0.5f), 1, 100);
    pen.Put(Get(pen, kIdFuse, [](Mesh& m, float aa) { FuseMesh(m, aa, 0); }));
    pen.Put(Get(pen, kIdFuse + uint32_t(step), [&](Mesh& m, float aa) { FuseMesh(m, aa, step); }), 0, 0, 0, 1, alpha);
    pen.Flush();
}

void DrawWeapon(Pen& pen, const Chosen& w, float alpha) {
    pen.Put(Get(pen, kIdWeapon + w.weapon, [&](Mesh& m, float aa) {
        Symbol(m, Move(WeaponSymbol(int(w.weapon)), 0, -7, 0.98f), kGold, aa);
    }), 0, 0, 0, 1, alpha);
    const uint32_t level = w.weapon == kLava ? 2 : w.level;  // the Lava Gun has one level, shown as the best
    for (uint32_t i = 0; i < 3; i++) {
        const bool lit = i <= level;
        pen.Put(Get(pen, kIdLevel + (lit ? 10 : 0) + i, [&](Mesh& m, float aa) {
            const Path bar = Box(-23.5f + 17 * float(i), 7.4f, -10.5f + 17 * float(i), 10.6f);
            if (lit) return Symbol(m, {Shape(bar)}, kGold, aa, 0.10f);
            Halo(m, bar, 0.7f, Rgb(0x000000, 0.6f), aa);
            Fill(m, bar, Rgb(0x54472A), aa);
        }));
    }
}

}  // namespace

// ---- the hooks

// Image: draw (thiscall, a plain ret)
bool MechAssaultHudImage(X86Context& ctx, uint8_t*) {
    if (!On()) return false;
    const uint32_t c = ctx.ecx;
    const Piece p = PieceOf(c);
    if (p == kNone || !Shown(ctx, c)) return false;
    const Rect r = RectOf(c);
    if (p == kWeaponBack) DrawGauge(r);
    if (p == kRadarBack) DrawRadar(r);
    if (p == kRadarView) DrawView();
    ctx.eax = 1;
    return true;
}

// Slider: draw
bool MechAssaultHudSlider(X86Context& ctx, uint8_t*) {
    if (!On()) return false;
    const uint32_t c = ctx.ecx, type = R32(c + 0xCC);
    if (type < 2 || type > 8 || !Shown(ctx, c)) return false;
    const float v = std::clamp(F32(c + 0xC0), 0.0f, 1.0f), alpha = Alpha128(G<int32_t>(c + 0xA4));
    ctx.eax = 1;
    if (v <= 0) return true;
    if (type == 5 || type == 8) {
        (type == 5 ? DrawCharge : DrawFuse)(RectOf(c), v, alpha);
        return true;
    }
    if (!g_gauge.set) return true;
    Pen& pen = g_gauge.pen;
    if (type == 2) {
        Cells(pen, kIdArmour, kArmourCells, v, alpha, ArmourCell, [](int) { return kArmour; });
    } else if (type == 4) {
        Cells(pen, kIdHeat, kHeatCells, v, alpha, HeatCell, [](int i) { return kHeat[i * 6 / kHeatCells]; });
    } else {
        const int arc = type == 3 ? 0 : type == 6 ? 1 : 2;
        Cells(pen, kIdArc + uint32_t(arc) * 10, kArcCells, v, alpha, [&](int i) { return ArcCell(arc, i); },
              [&](int) { return kArcLit[arc]; });
    }
    pen.Flush();
    return true;
}

// SpriteStat: draw
bool MechAssaultHudSprite(X86Context& ctx, uint8_t*) {
    if (!On()) return false;
    const uint32_t c = ctx.ecx, type = R32(c + 0xCC);
    if ((type != 3 && type != 5 && type != 6 && type != 7) || !Shown(ctx, c)) return false;
    if (g_gauge.set && G<uint8_t>(c + 0x104)) {
        const uint32_t mech = MechOf(ctx, R32(c + 0xC8));
        const float alpha = Alpha128(G<int32_t>(c + 0xA8));
        Pen& pen = g_gauge.pen;
        if (type == 3) {
            Chosen w;
            if (ChosenWeapon(ctx, mech, w)) DrawWeapon(pen, w, alpha);
        } else if (type == 7) {
            ctx.ecx = mech;
            const uint32_t barrels = mech ? kernel::CallGuest(ctx, FnBarrels(), {}) : 0;
            if (barrels >= 2 && barrels <= 9) Text(pen, "x" + std::to_string(barrels), 0, -25, 0.76f, alpha);
        } else {
            const uint32_t kind = type == 5 ? 0 : mech ? R32(mech + 0x1BC) : 0;
            if (type == 5 || (kind >= 1 && kind <= 4))
                pen.Put(Get(pen, kIdAbility + kind, [&](Mesh& m, float aa) { Symbol(m, AbilitySymbol(int(kind)), kGold, aa); }), -72,
                        type == 5 ? -26.0f : 42.0f, 0, 1, alpha);
        }
        pen.Flush();
    }
    ctx.eax = 1;
    return true;
}

// every text's draw: the HUD's ammo count (StatText, vtable 0x318968)
bool MechAssaultHudText(X86Context& ctx, uint8_t*) {
    const uint32_t c = ctx.ecx;
    if (R32(c) != VtStatText() || !On() || R32(c + 0x120) != 0 || !Shown(ctx, c)) return false;
    Chosen w;
    if (g_gauge.set && ChosenWeapon(ctx, MechOf(ctx, R32(c + 0x118)), w)) {
        Pen& pen = g_gauge.pen;
        ctx.ecx = w.loadout;
        const int32_t most = int32_t(kernel::CallGuest(ctx, FnAmmoMost(), {w.fire_class}));
        const int32_t left = int32_t(kernel::CallGuest(ctx, FnAmmoLeft(), {w.fire_class}));
        if (most > 0) {
            // running low blinks
            const bool low = float(left) <= 0.15f * float(most);
            const float t = float(R32(mechassault::Current().clock_ms) % 800) / 800.0f;
            char s[16];
            std::snprintf(s, sizeof(s), "%02d", std::clamp(left, 0, 9999));
            Text(pen, s, 0, 25, 1.0f, low ? 0.45f + 0.55f * std::fabs(2 * t - 1) : 1.0f);
        } else if (w.weapon != kLava) {  // endless
            pen.Put(Get(pen, kIdInfinity, InfinityMesh), 0, 25.4f);
        }
        pen.Flush();
    }
    ctx.eax = 1;
    return true;
}

// the targeting light: one lamp for single targeting, three for multiple
bool MechAssaultHudTargeting(X86Context& ctx, uint8_t*) {
    if (!On()) return false;
    const uint32_t c = ctx.ecx;
    if (!Shown(ctx, c)) return false;
    // the mode the player's targeting has now, as the game's own draw takes it
    uint32_t mode = G<uint8_t>(c + 0xCC);
    if (const uint32_t p = kernel::CallGuest(ctx, FnPlayer(), {R32(c + 0x94)}))
        if (const uint32_t t = R32(p + 0xF4)) G<uint8_t>(c + 0xCC) = uint8_t(mode = G<uint8_t>(t + 0xE4));
    if (g_gauge.set) {
        // red and gold by turns, half a second each, as the original's
        const bool three = mode == 1, red = (R32(mechassault::Current().clock_ms) + 250) / 500 % 2 != 0;
        Pen& pen = g_gauge.pen;
        pen.Put(Get(pen, kIdLamp + (red ? 10 : 0) + (three ? 1 : 0), [&](Mesh& m, float aa) {
            const Color col = red ? kLamp : kLampGold;
            if (!three) return Cell(m, {{-6, 46.2f}, {6, 46.2f}, {4.6f, 53.2f}, {-4.6f, 53.2f}}, col, true, aa);
            for (float a : {-10.2f, 0.0f, 10.2f}) Cell(m, Band(0, 0, 46.2f, 53.2f, 180 + a - 3.9f, 180 + a + 3.9f, 4), col, true, aa);
        }));
        pen.Flush();
    }
    ctx.eax = 1;
    return true;
}

// the compass, the direction marker and a flag game's direction marker (0xC51F0), their angle just worked out
bool MechAssaultHudCompass(X86Context& ctx, uint8_t*) {
    if (!On()) return false;
    const uint32_t c = ctx.esi, vt = R32(c);
    const float angle = F32(ctx.esp + 0x30) * 180.0f / kPi;
    const float alpha = Alpha128(G<uint8_t>(c + 0xC0));
    if (g_radar.set && G<uint8_t>(c + 0xC4)) {
        Pen& pen = g_radar.pen;
        if (vt == VtCompass()) {
            const float north = angle + 90.0f;
            const P n = Pol(0, 0, 49.4f, north);
            pen.Put(Get(pen, kIdNorth, [](Mesh& m, float aa) { Symbol(m, Glyph('N'), kGold, aa, 0.10f); }), n.x, n.y, north, 0.74f);
            for (float a : {90.0f, 180.0f, 270.0f})
                pen.Put(Get(pen, kIdPointer, [](Mesh& m, float aa) {
                    Symbol(m, {Shape(Path{Pol(0, 0, 54, -4.6f), Pol(0, 0, 54, 4.6f), Pol(0, 0, 44.6f, 0)})}, kGold, aa, 0.10f);
                }), 0, 0, north + a);
        } else {
            pen.Put(Get(pen, kIdDirection, [](Mesh& m, float aa) {
                Symbol(m, {Shape(Path{{0, -38.2f}, {7.2f, -33.2f}, {7.2f, -30.2f}, {0, -35}, {-7.2f, -30.2f}, {-7.2f, -33.2f}})}, kGoal,
                       aa, 0.2f);
            }), 0, 0, angle, 1, alpha);
        }
        pen.Flush();
    }
    return true;
}

// a radar contact: ebp its entry, esi the radar
bool MechAssaultHudContact(X86Context& ctx, uint8_t*) {
    if (!On()) return false;
    if (!g_radar.set) return true;
    const Rect at{G<int32_t>(ctx.esp + 0x38), G<int32_t>(ctx.esp + 0x3C), G<int32_t>(ctx.esp + 0x40), G<int32_t>(ctx.esp + 0x44)};
    const Rect scope = RectOf(ctx.esi);
    const uint32_t b = G<uint8_t>(ctx.esp + 0x14), g = G<uint8_t>(ctx.esp + 0x15), r = G<uint8_t>(ctx.esp + 0x16);
    const float fade = Alpha128(G<uint8_t>(ctx.esp + 0x17));
    // its kind, by which of the radar's seven pictures it has: a friendly 'Mech, an objective, a friend and an enemy on
    // the ground, an enemy 'Mech, an enemy and a friend in the air
    static const int kKind[7] = {0, 1, 2, 2, 0, 3, 3};
    const uint32_t sprite = R32(ctx.ebp + 0x20);
    int kind = 0;
    for (uint32_t i = 0; i < 7; i++)
        if (sprite && R32(ctx.esi + 0xAC + 0x20 * i) == sprite) {
            kind = kKind[i];
            break;
        }
    const int colour = b > r ? 1 : 2 * g > r ? 2 : 0;
    Pen& pen = g_radar.pen;
    // from the scope's middle, as far as the game puts it, kept inside the rim
    float x = (float(at.x) + float(at.w) / 2 - float(scope.x) - float(scope.w) / 2) / pen.scale;
    float y = (float(at.y) + float(at.h) / 2 - float(scope.y) - float(scope.h) / 2) / pen.scale;
    const float d = std::hypot(x, y);
    if (d > 35.0f) x *= 35.0f / d, y *= 35.0f / d;
    pen.Put(Get(pen, kIdBlip + uint32_t(colour * 10 + kind), [&](Mesh& m, float aa) { BlipMesh(m, aa, kind, colour); }), x, y, 0, 1,
            fade);  // to nothing between the radar's pulses, as the original's
    pen.Flush();
    return true;
}

// PowerupIcon (0xA9C40), past its fade: esi the component, its picture at +0xC0, the fade at [esp+0x10]
bool MechAssaultHudSalvage(X86Context& ctx, uint8_t*) {
    if (!On() || !g_gauge.set) return false;
    const uint32_t c = ctx.esi, picture = R32(c + 0xC0);
    const int kind = picture ? SalvageOf(R32(picture + 0x18)) : -1;
    if (kind < 0) return false;
    const Rect r = RectOf(c);
    Pen& pen = g_gauge.pen;
    pen.Put(Get(pen, kIdSalvage + uint32_t(kind), [&](Mesh& m, float aa) { SalvageMesh(m, aa, kind); }),
            (float(r.x) + float(r.w) / 2 - pen.x) / pen.scale, (float(r.y) + float(r.h) / 2 - pen.y) / pen.scale, 0,
            float(r.w) * 0.84f / (30 * pen.scale), F32(ctx.esp + 0x10));
    pen.Flush();
    return true;
}

// the crosshair (0x1B2860), once it knows its colour: esi the crosshair (in the 'Mech's targeting, +0x168, whose 'Mech is
// at +0x1C), ebp the state (2 over an enemy, 3 over a friend)
bool MechAssaultHudCrosshair(X86Context& ctx, uint8_t*) {
    if (!On()) return false;
    Chosen w;
    if (!ChosenWeapon(ctx, R32(ctx.esi - 0x168 + 0x1C), w)) return false;
    const uint32_t at = R32(ctx.esp + 0x18);
    const float x = F32(at), y = F32(at + 4), ready = F32(ctx.esp + 0x24);
    const int state = ctx.ebp == 2 ? 2 : ctx.ebp == 3 ? 3 : 0;
    // half the size with more than one player here, as the game picks its smaller pictures
    const float half = kernel::CallGuest(ctx, FnPlayers(), {}) > 1 ? 32.0f : 64.0f;
    Pen pen = AimPen(x, y, {int32_t(x - half), int32_t(y - half), int32_t(2 * half), int32_t(2 * half)});
    pen.Put(Get(pen, kIdAim + w.weapon * 10 + uint32_t(state), [&](Mesh& m, float aa) { AimMesh(m, aa, int(w.weapon), state); }), 0, 0,
            0, 1, ready < 1.0f ? 0.25f + 0.5f * std::max(ready, 0.0f) : 1.0f);
    pen.Flush();
    ctx.ebx = 1;  // drawn
    return true;
}
