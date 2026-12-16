// Select 'Mech's stand-in for a 'Mech with no profile movie (src/game/any_mech.cpp): a card drawn here, on the
// player's PC, over the picture from the 'Mech's stats page as the game reads it from the player's own Common.mgf.
// Nothing of the game's ships: the card is the port's dark steel look (as the PC button prompts, prompts.cpp) with the
// 'Mech's name, and for the one 'Mech whose stats page has a real picture (the Mad Dog) that picture beside it.
//
// The picture is 154x222 (RGB565, a portrait for the stats page), and the movie panel stretches it to its own 295x221,
// so the card is drawn in the panel's shape and squeezed into the picture, to come out right once stretched.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>  // IStream, which GDI+ needs and the lean Windows header leaves out

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#pragma comment(lib, "gdiplus.lib")

namespace {

constexpr int kScale = 2;                    // drawn at twice the panel's size, then filtered down
constexpr int kPanelW = 295, kPanelH = 221;  // the movie panel, in the movies' pixels

bool Started() {
    static bool started = [] {
        ULONG_PTR token = 0;
        Gdiplus::GdiplusStartupInput in;
        return Gdiplus::GdiplusStartup(&token, &in, nullptr) == Gdiplus::Ok;
    }();
    return started;
}

std::wstring Wide(const char* s) {
    std::wstring w;
    for (; *s; s++) w += wchar_t(static_cast<unsigned char>(*s));
    return w;
}

// text drawn with extra space between the letters, centred on cx and made smaller to fit maxw; returns its width
float SpacedText(Gdiplus::Graphics& g, const std::wstring& text, const Gdiplus::Font& font, float cx, float y,
                 float spacing, const Gdiplus::Brush& brush, float maxw = 1e9f) {
    using namespace Gdiplus;
    StringFormat fmt(StringFormat::GenericTypographic());
    std::vector<float> widths;
    float total = 0;
    for (wchar_t c : text) {
        RectF box;
        g.MeasureString(&c, 1, &font, PointF(0, 0), &fmt, &box);
        float cw = c == L' ' ? font.GetSize() * 0.3f : box.Width;
        widths.push_back(cw);
        total += cw;
    }
    total += spacing * float(text.size() > 0 ? text.size() - 1 : 0);
    const float scale = total > maxw ? maxw / total : 1.0f;
    GraphicsState state = g.Save();
    g.TranslateTransform(cx, y);
    g.ScaleTransform(scale, scale);
    float x = -total / 2;
    for (size_t i = 0; i < text.size(); i++) {
        g.DrawString(&text[i], 1, &font, PointF(x, 0), &fmt, &brush);
        x += widths[i] + spacing;
    }
    g.Restore(state);
    return total * scale;
}

}  // namespace

namespace mechassault {

// px: the w x h RGB565 picture (pitch in pixels), drawn over; picture: keep what px shows as a portrait on the left
bool DrawMechCard(const char* name, bool picture, uint16_t* px, int w, int h, int pitch) {
    using namespace Gdiplus;
    if (!Started() || !px || w <= 0 || h <= 0 || pitch < w) return false;
    const int cw = kPanelW * kScale, ch = kPanelH * kScale;
    Bitmap card(cw, ch, PixelFormat32bppARGB);
    {
        Graphics g(&card);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        // dark steel, lighter at the top, with a monitor's faint scan lines
        LinearGradientBrush back(Point(0, 0), Point(0, ch), Color(255, 44, 47, 54), Color(255, 10, 11, 14));
        g.FillRectangle(&back, 0, 0, cw, ch);
        SolidBrush line(Color(26, 0, 0, 0));
        for (int y = 0; y < ch; y += 2 * kScale) g.FillRectangle(&line, 0, y, cw, kScale);
        // a thin orange rule along the top and the bottom, the menus' accent
        SolidBrush orange(Color(255, 226, 132, 38));
        SolidBrush orange_dim(Color(120, 226, 132, 38));
        g.FillRectangle(&orange_dim, 0, 3 * kScale, cw, kScale);
        g.FillRectangle(&orange_dim, 0, ch - 4 * kScale, cw, kScale);

        float left = 0;
        if (picture) {
            // the stats page's picture, its own shape (154x222 shown 221 high is 153 wide in the panel's pixels)
            Bitmap shot(w, h, PixelFormat32bppARGB);
            BitmapData data;
            Rect all(0, 0, w, h);
            if (shot.LockBits(&all, ImageLockModeWrite, PixelFormat32bppARGB, &data) == Ok) {
                for (int y = 0; y < h; y++) {
                    uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data.Scan0) + y * data.Stride);
                    for (int x = 0; x < w; x++) {
                        uint16_t v = px[size_t(y) * pitch + x];
                        uint32_t r = (v >> 11) & 31, gg = (v >> 5) & 63, b = v & 31;
                        // its right edge fades into the card
                        const int fade = w / 6, from_edge = w - 1 - x;
                        const uint32_t a = from_edge >= fade ? 255u : uint32_t(255 * from_edge / fade);
                        row[x] = (a << 24) | ((r * 255 / 31) << 16) | ((gg * 255 / 63) << 8) | (b * 255 / 31);
                    }
                }
                shot.UnlockBits(&data);
            }
            const float sw = float(ch) * float(w) / float(h);
            g.DrawImage(&shot, RectF(0, 0, sw, float(ch)));
            left = sw;
        }

        // the name, as large as fits, with an orange rule under it and what the card stands in for
        FontFamily family(L"Bahnschrift");
        FontFamily fallback(L"Arial");
        const FontFamily* face = family.IsAvailable() ? &family : &fallback;
        const float area = float(cw) - left, cx = left + area / 2;
        const std::wstring title = Wide(name);
        float size = 50.0f * kScale;
        float spacing = 0, width = 0;
        for (;; size -= 2.0f) {
            Font font(face, size, FontStyleBold, UnitPixel);
            spacing = size * 0.08f;
            StringFormat fmt(StringFormat::GenericTypographic());
            width = 0;
            for (wchar_t c : title) {
                RectF box;
                g.MeasureString(&c, 1, &font, PointF(0, 0), &fmt, &box);
                width += c == L' ' ? size * 0.3f : box.Width;
            }
            width += spacing * float(title.size() > 0 ? title.size() - 1 : 0);
            if (width <= area - 28.0f * kScale || size <= 14.0f * kScale) break;
        }
        Font big(face, size, FontStyleBold, UnitPixel);
        Font label(face, 10.5f * kScale, FontStyleBold, UnitPixel);
        const float mid = float(ch) / 2;
        SolidBrush grey(Color(255, 150, 152, 158));
        SolidBrush white(Color(255, 238, 238, 242));
        SolidBrush shadow(Color(160, 0, 0, 0));
        const float fit = area - 20.0f * kScale;
        SpacedText(g, L"'MECH PROFILE", label, cx, mid - size * 0.62f - 16.0f * kScale, 2.0f * kScale, grey, fit);
        SpacedText(g, title, big, cx + 1.5f * kScale, mid - size * 0.62f + 1.5f * kScale, spacing, shadow);
        SpacedText(g, title, big, cx, mid - size * 0.62f, spacing, white);
        const float rule_y = mid + size * 0.50f;
        g.FillRectangle(&orange, RectF(cx - width / 2, rule_y, width, 2.0f * kScale));
        SolidBrush note(Color(255, 232, 150, 62));
        SpacedText(g, L"NO VIDEO ON THE DISC", label, cx, rule_y + 7.0f * kScale, 2.0f * kScale, note, fit);
    }

    // squeezed into the picture, which the panel stretches back to its own shape
    Bitmap out(w, h, PixelFormat32bppARGB);
    {
        Graphics g(&out);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.DrawImage(&card, RectF(0, 0, float(w), float(h)));
    }
    BitmapData data;
    Rect all(0, 0, w, h);
    if (out.LockBits(&all, ImageLockModeRead, PixelFormat32bppARGB, &data) != Ok) return false;
    // RGB565 with a 4x4 ordered dither, so the dark gradient does not band
    static const int kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    for (int y = 0; y < h; y++) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<uint8_t*>(data.Scan0) + y * data.Stride);
        for (int x = 0; x < w; x++) {
            const uint32_t c = row[x];
            const int d = kBayer[y & 3][x & 3];
            auto q = [d](int v, int bits) {
                const int step = 256 >> bits;
                const int t = v + (d * step) / 16 - step / 2;
                return std::clamp(t, 0, 255) >> (8 - bits);
            };
            const int r = q(int((c >> 16) & 255), 5), gg = q(int((c >> 8) & 255), 6), b = q(int(c & 255), 5);
            px[size_t(y) * pitch + x] = uint16_t((r << 11) | (gg << 5) | b);
        }
    }
    out.UnlockBits(&data);
    return true;
}

}  // namespace mechassault

#else
// mechassault-recomp patch (native Linux build): the card is drawn with GDI+ (Windows only); without it the panel
// shows the stats page's picture as the game has it
#include <cstdint>
namespace mechassault {
bool DrawMechCard(const char*, bool, uint16_t*, int, int, int) { return false; }
}  // namespace mechassault
#endif
