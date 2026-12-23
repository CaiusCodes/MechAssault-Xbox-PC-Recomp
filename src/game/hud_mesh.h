// mechassault-recomp: a small shape builder for the Remastered HUD (src/game/hud_remaster.cpp): filled outlines, strokes
// and shaded lines as triangles with one pixel wide soft edges, so the HUD is sharp at any resolution and the port ships
// no pictures for it. Shapes are made in design units and kept; a Pen places them in the game's picture (gpu/shapes.h).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <unordered_map>
#include <vector>

namespace hudmesh {

struct P {
    float x, y;
};
using Path = std::vector<P>;

struct Color {
    float r, g, b, a;
    Color With(float alpha) const { return {r, g, b, alpha}; }
    Color Times(float k) const { return {r * k, g * k, b * k, a}; }
};
constexpr Color Rgb(uint32_t hex, float a = 1.0f) {
    return {float(hex >> 16 & 0xFF) / 255.0f, float(hex >> 8 & 0xFF) / 255.0f, float(hex & 0xFF) / 255.0f, a};
}
inline uint32_t Pack(const Color& c) {
    auto b = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return b(c.r) | b(c.g) << 8 | b(c.b) << 16 | b(c.a) << 24;
}

struct Vertex {
    float x, y;
    uint32_t rgba;
};
struct Mesh {
    std::vector<Vertex> v;
    void Tri(P a, P b, P c, uint32_t ca, uint32_t cb, uint32_t cc) {
        v.push_back({a.x, a.y, ca});
        v.push_back({b.x, b.y, cb});
        v.push_back({c.x, c.y, cc});
    }
    void Quad(P a, P b, P c, P d, uint32_t ca, uint32_t cb, uint32_t cc, uint32_t cd) {
        Tri(a, b, c, ca, cb, cc);
        Tri(a, c, d, ca, cc, cd);
    }
};

// an outline and the holes in it
struct Shape {
    Path outer;
    std::vector<Path> holes;
    Shape(Path p) : outer(std::move(p)) {}
    Shape(Path p, Path hole) : outer(std::move(p)) { holes.push_back(std::move(hole)); }
};
using Shapes = std::vector<Shape>;

// ---- outlines. Angles are degrees clockwise from straight up, y grows downward

constexpr float kPi = 3.14159265f;
inline P Pol(float cx, float cy, float r, float deg) {
    const float t = deg * kPi / 180.0f;
    return {cx + r * std::sin(t), cy - r * std::cos(t)};
}
// corners cut by c: top left, top right, bottom right, bottom left
inline Path Box(float x0, float y0, float x1, float y1, float tl = 0, float tr = 0, float br = 0, float bl = 0) {
    return {{x0, y0 + tl}, {x0 + tl, y0}, {x1 - tr, y0}, {x1, y0 + tr}, {x1, y1 - br}, {x1 - br, y1}, {x0 + bl, y1}, {x0, y1 - bl}};
}
inline Path Line(float x0, float y0, float x1, float y1, float w) {
    const float dx = x1 - x0, dy = y1 - y0, n = std::max(std::hypot(dx, dy), 1e-4f);
    const float a = -dy / n * w / 2, b = dx / n * w / 2;
    return {{x0 + a, y0 + b}, {x1 + a, y1 + b}, {x1 - a, y1 - b}, {x0 - a, y0 - b}};
}
inline Path Arc(float cx, float cy, float r, float a0, float a1, int n) {
    Path p;
    for (int i = 0; i <= n; i++) p.push_back(Pol(cx, cy, r, a0 + (a1 - a0) * float(i) / float(n)));
    return p;
}
inline Path Band(float cx, float cy, float r0, float r1, float a0, float a1, int n = 14) {
    Path p = Arc(cx, cy, r1, a0, a1, n);
    const Path q = Arc(cx, cy, r0, a1, a0, n);
    p.insert(p.end(), q.begin(), q.end());
    return p;
}
inline Path Disc(float cx, float cy, float r, int n = 40) {
    Path p = Arc(cx, cy, r, 0, 360, n);
    p.pop_back();
    return p;
}
inline Shape Ring(float cx, float cy, float r0, float r1, int n = 48) { return Shape(Disc(cx, cy, r1, n), Disc(cx, cy, r0, n)); }
inline Path Move(const Path& p, float x, float y, float k = 1, float deg = 0) {
    const float t = deg * kPi / 180.0f, c = std::cos(t), s = std::sin(t);
    Path o;
    for (const P& q : p) o.push_back({x + k * (c * q.x - s * q.y), y + k * (s * q.x + c * q.y)});
    return o;
}
inline Shapes Move(const Shapes& in, float x, float y, float k = 1, float deg = 0) {
    Shapes o;
    for (const Shape& s : in) {
        Shape m(Move(s.outer, x, y, k, deg));
        for (const Path& h : s.holes) m.holes.push_back(Move(h, x, y, k, deg));
        o.push_back(std::move(m));
    }
    return o;
}
inline void Add(Shapes& to, const Shapes& more) { to.insert(to.end(), more.begin(), more.end()); }

inline float Area(const Path& p) {
    float a = 0;
    for (size_t i = 0; i < p.size(); i++) {
        const P &s = p[i], &t = p[(i + 1) % p.size()];
        a += s.x * t.y - t.x * s.y;
    }
    return a / 2;
}
inline Path Clean(const Path& in, bool closed = true) {
    Path o;
    for (const P& p : in)
        if (o.empty() || std::hypot(p.x - o.back().x, p.y - o.back().y) > 1e-3f) o.push_back(p);
    while (closed && o.size() > 1 && std::hypot(o.front().x - o.back().x, o.front().y - o.back().y) <= 1e-3f) o.pop_back();
    return o;
}

// each point's way out of the outline, scaled so that moving by d along it moves both its edges by d (a sharp corner
// is held back); side: 1 out of the outline, -1 into it (the way out of the material round a hole)
inline Path Normals(const Path& p, bool closed, float side) {
    const size_t n = p.size();
    Path o(n);
    const float turn = (closed && Area(p) < 0 ? -1.0f : 1.0f) * side;
    auto edge = [&](size_t i, size_t j) {
        const float dx = p[j].x - p[i].x, dy = p[j].y - p[i].y, l = std::max(std::hypot(dx, dy), 1e-6f);
        return P{turn * dy / l, -turn * dx / l};
    };
    for (size_t i = 0; i < n; i++) {
        P a, b;
        if (closed) {
            a = edge((i + n - 1) % n, i), b = edge(i, (i + 1) % n);
        } else {
            a = i ? edge(i - 1, i) : edge(0, 1);
            b = i + 1 < n ? edge(i, i + 1) : edge(n - 2, n - 1);
        }
        const float k = 1.0f / std::max(1.0f + a.x * b.x + a.y * b.y, 0.42f);
        o[i] = {(a.x + b.x) * k, (a.y + b.y) * k};
    }
    return o;
}
inline Path Along(const Path& p, const Path& normals, float d) {
    Path o(p.size());
    for (size_t i = 0; i < p.size(); i++) o[i] = {p[i].x + normals[i].x * d, p[i].y + normals[i].y * d};
    return o;
}
// a stroke of width w along a path, as an outline
inline Shape Stroke(const Path& in, float w, bool closed = false) {
    const Path p = Clean(in, closed);
    const Path n = Normals(p, closed, 1);
    Path a = Along(p, n, w / 2), b = Along(p, n, -w / 2);
    if (closed) return Shape(a, b);
    a.insert(a.end(), b.rbegin(), b.rend());
    return Shape(a);
}
// what is left of a convex piece where a * x + b * y <= c
inline Path Clip(const Path& p, float a, float b, float c) {
    Path o;
    for (size_t i = 0; i < p.size(); i++) {
        const P &s = p[i], &t = p[(i + 1) % p.size()];
        const float ds = a * s.x + b * s.y - c, dt = a * t.x + b * t.y - c;
        if (ds <= 0) o.push_back(s);
        if ((ds < 0) != (dt < 0) && ds != dt) {
            const float k = ds / (ds - dt);
            o.push_back({s.x + (t.x - s.x) * k, s.y + (t.y - s.y) * k});
        }
    }
    return Clean(o);
}

// ---- triangles

inline float Cross(P a, P b, P c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

// ear clipping; holes joined to the outline by a cut first
inline void Triangulate(Mesh& m, Path p, std::vector<Path> holes, uint32_t c) {
    if (p.size() < 3) return;
    if (Area(p) < 0) std::reverse(p.begin(), p.end());
    for (Path& h : holes) {
        if (h.size() < 3) continue;
        if (Area(h) > 0) std::reverse(h.begin(), h.end());
        // the hole's rightmost point to the outline's nearest point to the right of it that sees it
        size_t hi = 0;
        for (size_t i = 1; i < h.size(); i++)
            if (h[i].x > h[hi].x) hi = i;
        size_t best = 0;
        float bd = 1e30f;
        for (size_t i = 0; i < p.size(); i++) {
            const float d = std::hypot(p[i].x - h[hi].x, p[i].y - h[hi].y) + (p[i].x < h[hi].x ? 1000.0f : 0.0f);
            if (d < bd) bd = d, best = i;
        }
        Path o(p.begin(), p.begin() + long(best) + 1);
        for (size_t i = 0; i <= h.size(); i++) o.push_back(h[(hi + i) % h.size()]);
        o.insert(o.end(), p.begin() + long(best), p.end());
        p = std::move(o);
    }
    std::vector<uint32_t> idx(p.size());
    for (uint32_t i = 0; i < idx.size(); i++) idx[i] = i;
    size_t guard = idx.size() * idx.size() + 16;
    size_t i = 0;
    while (idx.size() > 3 && guard--) {
        const size_t n = idx.size();
        const P a = p[idx[(i + n - 1) % n]], b = p[idx[i % n]], d = p[idx[(i + 1) % n]];
        bool ear = Cross(a, b, d) > 0;
        for (size_t k = 0; ear && k < n; k++) {
            const P q = p[idx[k]];
            auto same = [&](P s) { return s.x == q.x && s.y == q.y; };
            if (same(a) || same(b) || same(d)) continue;
            if (Cross(a, b, q) >= 0 && Cross(b, d, q) >= 0 && Cross(d, a, q) >= 0) ear = false;
        }
        if (ear || Cross(a, b, d) == 0) {
            if (ear) m.Tri(a, b, d, c, c, c);
            idx.erase(idx.begin() + long(i % n));
            if (i % n >= idx.size()) i = 0;
        } else {
            i = (i + 1) % n;
        }
    }
    if (idx.size() == 3) m.Tri(p[idx[0]], p[idx[1]], p[idx[2]], c, c, c);
}

// a ring of colour round an outline, from d0 out of it to d1 out of it
inline void Edge(Mesh& m, const Path& p, const Path& normals, float d0, float d1, uint32_t c0, uint32_t c1) {
    const Path a = Along(p, normals, d0), b = Along(p, normals, d1);
    for (size_t i = 0; i < p.size(); i++) {
        const size_t j = (i + 1) % p.size();
        m.Quad(a[i], a[j], b[j], b[i], c0, c0, c1, c1);
    }
}

struct Outline {
    Path p, n;
};
inline std::vector<Outline> Outlines(const Shape& s) {
    std::vector<Outline> o;
    Path p = Clean(s.outer);
    if (p.size() < 3) return o;
    o.push_back({p, Normals(p, true, 1)});
    for (const Path& h : s.holes) {
        Path q = Clean(h);
        if (q.size() >= 3) o.push_back({q, Normals(q, true, -1)});
    }
    return o;
}

// a filled shape, its edge softened over aa (one shown pixel, in design units). bevel: the edge colour runs in that far
inline void Fill(Mesh& m, const Shape& s, const Color& c, float aa, float bevel = 0, Color edge = {0, 0, 0, 0}) {
    std::vector<Outline> o = Outlines(s);
    if (o.empty()) return;
    // how thick it is, roughly: a line thinner than a pixel is drawn fainter instead of thicker
    float area = 0, length = 0;
    for (size_t k = 0; k < o.size(); k++) {
        area += (k ? -1.0f : 1.0f) * std::fabs(Area(o[k].p));
        for (size_t i = 0; i < o[k].p.size(); i++) {
            const P &a = o[k].p[i], &b = o[k].p[(i + 1) % o[k].p.size()];
            length += std::hypot(b.x - a.x, b.y - a.y);
        }
    }
    const float half = std::max(area / std::max(length, 1e-4f), 1e-3f);
    const float in = std::min(aa / 2, half * 0.8f);
    Color main = c, rim = bevel > 0 ? edge : c;
    if (half * 2 < aa) main.a *= std::max(half * 2 / aa, 0.35f), rim.a *= std::max(half * 2 / aa, 0.35f);
    const uint32_t cm = Pack(main), cr = Pack(rim), c0 = Pack(rim.With(0));
    const float deep = bevel > 0 ? std::min(bevel + in, half * 0.9f) : in;
    std::vector<Path> holes;
    for (size_t k = 1; k < o.size(); k++) holes.push_back(Along(o[k].p, o[k].n, -deep));
    Triangulate(m, Along(o[0].p, o[0].n, -deep), holes, cm);
    for (const Outline& l : o) {
        if (deep > in) Edge(m, l.p, l.n, -deep, -in, cm, cr);
        Edge(m, l.p, l.n, -in, aa / 2, cr, c0);
    }
}
// a dark line w wide round the shape, or a soft glow (fade: from the shape's edge to nothing at w)
inline void Halo(Mesh& m, const Shape& s, float w, const Color& c, float aa, bool fade = false) {
    for (const Outline& l : Outlines(s)) {
        if (fade) {
            Edge(m, l.p, l.n, 0, w, Pack(c), Pack(c.With(0)));
        } else {
            Edge(m, l.p, l.n, -aa / 2, w, Pack(c), Pack(c));
            Edge(m, l.p, l.n, w, w + aa, Pack(c), Pack(c.With(0)));
        }
    }
}

// a line along a path whose colour goes across it: stops from one side to the other; shade(offset -1..1, the way out)
inline void Ribbon(Mesh& m, const Path& in, bool closed, const std::vector<float>& stops,
                   const std::function<Color(float offset, P normal)>& shade) {
    const Path p = Clean(in, closed), n = Normals(p, closed, 1);
    if (p.size() < 2 || stops.size() < 2) return;
    std::vector<uint32_t> last, first;
    auto colours = [&](size_t i) {
        const float l = std::max(std::hypot(n[i].x, n[i].y), 1e-4f);
        std::vector<uint32_t> c;
        for (float s : stops) c.push_back(Pack(shade(s, {n[i].x / l, n[i].y / l})));
        return c;
    };
    const size_t count = closed ? p.size() + 1 : p.size();
    for (size_t k = 0; k < count; k++) {
        const size_t i = k % p.size();
        std::vector<uint32_t> c = k == p.size() ? first : colours(i);
        if (!k) first = c;
        if (k) {
            const size_t j = k - 1;
            for (size_t s = 0; s + 1 < stops.size(); s++) {
                auto at = [&](size_t v, float d) { return P{p[v].x + n[v].x * d, p[v].y + n[v].y * d}; };
                m.Quad(at(j, stops[s]), at(i, stops[s]), at(i, stops[s + 1]), at(j, stops[s + 1]), last[s], c[s],
                       c[s + 1], last[s + 1]);
            }
        }
        last = std::move(c);
    }
}

}  // namespace hudmesh
