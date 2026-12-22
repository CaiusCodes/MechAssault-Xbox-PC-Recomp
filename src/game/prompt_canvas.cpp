// From the Breakdown port: prompt_canvas.h's drawing. Each shape is a signed distance from
// its edge in pixels, so its coverage over a pixel is 0.5 minus that distance; text comes from stb_truetype with the
// system's own bold sans serif (Segoe UI on Windows, Noto Sans or DejaVu Sans on Linux and the Steam Deck) and a face
// with the arrows and the Enter and Backspace symbols.
#include "common/app_build.h"  // MECHASSAULT_APP: the harness has no ImGui (stb_truetype) and draws no icons

#ifdef MECHASSAULT_APP
#include "prompt_canvas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

#include "core/log.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// ImGui's copy of stb_truetype, its functions static to this file
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>
#ifdef __clang__
#pragma clang diagnostic pop
#endif

namespace mechassault::canvas {

namespace {

float Cover(float d) { return std::clamp(0.5f - d, 0.0f, 1.0f); }

// every pixel whose centre is within the box, with the coverage the shape gives it
template <typename F>
void Each(Canvas& c, float x0, float y0, float x1, float y1, const Rgba& col, F dist) {
    int ix0 = std::max(0, int(std::floor(x0 - 1))), iy0 = std::max(0, int(std::floor(y0 - 1)));
    int ix1 = std::min(c.w - 1, int(std::ceil(x1 + 1))), iy1 = std::min(c.h - 1, int(std::ceil(y1 + 1)));
    for (int y = iy0; y <= iy1; y++)
        for (int x = ix0; x <= ix1; x++) {
            float cov = Cover(dist(x + 0.5f, y + 0.5f));
            if (cov > 0) c.Blend(x, y, col, cov);
        }
}

}  // namespace

float RoundRectDistance(float px, float py, float x0, float y0, float x1, float y1, float round) {
    float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    float hx = (x1 - x0) / 2 - round, hy = (y1 - y0) / 2 - round;
    float qx = std::abs(px - cx) - hx, qy = std::abs(py - cy) - hy;
    float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - round;
}

namespace {

// fonts: the bold faces first, then faces with symbols; each file read once
struct Face {
    std::vector<unsigned char> data;
    stbtt_fontinfo info{};
    bool ok = false;
};

std::vector<std::filesystem::path> Candidates(bool bold) {
    std::vector<std::filesystem::path> out;
    if (const char* f = std::getenv("XBE_PROMPT_FONT"); f && bold) out.push_back(f);
#ifdef _WIN32
    char dir[MAX_PATH];
    UINT n = GetWindowsDirectoryA(dir, MAX_PATH);
    std::filesystem::path fonts = n && n < MAX_PATH ? std::filesystem::path(dir) / "Fonts" : "C:\\Windows\\Fonts";
    if (bold) {
        out.push_back(fonts / "segoeuib.ttf");
        out.push_back(fonts / "arialbd.ttf");
    } else {
        out.push_back(fonts / "seguisym.ttf");
        out.push_back(fonts / "segoeui.ttf");
    }
#else
    const char* bold_files[] = {"/usr/share/fonts/noto/NotoSans-Bold.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
                                "/usr/share/fonts/google-noto/NotoSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
                                "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                                "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
                                "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
                                "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
                                // the menu's regular face, when no bold one is there
                                "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"};
    const char* symbol_files[] = {"/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                  "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                                  "/usr/share/fonts/noto/NotoSansSymbols2-Regular.ttf",
                                  "/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf",
                                  "/usr/share/fonts/noto/NotoSansSymbols-Regular.ttf",
                                  "/usr/share/fonts/truetype/noto/NotoSansSymbols-Regular.ttf",
                                  "/usr/share/fonts/noto/NotoSans-Regular.ttf"};
    if (bold)
        for (const char* f : bold_files) out.push_back(f);
    else
        for (const char* f : symbol_files) out.push_back(f);
#endif
    return out;
}

std::vector<Face>& Faces(bool bold) {
    static std::mutex lock;
    static std::vector<Face> faces[2];
    static bool tried[2] = {};
    std::lock_guard l(lock);
    std::vector<Face>& list = faces[bold ? 0 : 1];
    if (tried[bold ? 0 : 1]) return list;
    tried[bold ? 0 : 1] = true;
    for (const std::filesystem::path& p : Candidates(bold)) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec)) continue;
        std::ifstream in(p, std::ios::binary);
        Face f;
        f.data.assign(std::istreambuf_iterator<char>(in), {});
        if (f.data.empty() || !stbtt_InitFont(&f.info, f.data.data(), stbtt_GetFontOffsetForIndex(f.data.data(), 0)))
            continue;
        f.ok = true;
        LOGR("prompts: %s font %s", bold ? "key" : "symbol", p.string().c_str());
        list.push_back(std::move(f));
        if (list.size() >= 2) break;
    }
    if (list.empty()) LOGR("prompts: no %s font found", bold ? "key" : "symbol");
    return list;
}

std::u32string Decode(const std::string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = c;
        int n = 0;
        if (c >= 0xF0) cp = c & 0x07, n = 3;
        else if (c >= 0xE0) cp = c & 0x0F, n = 2;
        else if (c >= 0xC0) cp = c & 0x1F, n = 1;
        i++;
        for (int k = 0; k < n && i < s.size(); k++, i++) cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
        out.push_back(cp);
    }
    return out;
}

// the first face, bold ones first (or symbol ones first), that has every character
const Face* FaceFor(const std::u32string& text, bool bold) {
    for (int pass = 0; pass < 2; pass++)
        for (const Face& f : Faces(pass == 0 ? bold : !bold)) {
            bool all = true;
            for (char32_t cp : text)
                if (cp != U' ' && !stbtt_FindGlyphIndex(&f.info, int(cp))) all = false;
            if (all) return &f;
        }
    return nullptr;
}

}  // namespace

void Canvas::Bgra(int x, int y, uint8_t out[4]) const {
    const float* p = &px[(size_t(y) * w + x) * 4];
    if (p[3] <= 1e-4f) {  // the edge's colour, so soft rims do not lighten when filtered
        out[0] = out[1] = out[2] = 10;
        out[3] = 0;
        return;
    }
    for (int k = 0; k < 3; k++) out[2 - k] = uint8_t(std::clamp(p[k] / p[3], 0.0f, 1.0f) * 255 + 0.5f);
    out[3] = uint8_t(std::clamp(p[3], 0.0f, 1.0f) * 255 + 0.5f);
}

void Circle(Canvas& c, float cx, float cy, float r, Rgba col) {
    Each(c, cx - r, cy - r, cx + r, cy + r, col, [&](float x, float y) { return std::hypot(x - cx, y - cy) - r; });
}

void Ellipse(Canvas& c, float cx, float cy, float rx, float ry, Rgba col) {
    float m = std::min(rx, ry);
    Each(c, cx - rx, cy - ry, cx + rx, cy + ry, col,
         [&](float x, float y) { return (std::hypot((x - cx) / rx, (y - cy) / ry) - 1) * m; });
}

void Ring(Canvas& c, float cx, float cy, float r, float thick, Rgba col) {
    float o = r + thick / 2;
    Each(c, cx - o, cy - o, cx + o, cy + o, col,
         [&](float x, float y) { return std::abs(std::hypot(x - cx, y - cy) - r) - thick / 2; });
}

void GradientCircle(Canvas& c, float cx, float cy, float r, Rgba top, Rgba bottom) {
    int ix0 = std::max(0, int(cx - r - 1)), iy0 = std::max(0, int(cy - r - 1));
    int ix1 = std::min(c.w - 1, int(cx + r + 1)), iy1 = std::min(c.h - 1, int(cy + r + 1));
    for (int y = iy0; y <= iy1; y++) {
        float t = std::clamp((y + 0.5f - (cy - r)) / (2 * r), 0.0f, 1.0f);
        Rgba col{top.r + (bottom.r - top.r) * t, top.g + (bottom.g - top.g) * t, top.b + (bottom.b - top.b) * t,
                 top.a + (bottom.a - top.a) * t};
        for (int x = ix0; x <= ix1; x++) {
            float cov = Cover(std::hypot(x + 0.5f - cx, y + 0.5f - cy) - r);
            if (cov > 0) c.Blend(x, y, col, cov);
        }
    }
}

void RoundRect(Canvas& c, float x0, float y0, float x1, float y1, float round, Rgba col) {
    round = std::min({round, (x1 - x0) / 2, (y1 - y0) / 2});
    Each(c, x0, y0, x1, y1, col, [&](float x, float y) { return RoundRectDistance(x, y, x0, y0, x1, y1, round); });
}

void RoundRectLine(Canvas& c, float x0, float y0, float x1, float y1, float round, float thick, Rgba col) {
    round = std::min({round, (x1 - x0) / 2, (y1 - y0) / 2});
    Each(c, x0 - thick, y0 - thick, x1 + thick, y1 + thick, col,
         [&](float x, float y) { return std::abs(RoundRectDistance(x, y, x0, y0, x1, y1, round)) - thick / 2; });
}

void Line(Canvas& c, float x0, float y0, float x1, float y1, float thick, Rgba col) {
    float h = thick / 2, dx = x1 - x0, dy = y1 - y0, len2 = std::max(dx * dx + dy * dy, 1e-6f);
    Each(c, std::min(x0, x1) - h, std::min(y0, y1) - h, std::max(x0, x1) + h, std::max(y0, y1) + h, col,
         [&](float x, float y) {
             float t = std::clamp(((x - x0) * dx + (y - y0) * dy) / len2, 0.0f, 1.0f);
             return std::hypot(x - (x0 + t * dx), y - (y0 + t * dy)) - h;
         });
}

void Triangle(Canvas& c, const float p[6], Rgba col) {
    // the signed distance to the nearest edge line (exact inside, close enough outside for a pixel's edge)
    float area = (p[2] - p[0]) * (p[5] - p[1]) - (p[4] - p[0]) * (p[3] - p[1]);
    float s = area < 0 ? -1.0f : 1.0f;
    Each(c, std::min({p[0], p[2], p[4]}), std::min({p[1], p[3], p[5]}), std::max({p[0], p[2], p[4]}),
         std::max({p[1], p[3], p[5]}), col, [&](float x, float y) {
             float d = -1e9f;
             for (int i = 0; i < 3; i++) {
                 float ax = p[i * 2], ay = p[i * 2 + 1], bx = p[(i * 2 + 2) % 6], by = p[(i * 2 + 3) % 6];
                 float ex = bx - ax, ey = by - ay, l = std::max(std::hypot(ex, ey), 1e-6f);
                 d = std::max(d, s * ((x - ax) * ey - (y - ay) * ex) / l);
             }
             return d;
         });
}

namespace {

// the box the text's ink covers at scale, in pixels from the pen's start on the baseline; false when none
bool InkBox(const Face* f, const std::u32string& text, float scale, int& left, int& top, int& right, int& bottom) {
    float pen = 0;
    top = 1 << 30, bottom = -(1 << 30), left = 1 << 30, right = -(1 << 30);
    for (size_t i = 0; i < text.size(); i++) {
        int x0, y0, x1, y1;
        float shift = pen - std::floor(pen);
        stbtt_GetCodepointBitmapBoxSubpixel(&f->info, int(text[i]), scale, scale, shift, 0, &x0, &y0, &x1, &y1);
        if (x1 > x0 && y1 > y0) {
            top = std::min(top, y0), bottom = std::max(bottom, y1);
            left = std::min(left, int(std::floor(pen)) + x0), right = std::max(right, int(std::floor(pen)) + x1);
        }
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->info, int(text[i]), &adv, &lsb);
        pen += adv * scale;
        if (i + 1 < text.size()) pen += stbtt_GetCodepointKernAdvance(&f->info, int(text[i]), int(text[i + 1])) * scale;
    }
    return top <= bottom;
}

}  // namespace

namespace {

// a font held in memory, opened once (the bytes stay the caller's)
const stbtt_fontinfo* MemoryFace(const unsigned char* ttf) {
    static std::mutex lock;
    static std::vector<std::pair<const unsigned char*, stbtt_fontinfo>> faces;
    std::lock_guard l(lock);
    for (auto& f : faces)
        if (f.first == ttf) return &f.second;
    stbtt_fontinfo info{};
    if (!ttf || !stbtt_InitFont(&info, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) return nullptr;
    faces.emplace_back(ttf, info);
    return &faces.back().second;
}

// the glyph's ink box in font units (y up); false for none
bool IconBox(const stbtt_fontinfo* f, uint32_t code, int& x0, int& y0, int& x1, int& y1) {
    int g = f ? stbtt_FindGlyphIndex(f, int(code)) : 0;
    return g && stbtt_GetGlyphBox(f, g, &x0, &y0, &x1, &y1) && x1 > x0 && y1 > y0;
}

}  // namespace

bool IconAspect(const unsigned char* ttf, uint32_t code, float& aspect) {
    int x0, y0, x1, y1;
    if (!IconBox(MemoryFace(ttf), code, x0, y0, x1, y1)) return false;
    aspect = float(x1 - x0) / float(y1 - y0);
    return true;
}

bool Icon(Canvas& c, const unsigned char* ttf, uint32_t code, float cx, float cy, float w, float h, Rgba col) {
    const stbtt_fontinfo* f = MemoryFace(ttf);
    int ux0, uy0, ux1, uy1;
    if (!IconBox(f, code, ux0, uy0, ux1, uy1)) return false;
    float scale = std::min(w / float(ux1 - ux0), h / float(uy1 - uy0));
    // the ink's centre on (cx, cy): in pixels its box runs from ux0 * scale right and -uy1 * scale down from the pen
    float ox = cx - (ux0 + ux1) * scale / 2, oy = cy + (uy0 + uy1) * scale / 2;
    float sx = ox - std::floor(ox), sy = oy - std::floor(oy);
    int g = stbtt_FindGlyphIndex(f, int(code)), x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBoxSubpixel(f, g, scale, scale, sx, sy, &x0, &y0, &x1, &y1);
    int bw = x1 - x0, bh = y1 - y0;
    if (bw <= 0 || bh <= 0) return true;
    std::vector<unsigned char> bmp(size_t(bw) * bh, 0);
    stbtt_MakeGlyphBitmapSubpixel(f, bmp.data(), bw, bh, bw, scale, scale, sx, sy, g);
    int bx = int(std::floor(ox)) + x0, by = int(std::floor(oy)) + y0;
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++)
            if (unsigned char v = bmp[size_t(y) * bw + x]) c.Blend(bx + x, by + y, col, v / 255.0f);
    return true;
}

bool CanDraw(const std::string& utf8, bool bold) { return FaceFor(Decode(utf8), bold) != nullptr; }

float InkSize(const std::string& utf8, float height, bool bold) {
    std::u32string text = Decode(utf8);
    const Face* f = FaceFor(text, bold);
    int left, top, right, bottom;
    if (!f || text.empty() || !InkBox(f, text, stbtt_ScaleForPixelHeight(&f->info, height), left, top, right, bottom))
        return 0;
    return float(std::max(right - left, bottom - top));
}

bool Text(Canvas& c, const std::string& utf8, float cx, float cy, float height, float width, Rgba col, bool bold) {
    std::u32string text = Decode(utf8);
    const Face* f = FaceFor(text, bold);
    if (!f || text.empty()) return false;
    // as large as fits: the em height, shrunk until the line is no wider than width
    float scale = 0, line = 0;
    for (float h = height; h >= height / 4; h -= std::max(1.0f, height / 24)) {
        scale = stbtt_ScaleForPixelHeight(&f->info, h);
        line = 0;
        for (size_t i = 0; i < text.size(); i++) {
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(&f->info, int(text[i]), &adv, &lsb);
            line += adv * scale;
            if (i + 1 < text.size()) line += stbtt_GetCodepointKernAdvance(&f->info, int(text[i]), int(text[i + 1])) * scale;
        }
        if (line <= width) break;
    }
    // the ink's box, to centre it
    int left, top, right, bottom;
    if (!InkBox(f, text, scale, left, top, right, bottom)) return true;  // spaces only
    float ox = cx - (left + right) / 2.0f, oy = cy - (top + bottom) / 2.0f;
    float pen = 0;
    std::vector<unsigned char> bmp;
    for (size_t i = 0; i < text.size(); i++) {
        float at = ox + pen;
        float shift_x = at - std::floor(at), shift_y = oy - std::floor(oy);
        int x0, y0, x1, y1;
        stbtt_GetCodepointBitmapBoxSubpixel(&f->info, int(text[i]), scale, scale, shift_x, shift_y, &x0, &y0, &x1, &y1);
        int w = x1 - x0, h = y1 - y0;
        if (w > 0 && h > 0) {
            bmp.assign(size_t(w) * h, 0);
            stbtt_MakeCodepointBitmapSubpixel(&f->info, bmp.data(), w, h, w, scale, scale, shift_x, shift_y, int(text[i]));
            int bx = int(std::floor(at)) + x0, by = int(std::floor(oy)) + y0;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    if (unsigned char v = bmp[size_t(y) * w + x]) c.Blend(bx + x, by + y, col, v / 255.0f);
        }
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->info, int(text[i]), &adv, &lsb);
        pen += adv * scale;
        if (i + 1 < text.size()) pen += stbtt_GetCodepointKernAdvance(&f->info, int(text[i]), int(text[i + 1])) * scale;
    }
    return true;
}

}  // namespace mechassault::canvas

#endif  // MECHASSAULT_APP
