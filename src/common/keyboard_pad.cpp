// mechassault-recomp (from the Breakdown port): keyboard and mouse buttons as controller port 1, rebindable in the F1
// menu's Controls section. Each control of the Xbox pad (buttons, triggers, d-pad, stick directions) takes up to two
// keys or mouse buttons, merged with a real pad on that port. The defaults follow MechAssault's own Normal layouts
// (Player Setup > Edit Profile > Controls, read in a scripted Windows run 2026-11-02): left stick move forward/back
// and left/right, right stick look up/down and rotate the torso; RT and A Fire Weapon, LT Cycle Weapons, X Select
// Energy Weapon, Y Select Ballistic Weapon, B Select Missile Weapon, left stick click Jump, right stick click Defense,
// Back Start Menu, White Scoreboard, Black Toggle Global/Team Chat. Mouse aiming is src/game/mouse_aim.cpp.
// Settings: the [bindings] table of settings.toml, by control name, each an array of key names ("W", "Mouse1", ...).
#include "common/app_build.h"  // MECHASSAULT_APP (native Linux build too)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "core/input.h"
#include "core/log.h"
#include "gpu/widescreen.h"

#ifdef MECHASSAULT_APP
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imgui.h>
#include <toml++/toml.hpp>
#include "app/app.h"
#include "app/overlay.h"
#endif

namespace bink {
bool BigMovieNow();  // sdk/runtime/xdk/bink.cpp: a movie the size of the screen is playing (a cutscene)
}
namespace mechassault {
bool CampaignPlay();  // src/game/cheats.cpp: player 1 is in a 'Mech in a campaign mission
bool InPlay();  // src/game/campaign.cpp: a mission is being played (not a menu or the pause menu)
bool MenuOverPlay();  // src/game/first_person.cpp: a menu is up over a game that goes on (a multiplayer pause menu)
int PromptUnderCursor();  // src/game/prompts.cpp: the control whose button prompt is under the cursor, -1 none
int MenuHover();          // src/game/prompts.cpp: publishes the cursor for the menus
bool StickUpLooksUp(int port);  // src/game/invert_y.cpp: the game's Invert Y Axis is Off
// src/game/staging_mouse.cpp: Staging's 'Mech (0) or Skin (1) cell of this PC's player under the cursor (-1 none),
// and a click on it, which cycles it
int StagingCellUnderCursor();
bool TestMenuClickDown();  // src/game/prompts.cpp: XBE_MENU_CLICK (test aid)
int NewGameClick();
bool StagingHostStart();  // src/game/staging_start.cpp: the host's Staging (Start Game is Start; Enter and a click on it too)  // src/game/bots_menu.cpp: on New Game a click is A (-1), nothing (0) or the row's >> (1)
void StagingCellClicked(int cell);
void FirstPersonPad(int port, const input::Pad& pad);  // src/game/first_person.cpp: its D-pad switches the view
void SwitchView(int port);
void PickShoulder(int port, int side);
int MenuArrow();          // src/game/prompts.cpp: the arrow under the cursor: a setting's side (-1, 1), a list's (-2, 2)
}

namespace mechassault {

// F1 > Controls (src/common/controls_page.cpp), settings.toml: which buttons the game's prompts show (0 the device used
// last, 1 the keyboard's and mouse's, 2 a controller's), and which controller's icons (0 the controller's own kind,
// 1 original Xbox: the game's own icons, 2 Xbox, 3 PlayStation, 4 Nintendo, 5 Steam Deck)
uint32_t g_button_prompts = 0;
uint32_t g_controller_icons = 0;

namespace {

enum Control : int {
    kA, kB, kX, kY, kBlack, kWhite, kLT, kRT,  // pad.analog order
    kStart, kBack, kL3, kR3,
    kDUp, kDDown, kDLeft, kDRight,
    kMoveUp, kMoveDown, kMoveLeft, kMoveRight,
    kLookUp, kLookDown, kLookLeft, kLookRight,
    kRestart, kSwitchView, kShoulder,  // the port's own: not a button of the pad
    kControls
};

struct ControlInfo {
    const char* key;    // settings name
    const char* label;  // F1 menu, the game's action in its Normal layout
};
constexpr ControlInfo kInfo[kControls] = {
    {"a", "Fire / menu select (A)"},
    {"b", "Select missile weapon / back (B)"},
    {"x", "Select energy weapon (X)"},
    {"y", "Select ballistic weapon (Y)"},
    {"black", "Toggle team chat (Black)"},
    {"white", "Scoreboard (White)"},
    {"left_trigger", "Cycle weapons (left trigger)"},
    {"right_trigger", "Fire weapon (right trigger)"},
    {"start", "Pause (Start)"},
    {"back", "Start menu (Back)"},
    {"left_thumb", "Jump jets (left stick click)"},
    {"right_thumb", "Defense (right stick click)"},
    {"dpad_up", "D-pad up"},
    {"dpad_down", "D-pad down"},
    {"dpad_left", "D-pad left"},
    {"dpad_right", "D-pad right"},
    {"move_forward", "Move forward"},
    {"move_back", "Move back"},
    {"move_left", "Move left"},
    {"move_right", "Move right"},
    // named for the right stick's up and down, which tilt the view down and up with the game's own Invert Y Axis on;
    // the keys keep their direction whatever it is set to (KeyboardPad), so the menu names what they do
    {"look_up", "Look down"},
    {"look_down", "Look up"},
    {"look_left", "Rotate torso left"},
    {"look_right", "Rotate torso right"},
    {"restart_mission", "Restart mission (asks first)"},
    {"switch_view", "Switch view (F1 > Camera > View)"},
    {"switch_shoulder", "Other shoulder (over-the-shoulder view)"},
};

constexpr int kSlots = 2;

#ifdef MECHASSAULT_APP
// Windows virtual-key codes; the mouse buttons are VK_LBUTTON (1), VK_RBUTTON (2), VK_MBUTTON (4), VK_XBUTTON1/2 (5, 6)
// the mouse wheel as two keys on codes Windows leaves unassigned: each notch is a short press
constexpr uint8_t kWheelUp = 0x0E, kWheelDown = 0x0F;
constexpr uint8_t kDefaults[kControls][kSlots] = {
    {VK_RETURN, 0},           // A: fire too, and Enter confirms in menus
    {VK_BACK, '3'},           // B: missile weapon; Backspace is back in menus
    {'1', 0},                 // X: energy weapon
    {'2', 0},                 // Y: ballistic weapon
    {'T', 0},                 // Black: team chat
    {VK_TAB, 0},              // White: scoreboard
    {VK_RBUTTON, 'Q'},        // LT: cycle weapons
    {VK_LBUTTON, 0},          // RT: fire
    {VK_ESCAPE, 0},           // Start
    {'M', 0},                 // Back: start menu
    {VK_SPACE, 0},            // L3: jump jets (hold)
    {VK_LSHIFT, 'F'},         // R3: defense
    {VK_UP, kWheelUp},        // d-pad: menus, and the wheel moves through them
    {VK_DOWN, kWheelDown},
    {VK_LEFT, 0},
    {VK_RIGHT, 0},
    {'W', 0},
    {'S', 0},
    {'A', 0},
    {'D', 0},
    {'K', 0},  // look down
    {'I', 0},  // look up
    {'J', 0},
    {'L', 0},
    {0, 0},  // restart mission: the player's to bind
    {'V', 0},  // switch view: original, over the shoulder, first person
    {'C', 0},  // other shoulder: only in that view
};

std::atomic<uint8_t> g_bind[kControls][kSlots];

void ResetBindings() {
    for (int c = 0; c < kControls; c++)
        for (int s = 0; s < kSlots; s++) g_bind[c][s] = kDefaults[c][s];
}
const bool g_reset = (ResetBindings(), true);

// names in the settings file and the menu
struct KeyName {
    uint8_t vk;
    const char* name;
};
constexpr KeyName kNames[] = {
    {VK_LBUTTON, "Mouse1"},  {VK_RBUTTON, "Mouse2"},  {VK_MBUTTON, "Mouse3"},     {VK_XBUTTON1, "Mouse4"},
    {VK_XBUTTON2, "Mouse5"}, {VK_BACK, "Backspace"},  {VK_TAB, "Tab"},            {VK_RETURN, "Enter"},
    {VK_PAUSE, "Pause"},     {VK_CAPITAL, "CapsLock"}, {VK_ESCAPE, "Escape"},     {VK_SPACE, "Space"},
    {VK_PRIOR, "PageUp"},    {VK_NEXT, "PageDown"},   {VK_END, "End"},            {VK_HOME, "Home"},
    {VK_LEFT, "Left"},       {VK_UP, "Up"},           {VK_RIGHT, "Right"},        {VK_DOWN, "Down"},
    {VK_INSERT, "Insert"},   {VK_DELETE, "Delete"},   {VK_NUMPAD0, "Num0"},       {VK_NUMPAD1, "Num1"},
    {VK_NUMPAD2, "Num2"},    {VK_NUMPAD3, "Num3"},    {VK_NUMPAD4, "Num4"},       {VK_NUMPAD5, "Num5"},
    {VK_NUMPAD6, "Num6"},    {VK_NUMPAD7, "Num7"},    {VK_NUMPAD8, "Num8"},       {VK_NUMPAD9, "Num9"},
    {VK_MULTIPLY, "Num*"},   {VK_ADD, "Num+"},        {VK_SUBTRACT, "Num-"},      {VK_DECIMAL, "Num."},
    {VK_DIVIDE, "Num/"},     {VK_F4, "F4"},           {VK_F5, "F5"},              {VK_F6, "F6"},
    {VK_F7, "F7"},           {VK_F8, "F8"},           {VK_F9, "F9"},              {VK_F10, "F10"},
    {VK_F11, "F11"},         {VK_F12, "F12"},         {VK_LSHIFT, "LShift"},      {VK_RSHIFT, "RShift"},
    {VK_LCONTROL, "LCtrl"},  {VK_RCONTROL, "RCtrl"},  {VK_LMENU, "LAlt"},         {VK_RMENU, "RAlt"},
    {VK_OEM_1, ";"},         {VK_OEM_PLUS, "="},      {VK_OEM_COMMA, ","},        {VK_OEM_MINUS, "-"},
    {VK_OEM_PERIOD, "."},    {VK_OEM_2, "/"},         {VK_OEM_3, "`"},            {VK_OEM_4, "["},
    {VK_OEM_5, "\\"},        {VK_OEM_6, "]"},         {VK_OEM_7, "'"},
    {kWheelUp, "WheelUp"},   {kWheelDown, "WheelDown"},
};

// F1 to F3 belong to the settings menu, the FPS counter and frame capture; the plain Shift, Ctrl and Alt codes
// stand for either side, and their sided codes are offered instead
bool Bindable(int vk) {
    if (vk <= 0 || vk > 0xFE || vk == VK_F1 || vk == VK_F2 || vk == VK_F3 || vk == VK_F8) return false;
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN || vk == VK_CANCEL)
        return false;
    return true;
}

std::string Name(uint8_t vk) {
    if (!vk) return "";
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, char(vk));
    for (const KeyName& k : kNames)
        if (k.vk == vk) return k.name;
    char s[8];
    std::snprintf(s, sizeof(s), "VK%02X", vk);
    return s;
}

uint8_t Parse(const std::string& s) {
    if (s.size() == 1 && ((s[0] >= '0' && s[0] <= '9') || (s[0] >= 'A' && s[0] <= 'Z'))) return uint8_t(s[0]);
    if (s.size() == 1 && s[0] >= 'a' && s[0] <= 'z') return uint8_t(s[0] - 'a' + 'A');
    for (const KeyName& k : kNames)
        if (_stricmp(s.c_str(), k.name) == 0) return k.vk;
    unsigned v = 0;
    if (std::sscanf(s.c_str(), "VK%2X", &v) == 1 && Bindable(int(v))) return uint8_t(v);
    return 0;
}

// wheel notches waiting (+ up, - down), each played as a press of kHold ms and a gap of kGap ms, so that a game
// polling once a frame sees every one; the window thread adds them, the game's and the menu's threads read
std::mutex g_wheel_lock;
int g_wheel_queue = 0, g_wheel_rest = 0, g_wheel_dir = 0, g_wheel_seen = 0;
ULONGLONG g_wheel_until = 0;
constexpr ULONGLONG kHold = 80, kGap = 50;
constexpr int kMaxQueued = 3;

// the press playing now: 1 up, -1 down, 0 none
int WheelNow() {
    std::lock_guard l(g_wheel_lock);
    ULONGLONG now = GetTickCount64();
    if (g_wheel_dir && now < g_wheel_until) return g_wheel_dir;
    if (g_wheel_dir && now < g_wheel_until + kGap) return 0;
    g_wheel_dir = 0;
    if (g_wheel_queue) {
        g_wheel_dir = g_wheel_queue > 0 ? 1 : -1;
        g_wheel_queue -= g_wheel_dir;
        g_wheel_until = now + kHold;
    }
    return g_wheel_dir;
}

void ClearWheel() {
    std::lock_guard l(g_wheel_lock);
    g_wheel_queue = g_wheel_rest = 0;
}

// the last direction turned since the binding list began listening, once
int TakeWheelSeen() {
    std::lock_guard l(g_wheel_lock);
    int d = g_wheel_seen;
    g_wheel_seen = 0;
    return d;
}

bool g_keys_elsewhere = false;  // XBE_MENU_CLICK (test aid) in a window without focus: no key or button is this one's
bool Down(int vk) {
    if (g_keys_elsewhere) return false;
    if (vk == kWheelUp) return WheelNow() > 0;
    if (vk == kWheelDown) return WheelNow() < 0;
    // mechassault-recomp patch (j, 2026-12-24): Enter pressed with Alt switches fullscreen (main.cpp), so it presses
    // nothing in the game until it is let go, even if Alt comes up first
    if (vk == VK_RETURN) {
        static bool eaten = false;
        bool down = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
        if (!down) eaten = false;
        else if (GetAsyncKeyState(VK_MENU) & 0x8000) eaten = true;
        return down && !eaten;
    }
    return vk && (GetAsyncKeyState(vk) & 0x8000) != 0;
}
// in a menu the left and right mouse buttons are select and back, whatever they are bound to in play
bool g_menu = true;
// mechassault-recomp patch: typing a pass code (src/game/online_menu.cpp): the keys that type are not pad controls
bool g_typing_now = false;
bool TypingKey(int vk) {
    return (vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') || (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) ||
           vk == VK_BACK || vk == VK_SPACE || vk == VK_RETURN || vk == VK_ESCAPE || vk == VK_DELETE;
}
// Escape goes back in menus (j 2026-12-29: "esc will go back in menus") and still pauses in play: where Escape is bound
// to Start (the default), it presses B instead of Start while a menu is up. What it is decided as it goes down and holds
// until it is let go, so the Escape that opens the pause menu does not turn into B as the menu comes up
bool g_esc_back = false;
bool Held(int c) {
    for (int s = 0; s < kSlots; s++) {
        uint8_t vk = g_bind[c][s];
        if (g_esc_back && vk == VK_ESCAPE && c == kStart) continue;
        if (g_menu && (vk == VK_LBUTTON || vk == VK_RBUTTON)) continue;
        if (g_typing_now && TypingKey(vk)) continue;
        if (!g_menu && (vk == kWheelUp || vk == kWheelDown)) continue;  // in play the wheel cycles weapons
        if (Down(vk)) return true;
    }
    return false;
}

#endif

// mechassault-recomp patch: typing (src/game/online_menu.cpp). While the game's keyboard asks for an Online Play pass
// code, keys type into it: letters and digits, Backspace and Enter (Done) come from the window's WM_CHAR, and those
// keys, Space and Escape press no pad control meanwhile (Escape is Back, as B). TypingFrame is called each frame the
// keyboard asks; a quarter of a second without one ends it
std::atomic<int64_t> g_typing_until{0};
std::mutex g_typed_lock;
std::string g_typed;
constexpr size_t kMaxTyped = 32;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
bool Typing() { return NowMs() < g_typing_until.load(); }

}  // namespace

void TypingFrame() {
    if (!Typing()) {  // a new visit: nothing typed before it counts
        std::lock_guard l(g_typed_lock);
        g_typed.clear();
    }
    g_typing_until = NowMs() + 250;
}

std::string TakeTyped() {
    std::lock_guard l(g_typed_lock);
    std::string out;
    out.swap(g_typed);
    return out;
}

// mechassault-recomp patch: the clipboard (j 2026-12-15: paste a pass code with Ctrl+V, copy the host's with Ctrl+C).
// A paste is queued as '\x16' among the typed keys and its text (printable ASCII, 128 characters at most) is kept for
// TakePasted; the code keyboard picks the code out of it. Ctrl+C copies what OfferCopy offered in the last half second
namespace {
std::string g_pasted;
std::string g_copy_text;
int64_t g_copy_until = 0, g_copied_at = -100000;

std::string ClipboardText() {
    std::string out;
#if defined(_WIN32)
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
            for (size_t i = 0; w[i] && i < 4096 && out.size() < 128; i++)
                if (w[i] >= 0x20 && w[i] < 0x7F) out.push_back(char(w[i]));
                else if (w[i] == '\t' || w[i] == '\n' || w[i] == '\r') out.push_back(' ');
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
#endif
    return out;
}

bool SetClipboardText(const std::string& text) {
#if defined(_WIN32)
    if (text.empty() || !OpenClipboard(nullptr)) return false;
    bool ok = false;
    EmptyClipboard();
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        if (auto* w = static_cast<wchar_t*>(GlobalLock(g))) {
            for (size_t i = 0; i < text.size(); i++) w[i] = wchar_t(uint8_t(text[i]));
            w[text.size()] = 0;
            GlobalUnlock(g);
            ok = SetClipboardData(CF_UNICODETEXT, g) != nullptr;
        }
        if (!ok) GlobalFree(g);
    }
    CloseClipboard();
    return ok;
#else
    (void)text;
    return false;
#endif
}

}  // namespace

std::string TakePasted() {
    std::lock_guard l(g_typed_lock);
    std::string out;
    out.swap(g_pasted);
    return out;
}

// each frame a screen shows something worth copying (Staging, the host's pass code)
void OfferCopy(const std::string& text) {
    std::lock_guard l(g_typed_lock);
    g_copy_text = text;
    g_copy_until = NowMs() + 500;
}
// Ctrl+C copied it within the last ms milliseconds
bool CopiedWithin(int ms) {
    std::lock_guard l(g_typed_lock);
    return NowMs() - g_copied_at < ms;
}

// window thread, WM_CHAR: a letter or digit (upper case), '\b' Backspace, '\r' Enter, '\x7f' Delete (WM_KEYDOWN),
// '\x16' Ctrl+V (a paste); Ctrl+C copies what is offered
void OnChar(uint32_t c) {
    if (c == 3) {
        std::string text;
        {
            std::lock_guard l(g_typed_lock);
            if (NowMs() < g_copy_until) text = g_copy_text;
        }
        if (!text.empty() && SetClipboardText(text)) {
            std::lock_guard l(g_typed_lock);
            g_copied_at = NowMs();
            LOGI("online: the pass code was copied to the clipboard");
        }
        return;
    }
    if (!Typing()) return;
    char k = 0;
    if (c >= 'a' && c <= 'z') k = char(c - 'a' + 'A');
    else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) k = char(c);
    else if (c == 8) k = '\b';
    else if (c == 13) k = '\r';
    else if (c == 0x7F) k = '\x7f';
    else if (c == 0x16) k = '\x16';
    if (!k) return;
    const std::string pasted = k == '\x16' ? ClipboardText() : std::string();
    std::lock_guard l(g_typed_lock);
    if (g_typed.size() >= kMaxTyped) return;
    g_typed.push_back(k);
    if (k == '\x16') g_pasted = pasted;
}

// WM_MOUSEWHEEL (mouse_look.cpp passes it on): whole notches are queued, turning back drops the other way's
void OnWheel(int delta) {
#ifdef MECHASSAULT_APP
    std::lock_guard l(g_wheel_lock);
    g_wheel_rest += delta;
    int notches = g_wheel_rest / WHEEL_DELTA;
    g_wheel_rest -= notches * WHEEL_DELTA;
    if (!notches) return;
    // mechassault-recomp patch: in play each notch is a Cycle Weapons press (LT, which only goes forward through the
    // three weapon kinds): down one, up two, which comes back to the previous kind
    if (!g_menu) notches = notches > 0 ? notches * 2 : notches;
    if ((notches > 0) != (g_wheel_queue > 0)) g_wheel_queue = 0;
    g_wheel_queue = std::clamp(g_wheel_queue + notches, -kMaxQueued, kMaxQueued);
    g_wheel_seen = notches > 0 ? 1 : -1;
#else
    (void)delta;
#endif
}

// the first key bound to a control (A 0, B 1, X 2, Y 3, Start 8, Back 9: Control's order) and its name, for the
// button prompts (src/game/prompts.cpp); 0 and "" when unbound
uint8_t BoundVk(int control) {
#ifdef MECHASSAULT_APP
    if (control < 0 || control >= kControls) return 0;
    for (int s = 0; s < kSlots; s++)
        if (uint8_t vk = g_bind[control][s]) return vk;
#else
    (void)control;
#endif
    return 0;
}
std::string BoundName(int control) {
#ifdef MECHASSAULT_APP
    return Name(BoundVk(control));
#else
    (void)control;
    return "";
#endif
}

// The device the player used last, for the button prompts (src/game/prompts.cpp): when the keyboard or a mouse button,
// and when a controller, and which port that one is on. A stick counts only well past its rest and the mouse only by its
// buttons and wheel, so neither a worn stick's drift nor a nudged mouse swaps the prompts.
namespace {
std::atomic<int64_t> g_keyboard_ms{0}, g_pad_ms{0};
std::atomic<int> g_pad_port{0};
std::atomic<uint8_t> g_real_pads{0};  // controllers plugged in, a bit a port
bool PadActive(const input::Pad& p) {
    if (p.buttons) return true;
    for (uint8_t a : p.analog)
        if (a > 0x40) return true;
    // half way, past the largest dead zone there is to choose (40%)
    for (int16_t v : {p.lx, p.ly, p.rx, p.ry})
        if (v > 16384 || v < -16384) return true;
    return false;
}
void NotePad(int port, const input::Pad& pad) {
    if (port < 0 || port > 3) return;
    const uint8_t bit = uint8_t(1u << port);
    if (!pad.connected) {
        g_real_pads &= uint8_t(~bit);
        return;
    }
    g_real_pads |= bit;
    if (PadActive(pad)) {
        g_pad_ms = NowMs();
        g_pad_port = port;
    }
}
}  // namespace

void NoteKeyboardUse() { g_keyboard_ms = NowMs(); }  // tests (pad_script.cpp)
// F1 > Controls opens on this set (controls_page.cpp): the keyboard or mouse was used after any controller, or none is
// plugged in, whatever Button prompts says
bool UsingKeyboard() { return !g_real_pads.load() || g_keyboard_ms.load() > g_pad_ms.load(); }
bool PromptsForKeyboard() {
    if (g_button_prompts == 1) return true;
    if (g_button_prompts == 2) return false;
    return !g_real_pads.load() || g_keyboard_ms.load() > g_pad_ms.load();
}

// the kind of icons a controller gets: the setting, or the kind of the controller used last (another one plugged in when
// that one is gone)
int ControllerIconStyle() {
    if (g_controller_icons >= 1 && g_controller_icons <= 5) return int(g_controller_icons);
#ifdef MECHASSAULT_APP
    input::Family f = input::PadFamily(g_pad_port.load());
    for (int p = 0; p < 4 && f == input::Family::None; p++) f = input::PadFamily(p);
    switch (f) {
        case input::Family::OriginalXbox: return 1;
        case input::Family::PlayStation: return 3;
        case input::Family::Nintendo: return 4;
        case input::Family::SteamDeck: return 5;
        default: return 2;
    }
#else
    return 2;
#endif
}

// Restart mission (a key of the player's choice): the game's own pause menu, opened and walked to its question (Abort
// mission and restart?), which is left for the player to answer. Campaign missions only
void AskRestart() {
#ifdef MECHASSAULT_APP
    if (!g_menu && !app::MenuOpen() && !input::Tapping() && CampaignPlay()) input::QueueTaps("S---DA");
#endif
}

void KeyboardPad(int port, input::Pad& pad) {
    NotePad(port, pad);  // still the controller's own report here
    FirstPersonPad(port, pad);
#ifdef MECHASSAULT_APP
    if (port != 0) return;
    const uint8_t pad_a = pad.analog[kA];  // the controller's own A, not the keyboard's or the mouse's
    // menus: left click selects (A), right click goes back (B); in play they keep their bindings (fire, cycle weapons).
    // A change counts once it has held for 0.1 s: the word flickers for a frame as one screen gives way to the next
    {
        static bool pending = false;
        static std::chrono::steady_clock::time_point since;
        bool menu = !InPlay() || MenuOverPlay();
        auto now = std::chrono::steady_clock::now();
        if (menu == g_menu) {
            pending = false;
        } else if (!pending) {
            pending = true;
            since = now;
        } else if (now - since >= std::chrono::milliseconds(100)) {
            pending = false;
            g_menu = menu;
            LOGI("input: %s", g_menu ? "menu (clicks select and go back)" : "play (clicks fire and cycle weapons)");
        }
    }
    gpu::wide::g_hud_learn = !g_menu;  // HUD pieces are learnt in play only (d3d12 HudShift); the build tag shows
                                       // on the title screen (app/overlay.cpp)
    if (app::MenuOpen()) ClearWheel();  // the wheel scrolls the menu, not the game behind it
    g_typing_now = g_menu && Typing();
    // the keyboard stays plugged in while another window has focus: no "reconnect the controller" pause on alt-tab
    pad.connected = true;
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    const bool elsewhere = !fg || !GetWindowThreadProcessId(fg, &pid) || pid != GetCurrentProcessId();
    static const bool test_clicks = std::getenv("XBE_MENU_CLICK") != nullptr;
    if (elsewhere && !test_clicks) return;
    g_keys_elsewhere = elsewhere;  // the test's clicks go on in the background, the keyboard's do not
    {  // the keyboard or mouse in use: a bound key held, a click, a turn of the wheel
        bool used = Down(VK_LBUTTON) || Down(VK_RBUTTON) || WheelNow() != 0;
        for (int c = 0; c < kControls && !used; c++) used = Held(c);
        if (used) g_keyboard_ms = NowMs();
    }
    {
        static bool was_restart = false;
        const bool restart = Held(kRestart);
        if (restart && !was_restart) AskRestart();
        was_restart = restart;
        static bool was_switch = false;
        const bool change = Held(kSwitchView);
        if (change && !was_switch && !g_menu && !app::MenuOpen()) SwitchView(0);
        was_switch = change;
        static bool was_shoulder = false;
        const bool shoulder = Held(kShoulder);
        if (shoulder && !was_shoulder && !g_menu && !app::MenuOpen()) PickShoulder(0, 0);
        was_shoulder = shoulder;
    }
    {  // Escape: Back in a menu, Start in play (g_esc_back)
        static bool was_esc = false;
        const bool esc = Down(VK_ESCAPE) && !g_typing_now;
        if (esc && !was_esc) {
            const bool on_start = g_bind[kStart][0] == VK_ESCAPE || g_bind[kStart][1] == VK_ESCAPE;
            g_esc_back = on_start && g_menu && !app::MenuOpen() && !::bink::BigMovieNow();  // a cutscene: Start skips it
        }
        if (!esc) g_esc_back = false;
        was_esc = esc;
    }
    // buttons: dpad up/down/left/right, start, back, left thumb, right thumb
    const int kButtons[] = {kDUp, kDDown, kDLeft, kDRight, kStart, kBack, kL3, kR3};
    for (int i = 0; i < 8; i++)
        if (Held(kButtons[i])) pad.buttons |= uint16_t(1u << i);
    // analog: A B X Y black white left trigger right trigger
    for (int i = 0; i < 8; i++)
        if (Held(kA + i)) pad.analog[i] = 0xFF;
    // a click on a button prompt (the 2 of "2 'Mech Stats") presses that button; on the player's 'Mech or Skin in
    // Staging it cycles them (src/game/staging_mouse.cpp, j 2026-12-20) and presses nothing; anywhere else it is A
    constexpr int kClickTaken = -2;
    static int clicked = -1;
    static bool was_down = false;
    bool down = Down(VK_LBUTTON) || TestMenuClickDown();
    if (g_menu && down && !was_down) {
        clicked = PromptUnderCursor();
        if (clicked < 0)
            if (int cell = StagingCellUnderCursor(); cell >= 0) {
                StagingCellClicked(cell);
                clicked = kClickTaken;
            }
        if (clicked == -1)
            if (int arrow = MenuArrow())  // a setting's << or >> steps it; a list's arrow above or below scrolls it
                clicked = arrow == -1 ? kDLeft : arrow == 1 ? kDRight : arrow < 0 ? kDUp : kDDown;
        if (clicked == -1)  // New Game: A starts the game (its prompt says Start Game), a click on a row steps it
            if (int ng = NewGameClick(); ng >= 0) clicked = ng ? kDRight : kClickTaken;
        if (clicked == -1 && StagingHostStart()) clicked = kClickTaken;  // the host's Staging: only the prompt starts
    }
    if (!down) clicked = -1;
    was_down = down;
    if (g_menu && down && clicked != kClickTaken) {
        if (clicked == kDUp || clicked == kDDown) pad.buttons |= uint16_t(clicked == kDUp ? 1u : 2u);
        else if (clicked == kDLeft || clicked == kDRight) pad.buttons |= uint16_t(1u << (2 + clicked - kDLeft));
        else if (clicked == kStart || clicked == kBack) pad.buttons |= uint16_t(1u << (4 + clicked - kStart));
        else if (clicked >= kA && clicked <= kRT) pad.analog[clicked] = 0xFF;
        else pad.analog[kA] = 0xFF;
    }
    if (g_menu && Down(VK_RBUTTON)) pad.analog[kB] = 0xFF;
    if (g_typing_now && Down(VK_ESCAPE)) pad.analog[kB] = 0xFF;  // typing: Escape leaves, as B
    if (g_esc_back) pad.analog[kB] = 0xFF;  // a menu: Escape goes back, as B
    // mechassault-recomp patch: the cursor for the menus' highlight (src/game/prompts.cpp, src/game/menu_hover.cpp).
    // Within a scrolling list (Select Mission, the profiles) the cursor no longer walks the highlight; the wheel and
    // the list's arrows above and below it do (j 2026-12-07)
    if (g_menu && !app::MenuOpen()) MenuHover();
    if (!g_menu && WheelNow()) pad.analog[kLT] = 0xFF;
    // sticks: full deflection, only where the real pad is centred
    auto axis = [](int minus, int plus) { return int16_t((Held(plus) ? 32767 : 0) - (Held(minus) ? 32767 : 0)); };
    if (int16_t v = axis(kMoveLeft, kMoveRight)) pad.lx = v;
    if (int16_t v = axis(kMoveDown, kMoveUp)) pad.ly = v;
    if (int16_t v = axis(kLookLeft, kLookRight)) pad.rx = v;
    // the look keys keep their direction (K down, I up) when the game's Invert Y Axis is Off (src/game/invert_y.cpp)
    if (int16_t v = axis(kLookDown, kLookUp)) pad.ry = StickUpLooksUp(port) ? int16_t(-v) : v;
    // the host's Staging starts the game with Start (j 2026-12-29: "it should be enter I guess or clickable"): Enter and
    // a click on the Start Game prompt are the keyboard's and the mouse's A there, so they press Start instead
    if (g_menu && StagingHostStart() && pad.analog[kA] && !pad_a) {
        pad.analog[kA] = 0;
        pad.buttons |= uint16_t(1u << 4);
    }
#else
    (void)port;
    (void)pad;
#endif
}

// settings.toml [bindings]: a control missing there keeps its default; an empty array leaves it unbound
void LoadBindings(const void* table) {
#ifdef MECHASSAULT_APP
    const toml::table& t = *static_cast<const toml::table*>(table);
    const toml::table* b = t["bindings"].as_table();
    if (!b) return;
    for (int c = 0; c < kControls; c++) {
        const toml::array* keys = (*b)[kInfo[c].key].as_array();
        if (!keys) continue;
        for (int s = 0; s < kSlots; s++) {
            uint8_t vk = 0;
            if (s < int(keys->size()))
                if (auto name = (*keys)[size_t(s)].value<std::string>()) vk = Parse(*name);
            g_bind[c][s] = vk;
        }
    }
    // a file from before a control had its own key keeps a key it gave to something else
    for (int added : {kSwitchView, kShoulder}) {
        if (b->contains(kInfo[added].key)) continue;
        const uint8_t key = kDefaults[added][0];
        for (int c = 0; c < kControls; c++)
            if (c != added && (g_bind[c][0] == key || g_bind[c][1] == key)) g_bind[added][0] = 0;
    }
#else
    (void)table;
#endif
}

void SaveBindings(void* table) {
#ifdef MECHASSAULT_APP
    toml::table b;
    for (int c = 0; c < kControls; c++) {
        toml::array keys;
        for (int s = 0; s < kSlots; s++)
            if (uint8_t vk = g_bind[c][s]) keys.push_back(Name(vk));
        b.insert(kInfo[c].key, std::move(keys));
    }
    static_cast<toml::table*>(table)->insert_or_assign("bindings", std::move(b));
#else
    (void)table;
#endif
}

// F1 > Controls' keyboard and mouse set, under the mouse settings: click a binding, then press a key or mouse button
void BindingsMenu() {
#ifdef MECHASSAULT_APP
    static int listen_control = -1, listen_slot = 0;
    static bool released = false;  // every key up since listening began, so the click that started it is not taken
    static double listen_start = 0;
    app::Heading("Keys");
    app::Rows(false);  // the bindings are a table of their own
    // listening: the first key or mouse button pressed after all were released; nothing for 5 seconds cancels
    bool just_bound = false;  // a right-click that was just bound is not also a clear
    if (listen_control >= 0) {
        int pressed = 0;
        bool any = false;
        if (int wheel = TakeWheelSeen(); wheel && released) pressed = wheel > 0 ? kWheelUp : kWheelDown;
        for (int vk = 1; vk <= 0xFE; vk++) {
            if (vk == kWheelUp || vk == kWheelDown || !Bindable(vk) || !Down(vk)) continue;
            any = true;
            if (!pressed) pressed = vk;
        }
        if (!released) {
            released = !any;
        } else if (pressed) {
            g_bind[listen_control][listen_slot] = uint8_t(pressed);
            listen_control = -1;
            just_bound = true;
            app::Save();
        }
        if (listen_control >= 0 && ImGui::GetTime() - listen_start > 5) listen_control = -1;
    }
    if (ImGui::BeginTable("##bindings", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Second key", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (int c = 0; c < kControls; c++) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(kInfo[c].label);
            for (int s = 0; s < kSlots; s++) {
                ImGui::TableNextColumn();
                ImGui::PushID(c * kSlots + s);
                bool listening = listen_control == c && listen_slot == s;
                std::string text = listening ? "press a key..." : Name(g_bind[c][s]);
                if (text.empty()) text = "-";
                if (ImGui::Button(text.c_str(), ImVec2(-FLT_MIN, 0)) && !listening) {
                    listen_control = c;
                    listen_slot = s;
                    released = false;
                    listen_start = ImGui::GetTime();
                    TakeWheelSeen();  // only a turn from now on
                }
                app::Hint("Click, then press a key, mouse button or wheel within 5 seconds. Right-click clears it. F1, "
                          "F2, F3 and F8 stay the menu's.");
                if (!just_bound && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    g_bind[c][s] = 0;
                    if (listening) listen_control = -1;
                    app::Save();
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    // Reset keys went to the menu's Reset page (7-page menu, j 2026-12-27: ResetKeys below)
#endif
}

// F1 > Controls' Reset page (keyboard and mouse): every key back to its default (controls_page.cpp ResetKeyboardPage)
void ResetKeys() { ResetBindings(); }

}  // namespace mechassault
