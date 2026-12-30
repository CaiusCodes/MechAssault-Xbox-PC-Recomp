// controllers through SDL: Xbox, PlayStation and Switch pads read into the console controller's report
#include "core/input.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <cmath>
#include <iterator>
#include <mutex>
#include <utility>

#ifdef _WIN32  // mechassault-recomp patch (from Breakdown): SteamVirtualGamepadInfo dropped under Wine
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <stdlib.h>
#endif

#include <SDL3/SDL.h>

#include "app/app.h"
#include "core/log.h"

namespace input {

namespace {

// a controller takes the lowest free port when it is plugged in and keeps it until it is unplugged
std::mutex g_lock;
bool g_sdl = false;
SDL_Gamepad* g_pads[4] = {};

void AddPad(SDL_JoystickID id) {
    for (SDL_Gamepad* pad : g_pads)
        if (pad && SDL_GetGamepadID(pad) == id) return;
    SDL_Gamepad** slot = std::find(std::begin(g_pads), std::end(g_pads), nullptr);
    if (slot == std::end(g_pads)) return;
    *slot = SDL_OpenGamepad(id);
    const char* name = *slot ? SDL_GetGamepadName(*slot) : SDL_GetError();
    // mechassault-recomp patch: at Report level, with the USB ids and SDL's type, so a player's log says which pad it was
    if (*slot) {
        const char* type = SDL_GetGamepadStringForType(SDL_GetGamepadType(*slot));
        LOGR("input: controller %d plugged in: %s (vendor %04X product %04X, %s)", int(slot - g_pads) + 1,
             name ? name : "", SDL_GetGamepadVendor(*slot), SDL_GetGamepadProduct(*slot), type ? type : "unknown type");
    } else {
        LOGR("input: controller %d failed to open: %s", int(slot - g_pads) + 1, name ? name : "");
    }
}

void RemovePad(SDL_JoystickID id) {
    for (int i = 0; i < 4; i++) {
        if (!g_pads[i] || SDL_GetGamepadID(g_pads[i]) != id) continue;
        SDL_CloseGamepad(g_pads[i]);
        g_pads[i] = nullptr;
        LOGR("input: controller %d unplugged", i + 1);  // mechassault-recomp patch: Report level
    }
}

// once a millisecond at most, however many ports and threads read
void UpdatePads() {
    static uint64_t last = 0;
    uint64_t now = SDL_GetTicks();
    if (!g_sdl || now == last) return;
    last = now;
#ifndef _WIN32
    // breakdown-recomp patch (native Linux build): SDL owns the window here too, so the main thread pumps the events
    // (and passes the controllers' comings and goings on, DeviceEvent); the pads' state is read fresh here
    SDL_UpdateGamepads();
#else
    SDL_PumpEvents();
    SDL_Event e;
    while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) {
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) AddPad(e.gdevice.which);
        else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) RemovePad(e.gdevice.which);
    }
#endif
}

// breakdown-recomp patch: Back and Start together open the PC menu. Read under g_lock by the game's polls and the
// menu's, whichever comes first, so the game never sees that Start.
bool g_combo_down = false;     // Back and Start both held on some controller
bool g_combo_pending = false;  // pressed, not yet read by the menu
bool g_combo_latch = false;    // kept from the game until Back and Start are both let go
// the menu closed: a port's buttons kept from the game until all of them are let go. One for each port: the
// controller-ports thread (xapi.cpp) polls all four every 250 ms, and an empty port, with nothing held, cleared a
// single flag while the B that closed the menu was still down on port 0, which then reached the game (issue #19)
bool g_menu_was_open[4] = {};

void UpdateCombo() {
    bool both = false, either = false;
    for (SDL_Gamepad* pad : g_pads) {
        if (!pad) continue;
        bool start = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START);
        bool back = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK);
        both |= start && back;
        either |= start || back;
    }
    if (both && !g_combo_down) {
        g_combo_pending = true;
        g_combo_latch = true;
    }
    g_combo_down = both;
    if (!either) g_combo_latch = false;
}

}  // namespace

void Init() {
    if (g_sdl) return;  // started already for the game code window
    // WGI reads the triggers apart and HIDAPI takes PlayStation and Switch pads. Reads come from the guest's threads,
    // so SDL's own thread takes the device notices.
    SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
#ifdef _WIN32
    // mechassault-recomp patch (from Breakdown, j 2026-11-29 on the Steam Deck in Game Mode: sticks crossed): started by
    // Steam, the game gets Steam Input's virtual Xbox 360 pad (28DE:11FF) and SteamVirtualGamepadInfo, a file telling
    // SDL to present it as the real controller (a "Steam Deck Controller", 28DE:1205). The Linux SDL skips it under
    // Wine, but this Windows SDL reads it (the Unix path works from Z:) and the Deck's mapping applied to the 360 pad's
    // report crosses the sticks and buttons. Under Wine the file is dropped, so the pad stays an Xbox 360 pad read
    // through XInput as Proton games do (WGI off). Without Steam, HIDAPI still reads the Deck's own controls.
    if (app::OnWine()) {
        SetEnvironmentVariableA("SteamVirtualGamepadInfo", nullptr);
        _putenv_s("SteamVirtualGamepadInfo", "");
        SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
        SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "1");
        LOGR("input: under Wine: XInput on, WGI off, SteamVirtualGamepadInfo dropped");
    }
#endif
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        LOGE("input: SDL failed to start, no controllers: %s", SDL_GetError());
        return;
    }
    int v = SDL_GetVersion();
    LOGI("input: SDL %d.%d.%d", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));
    std::lock_guard lock(g_lock);
    g_sdl = true;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; i++) AddPad(ids[i]);
        SDL_free(ids);
    }
}

// mechassault-recomp patch: a controller is plugged in (the button prompts follow it)
bool AnyController() {
    std::lock_guard lock(g_lock);
    return std::any_of(std::begin(g_pads), std::end(g_pads), [](SDL_Gamepad* p) { return p != nullptr; });
}

// mechassault-recomp patch (from Breakdown): the kind of a port's controller
Family PadFamily(int port) {
    std::lock_guard lock(g_lock);
    SDL_Gamepad* pad = port >= 0 && port < 4 ? g_pads[port] : nullptr;
    if (!pad) return Family::None;
    const uint16_t vendor = SDL_GetGamepadVendor(pad), product = SDL_GetGamepadProduct(pad);
    const SDL_GamepadType type = SDL_GetGamepadType(pad);
    // the console's own controllers, behind an adapter: SDL has no type for them
    if (vendor == 0x045E)
        for (uint16_t p : {0x0202, 0x0285, 0x0287, 0x0288, 0x0289})
            if (product == p) return Family::OriginalXbox;
    switch (type) {
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5: return Family::PlayStation;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        case SDL_GAMEPAD_TYPE_GAMECUBE: return Family::Nintendo;
        default: break;
    }
    // the Steam Deck's controls, read directly (28DE:1205) or through Steam Input, whose virtual pad (Valve's too)
    // Steam's SteamDeck=1 marks as on a Deck
    const char* name = SDL_GetGamepadName(pad);
    const char* deck = std::getenv("SteamDeck");
    if ((vendor == 0x28DE && product == 0x1205) || (name && std::strstr(name, "Steam Deck")) ||
        (vendor == 0x28DE && deck && std::strcmp(deck, "1") == 0))
        return Family::SteamDeck;
    return type == SDL_GAMEPAD_TYPE_XBOX360 || type == SDL_GAMEPAD_TYPE_XBOXONE ? Family::Xbox : Family::Other;
}

// mechassault-recomp patch: developers' tests (pad scripts' "plug" and "unplug")
void SimulatePad(uint16_t vendor, uint16_t product) {
    static SDL_JoystickID made = 0;
    std::lock_guard lock(g_lock);
    if (!g_sdl) return;
    if (made) SDL_DetachVirtualJoystick(made);
    made = 0;
    if (!vendor) return;
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id = vendor;
    desc.product_id = product;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    made = SDL_AttachVirtualJoystick(&desc);
    LOGR("input: a simulated controller %04X:%04X: %s", vendor, product, made ? "plugged in" : SDL_GetError());
}

#ifndef _WIN32
// mechassault-recomp patch (from Breakdown) (native Linux build): the main thread's event loop passes these on
void DeviceEvent(uint32_t id, bool added) {
    std::lock_guard lock(g_lock);
    if (!g_sdl) return;
    if (added) AddPad(SDL_JoystickID(id));
    else RemovePad(SDL_JoystickID(id));
}
#endif

namespace {
std::mutex g_read_lock;
Pad g_title_read[4];
}  // namespace
void NoteTitleRead(int port, const Pad& pad) {
    if (port < 0 || port >= 4) return;
    std::lock_guard lock(g_read_lock);
    g_title_read[port] = pad;
}
Pad LastTitleRead(int port) {
    if (port < 0 || port >= 4) return {};
    std::lock_guard lock(g_read_lock);
    return g_title_read[port];
}

namespace {
std::mutex g_tap_lock;
std::string g_taps;
std::chrono::steady_clock::time_point g_tap_start;
void ApplyTaps(Pad& p) {
    std::lock_guard lock(g_tap_lock);
    if (g_taps.empty()) return;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_tap_start).count();
    const size_t i = size_t(ms / 240);
    if (i >= g_taps.size()) {
        g_taps.clear();
        return;
    }
    if (ms % 240 >= 120) return;  // let go between presses
    p.connected = true;
    switch (g_taps[i]) {
        case 'U': p.buttons |= 1; break;
        case 'D': p.buttons |= 2; break;
        case 'L': p.buttons |= 4; break;
        case 'R': p.buttons |= 8; break;
        case 'A': p.analog[0] = 0xFF; break;
        case 'B': p.analog[1] = 0xFF; break;
        case 'S': p.buttons |= 16; break;
        default: break;  // '-': wait one press
    }
}
}  // namespace
// mechassault-recomp patch: the game restarts itself at once on the press that closes "the host left" after a match
// (kernel::Relaunch, --relaunched): that button, still down as the new run starts, is kept from it until let go, or
// the screen it lands on takes it for a press of its own (the LAN games list: "Select a game before attempting to join")
// Only what was down before: the old run says which buttons those were (KeepHeldForRestart), and what is down at a
// port's first report was pressed in between. Every press of the first 2.5 s used to count as from before, and was lost:
// a player back in the LAN lobby about a second after the restart who pressed X (Ready) at once was not made ready.
constexpr const char* kHeldEnv = "MECHASSAULT_HELD";  // a port's buttons, then its A B X Y black white; 6 hex digits each
static uint32_t g_down[4] = {};                       // the same, as last read (g_tap_lock)
static uint32_t DownBits(const Pad& p) {
    uint32_t down = uint32_t(p.buttons) << 8;
    for (int i = 0; i < 6; i++)
        if (p.analog[i] > 0x20) down |= 1u << i;
    return down;
}
void KeepHeldForRestart() {
    char text[25] = {};
    {
        std::lock_guard lock(g_tap_lock);
        std::snprintf(text, sizeof(text), "%06X%06X%06X%06X", g_down[0], g_down[1], g_down[2], g_down[3]);
    }
#ifdef _WIN32
    SetEnvironmentVariableA(kHeldEnv, text);
#else
    setenv(kHeldEnv, text, 1);
#endif
}
void HoldBackFromBeforeRestart(int port, Pad& p) {
    if (port < 0 || port > 3) return;
    std::lock_guard lock(g_tap_lock);
    const uint32_t down = DownBits(p);
    g_down[port] = down;
    static const bool relaunched = app::Relaunched();  // mechassault-recomp patch: Linux too
    if (!relaunched) return;
    static const auto start = std::chrono::steady_clock::now();
    static uint32_t before[4] = {};  // down as the old run ended, not seen here yet
    static uint32_t held[4] = {};    // kept from the game until let go
    static bool reported[4] = {};
    static const bool read = [] {
        const char* e = std::getenv(kHeldEnv);
        if (e && std::strlen(e) == 24)
            for (int i = 0; i < 4; i++) before[i] = uint32_t(std::strtoul(std::string(e + 6 * i, 6).c_str(), nullptr, 16));
        return true;
    }();
    (void)read;
    if (p.connected && !reported[port]) {
        reported[port] = true;
        held[port] = down;
    }
    // a button that was down may reach the new run a little late
    if (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(2500)) held[port] |= down & before[port];
    before[port] &= ~down;  // seen: once let go, its next press is the player's
    held[port] &= down;     // let go: no longer held back
    if (held[port]) LOG_FIRST(4, "input: port %d: %06X down since before the restart, kept from the game until let go", port, held[port]);
    p.buttons &= uint16_t(~(held[port] >> 8));
    for (int i = 0; i < 6; i++)
        if (held[port] & (1u << i)) p.analog[i] = 0;
}
void QueueTaps(const std::string& taps) {
    std::lock_guard lock(g_tap_lock);
    g_taps = taps;
    g_tap_start = std::chrono::steady_clock::now() + std::chrono::milliseconds(120);
}
bool Tapping() {
    std::lock_guard lock(g_tap_lock);
    return !g_taps.empty();
}
Pad Poll(int port) {
    Pad p;
    {
        std::lock_guard lock(g_lock);
        UpdatePads();
        UpdateCombo();
        if (SDL_Gamepad* pad = port >= 0 && port < 4 ? g_pads[port] : nullptr) {
            p.connected = true;
            constexpr SDL_GamepadButton kButtons[] = {
                SDL_GAMEPAD_BUTTON_DPAD_UP,   SDL_GAMEPAD_BUTTON_DPAD_DOWN,  SDL_GAMEPAD_BUTTON_DPAD_LEFT,
                SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,
                SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
            for (int i = 0; i < 8; i++) p.buttons |= uint16_t(SDL_GetGamepadButton(pad, kButtons[i]) << i);
            // A B X Y black white
            constexpr SDL_GamepadButton kAnalog[] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
                                                     SDL_GAMEPAD_BUTTON_WEST,  SDL_GAMEPAD_BUTTON_NORTH,
                                                     SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER};
            for (int i = 0; i < 6; i++) p.analog[i] = SDL_GetGamepadButton(pad, kAnalog[i]) ? 0xFF : 0;
            auto axis = [&](SDL_GamepadAxis a) { return int(SDL_GetGamepadAxis(pad, a)); };
            // 0 to 32767 into 0 to 255
            p.analog[6] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0) >> 7);
            p.analog[7] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0) >> 7);
            // SDL's sticks have y down
            // not plain negation: -32768 has no positive
            p.lx = int16_t(axis(SDL_GAMEPAD_AXIS_LEFTX));
            p.ly = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_LEFTY));
            p.rx = int16_t(axis(SDL_GAMEPAD_AXIS_RIGHTX));
            p.ry = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_RIGHTY));
            if (g_combo_latch) p.buttons &= uint16_t(~0x30);  // Start and Back
        }
    }
    if (app::kGame.pad) app::kGame.pad(port, p);
    HoldBackFromBeforeRestart(port, p);
    // the game's own taps after the hold-back, which is for a player's press from before the restart: a LAN host's New
    // Game picked again after a match often needs only its A, which came in the hold-back's first 2.5 s and was lost,
    // leaving the host on New Game instead of back in its lobby (found testing issue #18)
    if (port == 0) ApplyTaps(p);
    // breakdown-recomp patch: the PC settings menu has the controls; the pad stays connected, idle. Once it closes,
    // the buttons that were held for it (B, Start, Enter) stay away from the game until they are let go.
    bool open = app::MenuOpen();
    bool held = (p.buttons & 0xF0) ||  // Start, Back, the stick clicks; A B X Y black white
                std::any_of(std::begin(p.analog), std::begin(p.analog) + 6, [](uint8_t a) { return a > 0x20; });
    {
        std::lock_guard lock(g_lock);
        bool& was_open = g_menu_was_open[port & 3];  // Poll is only called with ports 0 to 3
        if (open) was_open = true;
        else if (was_open && !held) was_open = false;
        open = open || was_open;
    }
    if (open) {
        Pad idle;
        idle.connected = p.connected;
        if (!app::MenuOpen()) {  // just closed: the sticks and d-pad go through, the buttons wait
            idle.lx = p.lx, idle.ly = p.ly, idle.rx = p.rx, idle.ry = p.ry;
            idle.buttons = p.buttons & 0x0F;
        }
        p = idle;
    }
    return p;
}

MenuPad ReadMenuPad() {
    MenuPad m;
    std::lock_guard lock(g_lock);
    UpdatePads();
    UpdateCombo();
    m.toggle = g_combo_pending;
    g_combo_pending = false;
    constexpr std::pair<SDL_GamepadButton, uint32_t> kButtons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, kMenuA},         {SDL_GAMEPAD_BUTTON_EAST, kMenuB},
        {SDL_GAMEPAD_BUTTON_WEST, kMenuX},          {SDL_GAMEPAD_BUTTON_NORTH, kMenuY},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, kMenuUp},      {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kMenuDown},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kMenuLeft},  {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kMenuRight},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kMenuLB}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kMenuRB}};
    for (SDL_Gamepad* pad : g_pads) {
        if (!pad) continue;
        for (auto [button, bit] : kButtons)
            if (SDL_GetGamepadButton(pad, button)) m.buttons |= bit;
        float lx = float(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX)) / 32767.0f;
        float ly = -float(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY)) / 32767.0f;
        if (std::fabs(lx) > std::fabs(m.lx)) m.lx = std::clamp(lx, -1.0f, 1.0f);
        if (std::fabs(ly) > std::fabs(m.ly)) m.ly = std::clamp(ly, -1.0f, 1.0f);
    }
    return m;
}

uint16_t HeldOnAnyController() {
    constexpr std::pair<SDL_GamepadButton, uint16_t> kFaceButtons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, 0x1000}, {SDL_GAMEPAD_BUTTON_EAST, 0x2000},
        {SDL_GAMEPAD_BUTTON_WEST, 0x4000},  {SDL_GAMEPAD_BUTTON_NORTH, 0x8000}};
    std::lock_guard lock(g_lock);
    UpdatePads();
    uint16_t held = 0;
    for (SDL_Gamepad* pad : g_pads)
        for (auto [button, mask] : kFaceButtons)
            if (pad && SDL_GetGamepadButton(pad, button)) held |= mask;
    return held;
}

// the motors run until set again
void Rumble(int port, uint16_t left, uint16_t right) {
    if (app::kGame.rumble) app::kGame.rumble(port, left, right);
    std::lock_guard lock(g_lock);
    if (port >= 0 && port < 4 && g_pads[port]) SDL_RumbleGamepad(g_pads[port], left, right, 0);
}

}  // namespace input
