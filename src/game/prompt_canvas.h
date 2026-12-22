#pragma once
// From the Breakdown port: the button prompts' icons drawn without GDI, so the Linux build
// and the Steam Deck get them too. A canvas of premultiplied RGBA floats with anti-aliased circles, rings, rounded
// rectangles, lines and triangles, and text from the system's fonts (stb_truetype, as ImGui ships it). Used by
// prompts.cpp for the icon textures it hands the renderer; the prompts drawn over the picture use the same glyphs
// through ImGui (DrawGlyph there).
#include <cstdint>
#include <string>
#include <vector>

namespace mechassault::canvas {

struct Rgba {
    float r = 0, g = 0, b = 0, a = 1;  // straight colour, 0 to 1
};
constexpr Rgba Grey(int v, float a = 1) { return {v / 255.0f, v / 255.0f, v / 255.0f, a}; }
constexpr Rgba Rgb(int r, int g, int b, float a = 1) { return {r / 255.0f, g / 255.0f, b / 255.0f, a}; }

struct Canvas {
    int w = 0, h = 0;
    std::vector<float> px;  // premultiplied RGBA, top row first
    Canvas(int width, int height) : w(width), h(height), px(size_t(width) * height * 4, 0.0f) {}
    // a colour over the pixel at coverage cov (0 to 1)
    void Blend(int x, int y, const Rgba& c, float cov) {
        if (x < 0 || y < 0 || x >= w || y >= h || cov <= 0) return;
        float a = c.a * (cov > 1 ? 1 : cov);
        float* p = &px[(size_t(y) * w + x) * 4];
        p[0] = c.r * a + p[0] * (1 - a);
        p[1] = c.g * a + p[1] * (1 - a);
        p[2] = c.b * a + p[2] * (1 - a);
        p[3] = a + p[3] * (1 - a);
    }
    // straight BGRA8 of one pixel (colour where any coverage, else the edge colour)
    void Bgra(int x, int y, uint8_t out[4]) const;
};

// any shape: dist(x, y) is the signed distance in pixels from its edge (negative inside), over the box x0..x1, y0..y1
template <typename F>
void Shape(Canvas& c, float x0, float y0, float x1, float y1, const Rgba& col, F dist) {
    int ix0 = x0 - 1 > 0 ? int(x0 - 1) : 0, iy0 = y0 - 1 > 0 ? int(y0 - 1) : 0;
    int ix1 = int(x1 + 2) < c.w - 1 ? int(x1 + 2) : c.w - 1, iy1 = int(y1 + 2) < c.h - 1 ? int(y1 + 2) : c.h - 1;
    for (int y = iy0; y <= iy1; y++)
        for (int x = ix0; x <= ix1; x++) {
            float d = 0.5f - dist(x + 0.5f, y + 0.5f);
            if (d > 0) c.Blend(x, y, col, d > 1 ? 1 : d);
        }
}
float RoundRectDistance(float px, float py, float x0, float y0, float x1, float y1, float round);

// shapes in canvas pixels, anti-aliased over a pixel
void Circle(Canvas& c, float cx, float cy, float r, Rgba col);
void Ellipse(Canvas& c, float cx, float cy, float rx, float ry, Rgba col);
void Ring(Canvas& c, float cx, float cy, float r, float thick, Rgba col);  // centred on radius r
// a vertical gradient from top to bottom inside the circle
void GradientCircle(Canvas& c, float cx, float cy, float r, Rgba top, Rgba bottom);
void RoundRect(Canvas& c, float x0, float y0, float x1, float y1, float round, Rgba col);
void RoundRectLine(Canvas& c, float x0, float y0, float x1, float y1, float round, float thick, Rgba col);
void Line(Canvas& c, float x0, float y0, float x1, float y1, float thick, Rgba col);  // round ends
void Triangle(Canvas& c, const float xy[6], Rgba col);

// text with its ink centred on (cx, cy), at the pixel height height (the font's ascent to descent, as ImGui sizes a
// font) or smaller to fit width; bold: the bold face, else the symbol face. false when no font has every character
bool Text(Canvas& c, const std::string& utf8, float cx, float cy, float height, float width, Rgba col, bool bold = true);
// whether some font here draws every character of the text
bool CanDraw(const std::string& utf8, bool bold = true);
// the larger side of the text's ink at the pixel height height (0 when it draws nothing)
float InkSize(const std::string& utf8, float height, bool bold = true);

// From the Breakdown port: one glyph of a font held in memory (Kenney's icons, kenney_icons.h),
// scaled so its ink fills the box w x h centred on (cx, cy) as far as its shape allows; false when the font has none
bool Icon(Canvas& c, const unsigned char* ttf, uint32_t code, float cx, float cy, float w, float h, Rgba col);
// the glyph's ink, width over height (false when it has none)
bool IconAspect(const unsigned char* ttf, uint32_t code, float& aspect);

}  // namespace mechassault::canvas
