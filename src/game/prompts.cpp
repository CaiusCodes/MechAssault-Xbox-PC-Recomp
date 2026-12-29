// Button prompts that match what the player holds. The game draws its A, B, X, Y, Start, Back, Black and White icons
// (beside "Select", "Back", "Continue", ... in the menus and popups) from one 32x32 texture each. With the keyboard and
// mouse in use they are drawn as the mouse's left or right button (A and B: in menus the left button selects and the
// right goes back, src/common/keyboard_pad.cpp) or the key bound to them; with a controller, as that controller's own
// buttons: Xbox, PlayStation, Nintendo or Steam Deck. "Original Xbox" leaves the game's icons as they are. Which of them:
// F1 > Controls > Button prompts and Controller icons, by default the device used last (keyboard_pad.cpp,
// PromptsForKeyboard and ControllerIconStyle).
//
// The pictures are Kenney's Input Prompts (kenney_icons.h, CC0), white on a dark backing that fills their cut-out
// letters, drawn here with prompt_canvas.h (from the Breakdown port, on Windows and Linux alike) and handed to the
// renderer through the texture pack's provider (gpu/texturedumper.h) for the textures' keys, which are their names in a
// texture dump (textures\dumps\32x32_<key>_*.png). A key the pack has no icon for is a key cap of the same look with
// its name.
#include "common/app_build.h"  // MECHASSAULT_APP

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#ifdef MECHASSAULT_APP
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "app/app.h"
#include "app/overlay.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/prompts.h"
#include "gpu/texturedumper.h"
#include "kenney_icons.h"
#include "prompt_canvas.h"

namespace mechassault {
uint8_t BoundVk(int control);  // src/common/keyboard_pad.cpp, these four
std::string BoundName(int control);
bool PromptsForKeyboard();
int ControllerIconStyle();  // 1 original Xbox, 2 Xbox, 3 PlayStation, 4 Nintendo, 5 Steam Deck
}  // namespace mechassault

namespace {

namespace tex = gpu::texturedumper;
namespace canvas = mechassault::canvas;
namespace kenney = mechassault::kenney;
using canvas::Canvas;
using canvas::Grey;
using canvas::Rgb;
using canvas::Rgba;

struct Prompt {
    uint64_t key;  // the game's texture (Sprites/Controls/button_*.tif in Common.mgf)
    int control;   // keyboard_pad's control index
};
constexpr Prompt kPrompts[] = {
    {0x97bdae0a07e49873ull, 0},  // A
    {0x53bd6254fd773d0full, 1},  // B
    {0x723f5cb16019f886ull, 2},  // X (Delete; XBE_KEYLOG found it)
    {0xcab926a0e28d44f3ull, 3},  // Y
    {0x084f8b2c01d364f2ull, 4},  // Black
    {0xb65477c263fc48caull, 5},  // White
    {0xd768c661f535f683ull, 8},  // Start
    {0x95e58e0a5a9c1a44ull, 9},  // Back
};

std::mutex g_lock;
std::map<uint64_t, tex::Image> g_images;  // the icons drawn now; empty: the game's own

// Kenney's icon for a key or mouse button (keyboard_pad.cpp's names; the mouse's outline icons fill the button meant).
// Letters and digits are keyboard_a, keyboard_0 and so on; the keypad and the right-hand modifiers have none
struct KeyIcon {
    const char* key;
    const char* icon;
};
constexpr KeyIcon kKeyIcons[] = {
    {"Mouse1", "mouse_left_outline"},       {"Mouse2", "mouse_right_outline"},
    {"Mouse3", "mouse_scroll_outline"},     {"Mouse4", "mouse_side_back_outline"},
    {"Mouse5", "mouse_side_forward_outline"}, {"WheelUp", "mouse_scroll_up_outline"},
    {"WheelDown", "mouse_scroll_down_outline"}, {"Enter", "keyboard_enter"},
    {"Backspace", "keyboard_backspace"},    {"Tab", "keyboard_tab"},
    {"Escape", "keyboard_escape"},          {"Space", "keyboard_space"},
    {"CapsLock", "keyboard_capslock"},      {"LShift", "keyboard_shift"},
    {"LCtrl", "keyboard_ctrl"},             {"LAlt", "keyboard_alt"},
    {"PageUp", "keyboard_page_up"},         {"PageDown", "keyboard_page_down"},
    {"Home", "keyboard_home"},              {"End", "keyboard_end"},
    {"Insert", "keyboard_insert"},          {"Delete", "keyboard_delete"},
    {"Pause", "keyboard_pause"},            {"Num+", "keyboard_numpad_plus"},
    {"Up", "keyboard_arrow_up"},            {"Down", "keyboard_arrow_down"},
    {"Left", "keyboard_arrow_left"},        {"Right", "keyboard_arrow_right"},
    {"F4", "keyboard_f4"},   {"F5", "keyboard_f5"},   {"F6", "keyboard_f6"},   {"F7", "keyboard_f7"},
    {"F9", "keyboard_f9"},   {"F10", "keyboard_f10"}, {"F11", "keyboard_f11"}, {"F12", "keyboard_f12"},
    {",", "keyboard_comma"}, {".", "keyboard_period"}, {";", "keyboard_semicolon"}, {"'", "keyboard_apostrophe"},
    {"/", "keyboard_slash_forward"}, {"\\", "keyboard_slash_back"}, {"[", "keyboard_bracket_open"},
    {"]", "keyboard_bracket_close"}, {"-", "keyboard_minus"}, {"=", "keyboard_equals"},
};
std::string IconOf(const std::string& key) {
    if (key.size() == 1 && ((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= '0' && key[0] <= '9')))
        return std::string("keyboard_") + char(key[0] >= 'A' ? key[0] - 'A' + 'a' : key[0]);
    for (const KeyIcon& k : kKeyIcons)
        if (key == k.key) return k.icon;
    return {};
}

// what a key cap says where the pack has no icon: short and in capitals
std::string CapLabel(const std::string& key) {
    static const std::map<std::string, std::string> kShort = {
        {"RShift", "SHIFT"}, {"RCtrl", "CTRL"}, {"RAlt", "ALT"}, {"`", "`"}};
    if (auto it = kShort.find(key); it != kShort.end()) return it->second;
    std::string s = key.substr(0, 5);
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    return s;
}

// the controllers' buttons by kind, A B X Y Black White (the right and left bumpers), LT RT, Start Back. A Nintendo
// pad's go by place, as SDL reads them: the bottom button, A's, is labelled B
constexpr kenney::Set kPadSets[6] = {kenney::kXbox,        kenney::kXbox,   kenney::kXbox,
                                     kenney::kPlayStation, kenney::kSwitch, kenney::kDeck};
constexpr const char* kPadIcons[6][10] = {
    {},
    {},
    {"xbox_button_a", "xbox_button_b", "xbox_button_x", "xbox_button_y", "xbox_rb", "xbox_lb", "xbox_lt", "xbox_rt",
     "xbox_button_menu", "xbox_button_view"},
    {"playstation_button_cross_outline", "playstation_button_circle_outline", "playstation_button_square_outline",
     "playstation_button_triangle_outline", "playstation_trigger_r1", "playstation_trigger_l1",
     "playstation_trigger_l2", "playstation_trigger_r2", "playstation5_button_options", "playstation5_button_create"},
    {"switch_button_b", "switch_button_a", "switch_button_y", "switch_button_x", "switch_button_r", "switch_button_l",
     "switch_button_zl", "switch_button_zr", "switch_button_plus", "switch_button_minus"},
    {"steamdeck_button_a", "steamdeck_button_b", "steamdeck_button_x", "steamdeck_button_y", "steamdeck_button_r1",
     "steamdeck_button_l1", "steamdeck_button_l2", "steamdeck_button_r2", "steamdeck_button_options",
     "steamdeck_button_view"},
};

// 128x128 and its mip levels: the icons are drawn at 20 to 60 pixels. The game's own fill the middle 22 of 32 texels
constexpr int kSize = 128;
constexpr float kPadRadius = 52, kKeyRadius = 54;
const Rgba kInk = Grey(250), kBack = Grey(22, 0.94f), kShade = Grey(0, 0.7f);

// Kenney's colours for the face buttons (his _color icons); white for the rest
Rgba InkOf(const char* name) {
    static const struct {
        const char* name;
        Rgba ink;
    } kColours[] = {
        {"xbox_button_a", Rgb(0x7D, 0xB7, 0x00)},
        {"xbox_button_b", Rgb(0xEF, 0x4E, 0x29)},
        {"xbox_button_x", Rgb(0x00, 0x9F, 0xEB)},
        {"xbox_button_y", Rgb(0xFE, 0xB5, 0x04)},
        {"playstation_button_cross_outline", Rgb(0x7C, 0x66, 0xE8)},
        {"playstation_button_circle_outline", Rgb(0xFF, 0x66, 0x66)},
        {"playstation_button_square_outline", Rgb(0xFF, 0x69, 0xF8)},
        {"playstation_button_triangle_outline", Rgb(0x40, 0xE2, 0xA0)},
    };
    for (const auto& c : kColours)
        if (std::strcmp(name, c.name) == 0) return c.ink;
    return kInk;
}

// one icon in the middle of the canvas, r its half width; false when the pack has none of that name
bool DrawIcon(Canvas& c, kenney::Set set, const std::string& name, float r) {
    const uint32_t code = kenney::Code(set, name.c_str());
    const unsigned char* ttf = kenney::FontOf(set).ttf;
    float aspect = 1;
    if (!code || !canvas::IconAspect(ttf, code, aspect)) return false;
    const float mid = kSize / 2.0f, side = 2 * r, w = aspect >= 1 ? side : side * aspect,
                h = aspect >= 1 ? side / aspect : side, off = 3;
    // an outline icon's filled twin, the same shape whole, is its backing
    uint32_t solid = 0;
    if (const size_t o = name.rfind("_outline"); o != std::string::npos) solid = kenney::Code(set, name.substr(0, o).c_str());
    canvas::Icon(c, ttf, solid ? solid : code, mid + off, mid + off, w, h, kShade);
    auto back = [&](float x0, float y0, float x1, float y1) {
        x0 = mid + w * (x0 - 0.5f), x1 = mid + w * (x1 - 0.5f), y0 = mid + h * (y0 - 0.5f), y1 = mid + h * (y1 - 0.5f);
        canvas::RoundRect(c, x0, y0, x1, y1, std::min(x1 - x0, y1 - y0) * 0.25f, kBack);
    };
    if (name == "keyboard_enter") {  // L-shaped, its top left corner open
        back(0.54f, 0.12f, 0.88f, 0.88f);
        back(0.12f, 0.55f, 0.88f, 0.88f);
    } else {
        back(0.12f, 0.12f, 0.88f, 0.88f);
    }
    if (solid) canvas::Icon(c, ttf, solid, mid, mid, w, h, kBack);
    canvas::Icon(c, ttf, code, mid, mid, w, h, InkOf(name.c_str()));
    return true;
}

// a key the pack has no icon for (or none bound, a blank): a white rounded square with its name in dark
void DrawCap(Canvas& c, const std::string& label, float r) {
    const float mid = kSize / 2.0f, h = r * 0.98f, off = 3;
    canvas::RoundRect(c, mid - h + off, mid - h + off, mid + h + off, mid + h + off, h * 0.34f, kShade);
    canvas::RoundRect(c, mid - h, mid - h, mid + h, mid + h, h * 0.34f, kInk);
    if (!label.empty()) canvas::Text(c, label, mid, mid, r * (label.size() == 1 ? 1.1f : 0.85f), r * 1.55f, kBack);
}

// level 0 from the canvas, then every mip level, the colour weighted by its alpha so the edges do not darken
tex::Image Finish(const Canvas& c) {
    tex::Image img;
    img.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    img.width = img.height = kSize;
    tex::Level top;
    top.pitch = kSize * 4;
    top.px.resize(size_t(kSize) * kSize * 4);
    for (int y = 0; y < kSize; y++)
        for (int x = 0; x < kSize; x++) c.Bgra(x, y, &top.px[(size_t(y) * kSize + x) * 4]);
    img.levels.push_back(std::move(top));
    for (uint32_t w = kSize / 2; w >= 1; w /= 2) {
        const tex::Level& up = img.levels.back();
        tex::Level l;
        l.pitch = w * 4;
        l.px.resize(size_t(w) * w * 4);
        for (uint32_t y = 0; y < w; y++)
            for (uint32_t x = 0; x < w; x++) {
                float c3[3] = {}, a = 0;
                for (uint32_t k = 0; k < 4; k++) {
                    const uint8_t* s = up.px.data() + size_t(y * 2 + k / 2) * up.pitch + size_t(x * 2 + k % 2) * 4;
                    float sa = s[3] / 255.0f;
                    for (int i = 0; i < 3; i++) c3[i] += s[i] * sa;
                    a += sa;
                }
                uint8_t* d = l.px.data() + size_t(y) * l.pitch + size_t(x) * 4;
                for (int i = 0; i < 3; i++) d[i] = uint8_t(a > 0 ? std::lround(c3[i] / a) : 0);
                d[3] = uint8_t(std::lround(a / 4 * 255));
            }
        img.levels.push_back(std::move(l));
        if (w == 1) break;
    }
    return img;
}

tex::Image Make(int control, bool keys, int style) {
    Canvas c(kSize, kSize);
    if (!keys) {
        DrawIcon(c, kPadSets[style], kPadIcons[style][control], kPadRadius);
        return Finish(c);
    }
    const std::string key = control == 0 ? "Mouse1" : control == 1 ? "Mouse2" : mechassault::BoundName(control);
    if (!DrawIcon(c, kenney::kKeys, IconOf(key), kKeyRadius)) DrawCap(c, CapLabel(key), kKeyRadius);
    return Finish(c);
}

bool Provide(uint64_t key, tex::Image& out) {
    std::lock_guard lock(g_lock);
    auto it = g_images.find(key);
    if (it == g_images.end()) return false;
    out = it->second;  // a copy: the renderer takes it, and asks again after an Invalidate
    return true;
}

}  // namespace

namespace mechassault {

// every pad poll (game_info.cpp): the icons follow the device in use, the settings and the bindings
void UpdatePrompts() {
    static uint64_t last = ~0ull;
    static bool started = false;
    const bool keys = PromptsForKeyboard();
    const int style = std::clamp(ControllerIconStyle(), 1, 5);
    uint64_t state = keys ? 1 : uint64_t(style) * 16;
    if (keys)
        for (const Prompt& p : kPrompts) state = state * 1315423911ull + BoundVk(p.control);
    if (state == last) return;
    last = state;
    if (!started) tex::SetProvider(&Provide);
    started = true;
    std::map<uint64_t, tex::Image> images;
    if (keys || style >= 2)
        for (const Prompt& p : kPrompts) images[p.key] = Make(p.control, keys, style);
    {
        std::lock_guard lock(g_lock);
        g_images = std::move(images);
    }
    tex::Invalidate();
    // the F1 menu's foot names a controller's buttons too: A, B, and the page buttons
    static const char* const kFoot[6][4] = {{"A", "B", "LB", "RB"},          {"A", "B", "White", "Black"},
                                            {"A", "B", "LB", "RB"},          {"Cross", "Circle", "L1", "R1"},
                                            {"B", "A", "L", "R"},            {"A", "B", "L1", "R1"}};
    app::SetPadNames(kFoot[style][0], kFoot[style][1], kFoot[style][2], kFoot[style][3]);
    static const char* const kNames[] = {"", "original Xbox", "Xbox", "PlayStation", "Nintendo", "Steam Deck"};
    LOGI("prompts: %s icons", keys ? "keyboard and mouse" : kNames[style]);
}

}  // namespace mechassault
#else
namespace mechassault {
void UpdatePrompts() {}
}  // namespace mechassault
#endif

#ifdef _WIN32
namespace mechassault {

// the control of the prompt under the cursor (its icon, or the label beside it), -1 for none: a click there presses
// that button (keyboard_pad.cpp)
// the cursor in fractions of the game's picture, and the last frame's prompts; false when the window has none
bool CursorOnPicture(float& nx, float& ny, gpu::PromptFrame& f) {
    HWND hwnd = static_cast<HWND>(app::Window());
    POINT pt;
    RECT client;
    if (!hwnd || !GetCursorPos(&pt) || !ScreenToClient(hwnd, &pt) || !GetClientRect(hwnd, &client)) return false;
    f = gpu::Prompts();
    if (f.w <= 0 || f.h <= 0 || client.right <= 0 || client.bottom <= 0) return false;
    float bx = float(pt.x) * f.bw / float(client.right), by = float(pt.y) * f.bh / float(client.bottom);
    nx = (bx - f.x) / f.w;
    ny = (by - f.y) / f.h;
    return true;
}

int PromptUnderCursor() {
    float nx, ny;
    gpu::PromptFrame f;
    if (!CursorOnPicture(nx, ny, f)) return -1;
    std::erase_if(f.rects, [](const gpu::PromptRect& r) { return r.key == gpu::kPromptHighlight; });
    auto control = [](uint64_t key) {
        for (const Prompt& p : kPrompts)
            if (p.key == key) return p.control;
        return -1;
    };
    // the icons themselves first, then the labels to their right: about four icons wide, up to the next icon
    for (const gpu::PromptRect& r : f.rects) {
        float pad = (r.y1 - r.y0) * 0.25f;
        if (nx >= r.x0 - pad && nx <= r.x1 + pad && ny >= r.y0 - pad && ny <= r.y1 + pad) return control(r.key);
    }
    for (const gpu::PromptRect& r : f.rects) {
        float end = r.x1 + (r.x1 - r.x0) * 4;
        for (const gpu::PromptRect& o : f.rects)
            if (&o != &r && o.x0 > r.x1 && o.y0 < r.y1 && o.y1 > r.y0) end = std::min(end, o.x0);
        if (nx > r.x1 && nx < end && ny >= r.y0 && ny <= r.y1) return control(r.key);
    }
    return -1;
}

// The cursor in the menus' own 640x480 space (4:3, in the middle of a wider picture), for the menus' items to take
// the highlight straight away (src/game/menu_hover.cpp) and for the arrows of a setting or a list under it: published
// on every poll the mouse moves in, read on the game thread. Within a scrolling list (Select Mission, the profiles) the
// cursor used to walk the highlight with d-pad presses; it no longer does (j 2026-12-07): the wheel and the list's
// arrows above and below it move through the list, a click on the list picks the highlighted entry.
namespace {
std::atomic<uint64_t> g_pointer{0};  // x and y as 16.16 fixed point
std::atomic<ULONGLONG> g_pointer_moved{0};
}  // namespace

bool MenuPointer(float& mx, float& my) {
    if (GetTickCount64() - g_pointer_moved.load(std::memory_order_relaxed) > 250) return false;
    const uint64_t v = g_pointer.load(std::memory_order_relaxed);
    mx = float(int32_t(uint32_t(v >> 32))) / 65536.0f;
    my = float(int32_t(uint32_t(v))) / 65536.0f;
    return true;
}

// the side arrows of the highlighted setting (New Game: << 5 >>) under the cursor, from the game thread (-1 left,
// 1 right, 0 none): a click there steps the setting (keyboard_pad.cpp)
namespace {
std::atomic<int> g_arrow{0};
std::atomic<ULONGLONG> g_arrow_at{0};
}  // namespace
// XBE_MENU_CLICK=<s>:<x>,<y>;... (test aid): from s seconds after start the menu cursor is at menu point x,y and the
// left button is down from 0.3 s to 0.45 s after (keyboard_pad.cpp); seconds from the program's start, as the log counts
namespace {
const ULONGLONG g_test_start = GetTickCount64();
struct TestClick {
    float s, x, y;
};
const TestClick* TestClickNow(float& since) {
    static const std::vector<TestClick> at = [] {
        std::vector<TestClick> v;
        const char* e = std::getenv("XBE_MENU_CLICK");
        for (const char* p = e; p && *p;) {
            TestClick t{};
            if (std::sscanf(p, "%f:%f,%f", &t.s, &t.x, &t.y) == 3) v.push_back(t);
            p = std::strchr(p, ';');
            if (p) p++;
        }
        return v;
    }();
    if (at.empty()) return nullptr;
    const float now = float(GetTickCount64() - g_test_start) / 1000.0f;
    const TestClick* hit = nullptr;
    for (const TestClick& t : at)
        if (now >= t.s) hit = &t;
    if (hit) since = now - hit->s;
    return hit;
}
}  // namespace
bool TestMenuClickDown() {
    float since = 0;
    return TestClickNow(since) && since >= 0.3f && since < 0.45f;
}
bool MenuCursor(float& mx, float& my) {
    float since = 0;
    if (const TestClick* t = TestClickNow(since)) {
        mx = t->x;
        my = t->y;
        return true;
    }
    if (!g_pointer_moved.load(std::memory_order_relaxed)) return false;
    const uint64_t v = g_pointer.load(std::memory_order_relaxed);
    mx = float(int32_t(uint32_t(v >> 32))) / 65536.0f;
    my = float(int32_t(uint32_t(v))) / 65536.0f;
    return true;
}
void SetMenuArrow(int dir) {
    g_arrow.store(dir, std::memory_order_relaxed);
    g_arrow_at.store(GetTickCount64(), std::memory_order_relaxed);
}
int MenuArrow() {
    return GetTickCount64() - g_arrow_at.load(std::memory_order_relaxed) < 200 ? g_arrow.load(std::memory_order_relaxed) : 0;
}

int MenuHover() {
    static POINT last{};
    POINT pt;
    if (!GetCursorPos(&pt) || (std::abs(pt.x - last.x) <= 2 && std::abs(pt.y - last.y) <= 2)) return 0;
    last = pt;
    float px, py;
    gpu::PromptFrame pf;
    if (CursorOnPicture(px, py, pf) && pf.h > 0) {
        const float menu_w = pf.h * 4.0f / 3.0f, off = (pf.w - menu_w) * 0.5f;
        const float mx = (px * pf.w - off) / menu_w * 640.0f, my = py * 480.0f;
        g_pointer.store(uint64_t(uint32_t(int32_t(mx * 65536.0f))) << 32 | uint32_t(int32_t(my * 65536.0f)),
                        std::memory_order_relaxed);
        g_pointer_moved.store(GetTickCount64(), std::memory_order_relaxed);
    }
    return 0;
}

}  // namespace mechassault

#else
// mechassault-recomp patch (native Linux build): the cursor on the menus is Windows only: clicks on prompts do nothing
// special there
namespace mechassault {
int PromptUnderCursor() { return -1; }
int MenuHover() { return 0; }
bool MenuPointer(float&, float&) { return false; }
bool MenuCursor(float&, float&) { return false; }
bool TestMenuClickDown() { return false; }
void SetMenuArrow(int) {}
int MenuArrow() { return 0; }
}  // namespace mechassault
#endif
