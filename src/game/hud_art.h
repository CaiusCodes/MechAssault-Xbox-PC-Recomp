// mechassault-recomp: the Remastered HUD's artwork (src/game/hud_remaster.cpp), as shapes (src/game/hud_mesh.h): the
// port's own drawings, none of them taken or traced from the game's pictures. Design units: the design was drawn over a
// 1171 wide 16:9 picture of the game; each piece is about its own middle, y downward.
#pragma once
#include "game/hud_mesh.h"

namespace hudart {
using namespace hudmesh;

// ---- colours

constexpr Color kGold = Rgb(0xD4B65C);          // symbols, figures, compass
constexpr Color kPanel = Rgb(0x1D1C1A, 0.73f);  // as see-through as the original's (187 of 255)
constexpr Color kDial = Rgb(0x100F0E, 0.73f);
constexpr Color kArmour = Rgb(0x49A94D), kArmourOff = Rgb(0x20402A);
constexpr Color kHeat[6] = {Rgb(0xE0A640), Rgb(0xDC9234), Rgb(0xD2782E), Rgb(0xC85F24), Rgb(0xBE471F), Rgb(0xB02E1D)};
constexpr Color kHeatOff = Rgb(0x3E2018);
constexpr Color kArcLit[3] = {Rgb(0x3988AE), Rgb(0x8B3892), Rgb(0xC0342D)};
constexpr Color kArcOff[3] = {Rgb(0x1B323B), Rgb(0x301A33), Rgb(0x3A1816)};
constexpr Color kLamp = Rgb(0xF73D29), kLampGold = Rgb(0xC9A44C);
constexpr Color kAimIdle = Rgb(0xE4C462), kAimHot = Rgb(0xFF4A2C), kAimAlly = Rgb(0x5AA8E8);
constexpr Color kFoe = Rgb(0xE3301F), kFriend = Rgb(0x4A9BE0), kGoal = Rgb(0xE6C45C);

// ---- finishes

// a gold line with a round section, lit from the upper left; pass 0 is its dark bed, drawn for all lines first
inline void Bead(Mesh& m, const Path& p, bool closed, float w, float aa, int pass) {
    const float h = w / 2;
    if (!pass) {
        const float d = h + 1.1f;
        Ribbon(m, p, closed, {-d - aa, -d, d, d + aa},
               [&](float o, P) { return Rgb(0x070605, std::fabs(o) > d + 0.01f ? 0.0f : 0.86f); });
        return;
    }
    std::vector<float> stops{-h - aa / 2};
    const float core = std::max(h - aa / 2, h * 0.3f);
    for (int i = -3; i <= 3; i++) stops.push_back(core * float(i) / 3.0f);
    stops.push_back(h + aa / 2);
    Ribbon(m, p, closed, stops, [&](float o, P n) {
        const float t = std::clamp(o / h, -1.0f, 1.0f) * 0.94f;
        const float light = std::max(0.0f, -0.414f * n.x * t - 0.663f * n.y * t + 0.621f * std::sqrt(1.0f - t * t));
        const float v = (36.0f + 190.0f * light + 130.0f * std::max(0.0f, light - 0.75f)) / 255.0f;
        return Color{v * 1.02f, v * 0.875f, v * 0.44f, std::fabs(o) > h ? 0.0f : 1.0f};
    });
}

// a symbol: the dark edges of all its parts first, so parts that touch stay whole, then the parts
inline void Symbol(Mesh& m, const Shapes& s, const Color& c, float aa, float glow = 0.13f, float edge = 0.8f) {
    for (const Shape& i : s) Halo(m, i, edge, Rgb(0x000000, 0.8f), aa);
    if (glow > 0)
        for (const Shape& i : s) Halo(m, i, 2.6f, c.With(glow), aa, true);
    for (const Shape& i : s) Fill(m, i, c, aa, 0.35f, c.Times(0.84f));
}

// a bar's cell: a lit one has a soft rim and a faint glow
inline void Cell(Mesh& m, const Path& p, const Color& c, bool lit, float aa) {
    if (p.size() < 3) return;
    if (lit) Halo(m, p, 2.4f, c.With(0.15f), aa, true);
    Fill(m, p, lit ? c : c.With(0.86f), aa, lit ? 1.0f : 0.0f, c.Times(0.76f));
}

// ---- figures: strokes on a 6 x 10 cell with cut corners

inline Shapes Glyph(char c) {
    constexpr float k = 1.7f, w = 1.9f;
    const Path zero = {{-3, -5 + k}, {-3 + k, -5}, {3 - k, -5}, {3, -5 + k}, {3, 5 - k}, {3 - k, 5}, {-3 + k, 5}, {-3, 5 - k}};
    const Path six = {{2.7f, -5}, {-3 + k, -5}, {-3, -5 + k}, {-3, 5 - k}, {-3 + k, 5}, {3 - k, 5},
                      {3, 5 - k}, {3, -0.9f + k}, {3 - k, -0.9f}, {-2.6f, -0.9f}};
    switch (c) {
        case '0': return {Stroke(zero, w, true)};
        case '1': return {Stroke({{-2.2f, -2.9f}, {0.4f, -5}, {0.4f, 5.9f}}, w)};
        case '2':
            return {Stroke({{-3, -2.7f}, {-3, -5 + k}, {-3 + k, -5}, {3 - k, -5}, {3, -5 + k}, {3, -1.5f}, {-3, 3.4f}, {-3, 5}, {3.6f, 5}}, w)};
        case '3':
            return {Stroke({{-3, -5 + k}, {-3 + k, -5}, {3 - k, -5}, {3, -5 + k}, {3, -1.3f}, {1.7f, 0}, {3, 1.3f}, {3, 5 - k},
                            {3 - k, 5}, {-3 + k, 5}, {-3, 5 - k}}, w),
                    Line(-1.4f, 0, 1.9f, 0, w)};
        case '4': return {Stroke({{0.6f, -5.6f}, {-3.2f, 1.9f}, {4, 1.9f}}, w), Line(1.7f, -1.2f, 1.7f, 5.9f, w)};
        case '5':
            return {Stroke({{3.2f, -5}, {-2.8f, -5}, {-2.8f, -0.9f}, {3 - k, -0.9f}, {3, -0.9f + k}, {3, 5 - k}, {3 - k, 5},
                            {-3 + k, 5}, {-3, 5 - k}}, w)};
        case '6': return {Stroke(six, w)};
        case '7': return {Stroke({{-3.4f, -5}, {3, -5}, {3, -3.6f}, {-0.9f, 5.7f}}, w)};
        case '8': return {Stroke(zero, w, true), Line(-3, 0, 3, 0, w)};
        case '9': return {Stroke(Move(six, 0, 0, 1, 180), w)};
        case 'x': return {Line(-2.5f, -0.4f, 2.5f, 5.6f, w), Line(2.5f, -0.4f, -2.5f, 5.6f, w)};
        case 'N': return {Line(-3, -5.9f, -3, 5.9f, w), Line(3, -5.9f, 3, 5.9f, w), Stroke({{-3, -5}, {3, 5}}, w)};
        default: return {};
    }
}
inline float Advance(char c) { return c == '1' ? 6.6f : c == 'x' ? 8.0f : 8.8f; }

// ---- symbols, about 52 x 15 units. The weapons in the game's order (a weapon group's barrel class, +0x9C)

enum Weapon { kAutocannon, kCrossbow, kGauss, kJavelin, kLaser, kMachineGun, kPpc, kPulseLaser, kWarhammer, kLava, kWeapons };

inline Path Dash(float x0, float x1, float y, float w) { return Box(x0, y - w / 2, x1, y + w / 2); }

inline Shapes WeaponSymbol(int k) {
    Shapes s;
    switch (k) {
        case kMachineGun:
            for (P a : {P{0, -5.6f}, P{11, 0}, P{0, 5.6f}}) {
                const float x = a.x, y = a.y;
                s.push_back(Path{{-22 + x, y - 1.7f}, {-4 + x, y - 1.7f}, {3 + x, y}, {-4 + x, y + 1.7f}, {-22 + x, y + 1.7f}});
                s.push_back(Box(-27 + x, y - 1.7f, -24.4f + x, y + 1.7f));
            }
            break;
        case kAutocannon:
            s = {Path{{-6, -6}, {6, -6}, {15, -3.8f}, {22, 0}, {15, 3.8f}, {6, 6}, {-6, 6}}, Box(-10.4f, -6, -8, 6),
                 Box(-22, -6, -12.4f, 6), Box(-26, -7.2f, -24, 7.2f)};
            break;
        case kGauss:
            s = {Path{{-8, -2.4f}, {8, -2.4f}, {17, 0}, {8, 2.4f}, {-8, 2.4f}}, Dash(-26, 20, -6.6f, 1.5f),
                 Dash(-26, 20, 6.6f, 1.5f), Dash(-22, -12, 0, 1.5f)};
            for (float x : {-22.0f, -14.0f, -6.0f, 2.0f, 10.0f}) {
                s.push_back(Box(x, -5.9f, x + 1.6f, -4));
                s.push_back(Box(x, 4, x + 1.6f, 5.9f));
            }
            break;
        case kLaser:
            s = {Ring(-20, 0, 4.4f, 6.4f, 28), Disc(-20, 0, 1.8f, 16), Dash(-12, 27, 0, 2.6f), Dash(-8, 6, -4.4f, 1.1f),
                 Dash(-8, 6, 4.4f, 1.1f)};
            break;
        case kPulseLaser:
            s = {Path{{-27, -3}, {-20, -3}, {-17, 0}, {-20, 3}, {-27, 3}, {-24, 0}},
                 Path{{-14.6f, -3}, {-3, -3}, {0, 0}, {-3, 3}, {-14.6f, 3}, {-11.6f, 0}},
                 Path{{2.4f, -3}, {21, -3}, {27, 0}, {21, 3}, {2.4f, 3}, {5.4f, 0}}};
            break;
        case kCrossbow:
            for (P a : {P{8, -4.2f}, P{-1, 4.2f}}) {
                const float x = a.x, y = a.y;
                s.push_back(Path{{-10 + x, y - 2.5f}, {4 + x, y - 2.5f}, {11 + x, y}, {4 + x, y + 2.5f}, {-10 + x, y + 2.5f}});
                s.push_back(Path{{-16 + x, y - 4}, {-12 + x, y - 2.4f}, {-12 + x, y + 2.4f}, {-16 + x, y + 4}, {-14.4f + x, y}});
                s.push_back(Dash(-24 + x, -18 + x, y, 1.2f));
            }
            break;
        case kJavelin:
            s.push_back(Path{{-13, -2.3f}, {-3.4f, -2.3f}, {-5.6f, -5.8f}, {-3, -5.8f}, {2, -2.3f}, {16, -2.3f}, {27, 0},
                             {16, 2.3f}, {2, 2.3f}, {-3, 5.8f}, {-5.6f, 5.8f}, {-3.4f, 2.3f}, {-13, 2.3f}, {-19, 6.4f},
                             {-24, 6.4f}, {-20, 0}, {-24, -6.4f}, {-19, -6.4f}});
            break;
        case kWarhammer:
            s = {Shape(Path{{-10, -5.4f}, {12, -5.4f}, {20, -2.8f}, {20, 2.8f}, {12, 5.4f}, {-10, 5.4f}}, Box(-4, -1.1f, 10, 1.1f)),
                 Box(21.8f, -1.4f, 26, 1.4f), Box(-14.6f, -5.4f, -11.8f, 5.4f),
                 Path{{-24, -7.6f}, {-16.4f, -5.4f}, {-16.4f, 5.4f}, {-24, 7.6f}}};
            break;
        case kPpc:
            s = {Ring(-15, 0, 5.3f, 7.4f, 28), Disc(-15, 0, 2.8f, 18),
                 Stroke({{-6, -2.6f}, {2, -6}, {6, -1.2f}, {14, -4.4f}, {26, -0.6f}}, 1.9f),
                 Stroke({{-6.4f, 3}, {0, 5.6f}, {5, 1.8f}, {12, 4.8f}, {19, 2.4f}}, 1.4f)};
            break;
        case kLava:
            s = {Shape(Path{{27, 0}, {12, -3.2f}, {2, -6.6f}, {-6, -6.4f}, {-11, -2.8f}, {-11, 2.8f}, {-6, 6.4f}, {2, 6.6f}, {12, 3.2f}},
                       Path{{8, 0}, {0, -2.2f}, {-5, -1.6f}, {-5, 1.6f}, {0, 2.2f}}),
                 Disc(-17, -3.6f, 2.3f, 16), Disc(-22, 2, 1.7f, 14), Disc(-16, 4.4f, 1.3f, 12)};
            break;
        default: break;
    }
    return s;
}

// 0 jump jets; then the defences by the 'Mech's kind (+0x1BC): 1 shield, 2 null signature, 3 flares, 4 target jammer
inline Shapes AbilitySymbol(int k) {
    Shapes s;
    switch (k) {
        case 0:
            return {Path{{0, -8}, {6.4f, -0.6f}, {2.6f, -0.6f}, {2.6f, 3}, {-2.6f, 3}, {-2.6f, -0.6f}, {-6.4f, -0.6f}},
                    Box(-4, 5, -2.6f, 9), Box(-0.7f, 5, 0.7f, 10.5f), Box(2.6f, 5, 4, 9)};
        case 1:
            return {Shape(Path{{-6.6f, -7}, {0, -9}, {6.6f, -7}, {6.2f, 2}, {0, 8.6f}, {-6.2f, 2}},
                          Path{{-4.6f, -5.4f}, {0, -6.9f}, {4.6f, -5.4f}, {4.3f, 1.2f}, {0, 6}, {-4.3f, 1.2f}}),
                    Path{{0, -4}, {2, 0}, {0, 3.6f}, {-2, 0}}};
        case 2:
            return {Band(0, 0, 7.2f, 9.2f, -150, -30), Band(0, 0, 7.2f, 9.2f, 30, 150), Band(0, 0, 3.4f, 5, -60, 60),
                    Band(0, 0, 3.4f, 5, 120, 240), Line(-8.6f, 8.6f, 8.6f, -8.6f, 1.7f)};
        case 3:
            s = {Path{{-1.4f, -9}, {1.4f, -9}, {1.4f, -3}, {-1.4f, -3}}, Path{{0, -1.6f}, {4.4f, 9}, {-4.4f, 9}}};
            for (float r : {-55.0f, 55.0f, -100.0f, 100.0f}) s.push_back(Move(Box(-1.1f, -9.4f, 1.1f, -3.4f), 0, 0, 1, r));
            return s;
        case 4:
            for (float a : {0.0f, 90.0f, 180.0f, 270.0f}) s.push_back(Band(0, 0, 8, 9.6f, a - 32, a + 32));
            s.push_back(Stroke({{-5.6f, 0.2f}, {-2.2f, -2.6f}, {1.4f, 2.8f}, {5.6f, -0.2f}}, 1.8f));
            return s;
        default: return s;
    }
}

// the salvage a 'Mech carries: 0 armour, 1 ballistic, 2 energy, 3 missile
inline void SalvageMesh(Mesh& m, float aa, int kind) {
    static const Color kBack[4] = {Rgb(0x2C8A34), Rgb(0xC07A1C), Rgb(0x2460A8), Rgb(0xA02420)};
    const Path tile = Box(-15, -15, 15, 15, 3, 3, 3, 3);
    Halo(m, tile, 1.2f, Rgb(0x000000, 0.9f), aa);
    Fill(m, tile, kBack[kind], aa, 2.0f, kBack[kind].Times(0.7f));
    Bead(m, Box(-14.4f, -14.4f, 14.4f, 14.4f, 3, 3, 3, 3), true, 1.6f, aa, 1);
    Shapes s;
    switch (kind) {
        case 0:
            s = {Shape(Path{{-7, -7.6f}, {0, -9.6f}, {7, -7.6f}, {6.6f, 2}, {0, 9}, {-6.6f, 2}},
                       Path{{-1.4f, -5}, {1.4f, -5}, {1.4f, -1.7f}, {4.4f, -1.7f}, {4.4f, 1.1f}, {1.4f, 1.1f}, {1.4f, 4.4f},
                            {-1.4f, 4.4f}, {-1.4f, 1.1f}, {-4.4f, 1.1f}, {-4.4f, -1.7f}, {-1.4f, -1.7f}})};
            break;
        case 1:
            s = Move(Shapes{Path{{-3.6f, 4.4f}, {-3.6f, -2}, {0, -9}, {3.6f, -2}, {3.6f, 4.4f}}, Box(-3.6f, 5.8f, 3.6f, 8)}, 0, 0, 1, 40);
            break;
        case 2: s.push_back(Path{{2.4f, -9.6f}, {-6, 1.4f}, {-1, 1.4f}, {-2.8f, 9.6f}, {6, -2.2f}, {1, -2.2f}}); break;
        default: s = Move(WeaponSymbol(kJavelin), 0, 0, 0.40f, -45); break;
    }
    s = Move(s, 0, 0, 1.12f);
    for (const Shape& i : s) Halo(m, i, 0.8f, Rgb(0x000000, 0.5f), aa);
    for (const Shape& i : s) Fill(m, i, Rgb(0xF0E8D0), aa);
}

// ---- the gauge: a dial with a heat column and a taller armour column, about the dial's middle

constexpr float kFrame = 2.3f;               // the gold frame's width
constexpr float kInset = kFrame / 2 + 1.7f;  // cells keep this far inside it
constexpr float kDialOut = 57.5f, kDialIn = 41.0f;
constexpr int kArmourCells = 21, kHeatCells = 13, kArcCells = 6;

inline Path GaugeOutline() {
    const float y15 = -std::sqrt(kDialOut * kDialOut - 15.0f * 15.0f);
    Path p{{kDialOut, 0}, {kDialOut, -164}, {50.5f, -171}, {21, -171}, {16, -166}, {16, -134}, {-10, -134}, {-15, -129}, {-15, y15}};
    const float a0 = std::atan2(-15.0f, -y15) * 180.0f / kPi;  // round the left and the bottom, back to the right
    const Path arc = Arc(0, 0, kDialOut, a0, -270, 72);
    p.insert(p.end(), arc.begin() + 1, arc.end() - 1);
    return p;
}

inline void GaugeMesh(Mesh& m, float aa) {
    const Path outline = GaugeOutline(), dial = Disc(0, 0, kDialIn, 72);
    Halo(m, outline, 4.2f, Rgb(0x000000, 0.42f), aa, true);
    Fill(m, Shape(outline, dial), kPanel, aa);
    Fill(m, dial, kDial, aa);
    const float in16 = -std::sqrt(kDialIn * kDialIn - 256.0f), in15 = -std::sqrt(kDialIn * kDialIn - 225.0f);
    const std::vector<Path> bars = {{{16, -134}, {16, in16}}, {{-15, -56}, {-15, in15}}, {{-kDialOut, 0}, {-kDialIn, 0}},
                                    {{kDialIn, 0}, {kDialOut, 0}}};
    for (int pass = 0; pass < 2; pass++) {
        for (const Path& b : bars) Bead(m, b, false, kFrame, aa, pass);
        Bead(m, outline, true, kFrame, aa, pass);
        Bead(m, dial, true, kFrame, aa, pass);
    }
}

// cells from the bottom up; a column's side toward the dial follows its rim
inline Path ArmourCell(int i) {
    const float r = kDialIn + kInset, left = 16 + kInset, right = kDialOut - kInset, top = -171 + kInset;
    const float h = -top / kArmourCells, y1 = -float(i) * h - 0.4f, y0 = -float(i + 1) * h + 1.2f;
    Path p{{right, y0}, {right, y1}};
    for (int k = 0; k <= 6; k++) {
        const float y = y1 + (y0 - y1) * float(k) / 6.0f;
        const float x = std::fabs(y) < r ? std::sqrt(r * r - y * y) : 0;
        p.push_back({std::max(left, x), y});
    }
    // inside the column's cut corners, right (x - y at most 221.5) and left (-x - y at most 150)
    const float d = kInset * std::sqrt(2.0f);
    p = Clip(p, 1, -1, 50.5f + 171 - d);
    return Clip(p, -1, -1, 171 - 21 - d);
}
inline Path HeatCell(int i) {
    const float r = kDialIn + kInset, left = -15 + kInset, right = 16 - kInset, top = -134 + kInset, bottom = -40.94f;
    const float h = (bottom - top) / kHeatCells, y1 = bottom - float(i) * h, y0 = bottom - float(i + 1) * h + 1.6f;
    Path p{{left, y0}, {right, y0}};
    for (int k = 0; k <= 8; k++) {
        const float x = right + (left - right) * float(k) / 8.0f;
        p.push_back({x, std::max(y0, std::min(y1, -std::sqrt(r * r - x * x)))});
    }
    return Clip(p, -1, -1, 10 + 134 - kInset * std::sqrt(2.0f));
}
// arc 0 jump jets (up the left), 1 defence (down the left), 2 reload (down the right)
inline Path ArcCell(int arc, int i) {
    static const float kFrom[3] = {-86, -94, 94}, kTo[3] = {-20, -163, 163};
    const float step = (kTo[arc] - kFrom[arc]) / kArcCells, gap = step > 0 ? 0.9f : -0.9f;
    Path p = Band(0, 0, 45.6f, 54.0f, kFrom[arc] + step * float(i) + gap, kFrom[arc] + step * float(i + 1) - gap, 6);
    return arc == 0 ? Clip(p, 1, 0, -15 - kInset) : p;
}

// an endless weapon's ammo
inline void InfinityMesh(Mesh& m, float aa) {
    Path loop;
    for (int i = 0; i < 72; i++) {
        const float a = 2 * kPi * float(i) / 72, q = 1 + std::sin(a) * std::sin(a);
        loop.push_back({11.6f * std::cos(a) / q, 14.9f * std::sin(a) * std::cos(a) / q});
    }
    for (int pass = 0; pass < 2; pass++) {
        const float half = pass ? 1.6f : 2.4f;
        const Color c = pass ? kGold : Rgb(0x000000, 0.8f);
        const float in = std::max(half - aa / 2, 0.1f), out = half + aa / 2;
        Ribbon(m, loop, true, {-out, -in, in, out}, [=](float o, P) { return std::fabs(o) > half ? c.With(0) : c; });
    }
}

// ---- crosshairs: one family of thin curved brackets, a different pair for each weapon

inline Shapes AimShapes(int k) {
    constexpr float w = 1.5f;
    Shapes s;
    auto arc = [&](float r, float side, float from, float to, float v = w) {
        s.push_back(Band(0, 0, r - v / 2, r + v / 2, side * 90 + from, side * 90 + to, 18));
    };
    auto line = [&](float x0, float y0, float x1, float y1, float v = w) { s.push_back(Line(x0, y0, x1, y1, v)); };
    auto tick = [&](float deg, float r0, float r1, float v = w) {
        const P a = Pol(0, 0, r0, deg), b = Pol(0, 0, r1, deg);
        line(a.x, a.y, b.x, b.y, v);
    };
    for (float m : {-1.0f, 1.0f}) {
        auto path = [&](Path p) {
            for (P& q : p) q.x *= m;
            s.push_back(Stroke(p, w));
        };
        // an arc whose ends kick outward, as one line: its radius, half its angle, and the kicks' far ends
        auto bracket = [&](float r, float half, float kx, float ky) {
            Path p{{kx, -ky}};
            const Path a = Arc(0, 0, r, 90 - half, 90 + half, 22);
            p.insert(p.end(), a.begin(), a.end());
            p.push_back({kx, ky});
            path(p);
        };
        switch (k) {
            case kPulseLaser:
                bracket(41, 30, 41, 30);
                line(m * 41, 0, m * 36, 0);
                break;
            case kLaser:
                bracket(37, 34, 35.4f, 28);
                arc(41, m, -12, 12);
                line(m * 37, 0, m * 30, 0);
                break;
            case kPpc:
                bracket(33, 38, 30, 26);
                line(m * 33, 0, m * 28, 0);
                break;
            case kMachineGun:
                arc(42, m, -38, -10);
                arc(42, m, 10, 38);
                line(m * 46, 0, m * 38, 0);
                break;
            case kAutocannon:
                arc(33, m, -58, 58, 2.4f);
                line(m * 33, 0, m * 42, 0);
                break;
            case kGauss:
                line(m * 46, 0, m * 14, 0, 1.2f);
                line(m * 24, -3, m * 24, 3, 1.2f);
                line(m * 34, -4.4f, m * 34, 4.4f, 1.2f);
                arc(31, m, -58, -34);
                arc(31, m, 34, 58);
                break;
            case kCrossbow:
                path({{29, -33}, {38, -26}, {38, 26}, {29, 33}});
                s.push_back(Path{{m * 38, -3.4f}, {m * 32, 0}, {m * 38, 3.4f}});
                break;
            case kJavelin:
                path({{31, -37}, {42, -29}, {42, 29}, {31, 37}});
                for (float y : {-14.0f, 0.0f, 14.0f}) path({{39, y - 4}, {35, y}, {39, y + 4}});
                break;
            case kWarhammer:
                path({{29, -33}, {38, -26}, {38, 26}, {29, 33}});
                line(m * 33.6f, -17, m * 33.6f, 17, 2.6f);
                break;
            default:  // the Lava Gun
                arc(36, m, -74, 74);
                for (float q : {-54.0f, -18.0f, 18.0f, 54.0f}) arc(41.4f, m, q - 9, q + 9, 4.6f);
                break;
        }
    }
    if (k == kLaser) tick(0, 30, 37), tick(180, 30, 37);
    if (k == kMachineGun) tick(0, 38, 46), tick(180, 38, 46);
    if (k == kAutocannon) tick(0, 28, 33), tick(180, 28, 33);
    if (k == kGauss) {
        tick(180, 14, 40, 1.2f);
        line(-5, 20, 5, 20, 1.2f);
        line(-3.4f, 28, 3.4f, 28, 1.2f);
        line(-2, 36, 2, 36, 1.2f);
        tick(0, 24, 34, 1.2f);
    }
    return s;
}

// state 2: over an enemy, a ring in the middle; 3: over a friend, a cross
inline void AimMesh(Mesh& m, float aa, int weapon, int state) {
    Shapes s = AimShapes(weapon);
    if (state == 2) {
        s.push_back(Ring(0, 0, 2.4f, 5, 28));
    } else if (state == 3) {
        s.push_back(Line(-4.6f, -4.6f, 4.6f, 4.6f, 2));
        s.push_back(Line(-4.6f, 4.6f, 4.6f, -4.6f, 2));
    } else {
        s.push_back(Disc(0, 0, 1.7f, 18));
    }
    const Color c = state == 2 ? kAimHot : state == 3 ? kAimAlly : kAimIdle;
    for (const Shape& i : s) Halo(m, i, 0.7f, Rgb(0x000000, 0.5f), aa);
    for (const Shape& i : s) Halo(m, i, 2.4f, c.With(0.10f), aa, true);
    for (const Shape& i : s) Fill(m, i, c, aa);
}

// a charging PPC: six steps up each side of the crosshair
inline void ChargeMesh(Mesh& m, float aa, int side, int i, bool lit) {
    const float s = side ? 1.0f : -1.0f;
    const Path p = Band(0, 0, 37, 41.6f, s * (150 - 20 * float(i)), s * (133 - 20 * float(i)), 6);
    if (lit) {
        Halo(m, p, 3.0f, Rgb(0x5A80FF, 0.30f), aa, true);
        Fill(m, p, Rgb(0x7898FA), aa);
    } else {
        Halo(m, p, 0.7f, Rgb(0x000000, 0.55f), aa);
        Fill(m, p, Rgb(0x2A2F3A, 0.8f), aa);
    }
}

// a Warhammer's fuse: a small dial under the crosshair's middle, step 0 (its empty ring) to 100
inline void FuseMesh(Mesh& m, float aa, int step) {
    const Shape ring = Ring(0, 43, 7.3f, 9.5f, 40);
    if (!step) {
        Halo(m, ring, 0.7f, Rgb(0x000000, 0.6f), aa);
        Fill(m, ring, Rgb(0x3A3626, 0.9f), aa);
        return;
    }
    const float a = 3.6f * float(step);
    const P e = Pol(0, 43, 5.6f, a);
    Fill(m, Line(0, 43, e.x, e.y, 1.3f), kAimIdle, aa);
    Fill(m, step >= 100 ? ring : Shape(Band(0, 43, 7.3f, 9.5f, 0, a, 2 + step / 3)), kAimIdle, aa);
}

// ---- the radar

constexpr float kScopeOut = 58, kScopeIn = 41;

inline void RadarMesh(Mesh& m, float aa) {
    const Path outer = Disc(0, 0, kScopeOut, 88), inner = Disc(0, 0, kScopeIn, 72);
    Halo(m, outer, 4.2f, Rgb(0x000000, 0.42f), aa, true);
    Fill(m, Shape(outer, inner), kPanel, aa);
    Fill(m, inner, kDial, aa);
    for (int pass = 0; pass < 2; pass++) {
        Bead(m, outer, true, 2.5f, aa, pass);
        Bead(m, inner, true, 2.3f, aa, pass);
    }
}
// what the 'Mech sees, 22.5 degrees each side of ahead, fading toward the rim
inline void ConeMesh(Mesh& m, float aa) {
    const float r = kScopeIn - kFrame / 2 - 1.0f;
    const uint32_t near_ = Pack(Rgb(0xC0A060, 0.36f)), far_ = Pack(Rgb(0xC0A060, 0.20f));
    const Path a = Arc(0, 0, r, -22.5f, 22.5f, 16);
    for (size_t i = 0; i + 1 < a.size(); i++) m.Tri({0, 0}, a[i], a[i + 1], near_, far_, far_);
    for (float s : {-22.5f, 22.5f}) {
        const P e = Pol(0, 0, r, s);
        Fill(m, Line(0, 0, e.x, e.y, 0.7f), Rgb(0xD0B070, 0.55f), aa);
    }
}

// a contact: 0 a 'Mech, 1 an objective, 2 on the ground, 3 in the air; colour 0 an enemy, 1 a friend, 2 an objective
inline void BlipMesh(Mesh& m, float aa, int kind, int colour) {
    Shape s(Path{{0, -5}, {4.6f, 3.4f}, {-4.6f, 3.4f}});
    if (kind == 1) s = Shape(Path{{0, -5.4f}, {4.6f, 0}, {0, 5.4f}, {-4.6f, 0}}, Path{{0, -2.2f}, {1.9f, 0}, {0, 2.2f}, {-1.9f, 0}});
    if (kind == 2) s = Shape(Box(-2.8f, -2.8f, 2.8f, 2.8f));
    if (kind == 3) s = Shape(Path{{0, -4.6f}, {6, 2.6f}, {3, 2.6f}, {0, -0.8f}, {-3, 2.6f}, {-6, 2.6f}});
    Symbol(m, {s}, colour == 1 ? kFriend : colour == 2 ? kGoal : kFoe, aa, 0.2f);
}

}  // namespace hudart
