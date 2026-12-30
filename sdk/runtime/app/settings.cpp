// the settings file beside the exe
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef _WIN32
#include "platform/linux/linux_host.h"
#endif

#include <algorithm>
#include <cstdlib>  // mechassault-recomp patch: XBE_AI_TEXTURES
#include <atomic>
#include <filesystem>  // mechassault-recomp patch (overnight audit)
#include <fstream>
#include <mutex>
#include <sstream>

#include <toml++/toml.hpp>

#include "app/app.h"
#include "core/log.h"

namespace app {

namespace {

const char* kModes[] = {"fullscreen", "borderless", "windowed"};

std::filesystem::path File() { return Paths().settings / kGame.settings; }  // breakdown-recomp patch: Paths()

// mechassault-recomp patch (j 2026-12-30): F1's FPS limit lists 30, 60, 120, 144, 240, Unlimited (0) and Display
// (kFpsCapRefresh). A saved limit not on that list (165 from an older version, or one typed in the file) becomes the
// next lower listed one, never above what was asked; below 30 becomes 30
uint32_t FpsCapListed(uint32_t cap) {
    if (cap == 0 || cap == kFpsCapRefresh) return cap;
    uint32_t out = 30;
    for (uint32_t v : {60u, 120u, 144u, 240u})
        if (cap >= v) out = v;
    return out;
}

}  // namespace

Settings& Get() {
    static Settings s;
    return s;
}

void Load() {
    Settings& s = Get();
    toml::table t;
    try {
        t = toml::parse_file(File().string());
    } catch (...) {
        return;
    }
    std::string mode = t["display_mode"].value_or(std::string(kModes[uint32_t(s.display_mode)]));
    for (uint32_t i = 0; i < 3; i++)
        if (mode == kModes[i]) s.display_mode = DisplayMode(i);
    s.width = t["width"].value_or(s.width);
    s.height = t["height"].value_or(s.height);
    s.render_percent = t["render_percent"].value_or(s.render_percent);
    s.fps_cap = FpsCapListed(t["fps_cap"].value_or(s.fps_cap));
    s.vsync = t["vsync"].value_or(s.vsync);
    s.aniso = t["anisotropic_filtering"].value_or(s.aniso);
    // mechassault-recomp patch (graphics, j 2026-12-20): files written before graphics_defaults 2 stored 0 ("as the
    // game asks") as the default, never as a choice: they move to the new 16x default once
    if (t["graphics_defaults"].value_or(int64_t(0)) < 2 && s.aniso == 0) s.aniso = 16;
    s.custom_textures = t["custom_textures"].value_or(s.custom_textures);
    s.dump_textures = t["dump_textures"].value_or(s.dump_textures);
    s.texture_dump_format = std::min(t["texture_dump_format"].value_or(s.texture_dump_format), 1u);
    // mechassault-recomp patch (from Breakdown, j 2026-12-17): a pack folder's own name, never a path out of
    // textures\replacement; AI textures 2 or 4, else off (XBE_AI_TEXTURES=N for a test run)
    s.texture_pack = t["texture_pack"].value_or(s.texture_pack);
    if (s.texture_pack.find_first_of("/\\:") != std::string::npos || s.texture_pack == "." || s.texture_pack == "..")
        s.texture_pack.clear();
    s.ai_textures = t["ai_textures"].value_or(s.ai_textures);
    if (const char* ai = std::getenv("XBE_AI_TEXTURES")) s.ai_textures = uint32_t(std::strtoul(ai, nullptr, 10));
    if (s.ai_textures != 2 && s.ai_textures != 4) s.ai_textures = 0;
    s.join_ip = t["join_ip"].value_or(s.join_ip);
    // breakdown-recomp patch
    s.render_scale = std::min(t["render_scale"].value_or(s.render_scale), kMaxRenderScale);
    s.perf_overlay = std::min(t["perf_overlay"].value_or(s.perf_overlay), 2u);
    s.diagnostics_log = t["diagnostics_log"].value_or(s.diagnostics_log);
    s.vblank_sync = std::min(t["vblank_sync"].value_or(s.vblank_sync), 1u);
    s.anti_aliasing = std::min(t["anti_aliasing"].value_or(s.anti_aliasing), 2u);  // mechassault-recomp patch: 2 SMAA
    s.refresh_hz = std::min(t["refresh_rate"].value_or(s.refresh_hz), 1000u);
    s.aspect_ratio = std::min(t["aspect_ratio"].value_or(s.aspect_ratio), kAspectWide219);
    s.monitor = t["monitor"].value_or(s.monitor);
    s.hud_edges = t["hud_edges"].value_or(s.hud_edges);
    s.lan_adapter = t["lan_adapter"].value_or(s.lan_adapter);
    s.internet_peers = t["internet_peers"].value_or(s.internet_peers);
    s.online_direct = t["online_direct"].value_or(s.online_direct);
    s.language = std::clamp(t["language"].value_or(s.language), 1u, 9u);
    s.sharpen = std::min(t["sharpening"].value_or(s.sharpen), 20u);
    s.texture_detail = std::min(t["texture_detail"].value_or(s.texture_detail), 15u);
    s.online_games = t["online_games"].value_or(s.online_games);
    s.lobby_url = t["lobby_url"].value_or(s.lobby_url);
    s.use_dlc = t["use_downloaded_content"].value_or(s.use_dlc);  // mechassault-recomp patch
    s.upscaler = std::min(t["upscaler"].value_or(s.upscaler), 1u);  // mechassault-recomp patch: FSR
    s.fsr_sharpness = std::min(t["fsr_sharpness"].value_or(s.fsr_sharpness), 20u);
    s.brightness = std::clamp(t["brightness"].value_or(s.brightness), 50u, 200u);
    for (const Option& o : kGame.options) {
        if (o.flag) *o.flag = t[o.key].value_or(*o.flag);
        else *o.value = t[o.key].value_or(*o.value);
    }
    if (kGame.load) kGame.load(&t);
}

namespace {

toml::table Table() {
    const Settings& s = Get();
    toml::table t{{"display_mode", kModes[uint32_t(s.display_mode)]},
                  {"width", int64_t(s.width)},
                  {"height", int64_t(s.height)},
                  {"render_percent", int64_t(s.render_percent)},
                  {"fps_cap", int64_t(s.fps_cap)},
                  {"vsync", s.vsync},
                  {"anisotropic_filtering", int64_t(s.aniso)},
                  {"graphics_defaults", int64_t(2)},  // mechassault-recomp patch: see Load
                  {"custom_textures", s.custom_textures},
                  {"dump_textures", s.dump_textures},
                  {"texture_dump_format", int64_t(s.texture_dump_format)},
                  {"texture_pack", s.texture_pack},  // mechassault-recomp patch (from Breakdown)
                  {"ai_textures", int64_t(s.ai_textures)},
                  {"join_ip", s.join_ip},
                  // breakdown-recomp patch
                  {"render_scale", int64_t(s.render_scale)},
                  {"perf_overlay", int64_t(s.perf_overlay)},
                  {"diagnostics_log", s.diagnostics_log},
                  {"vblank_sync", int64_t(s.vblank_sync)},
                  {"anti_aliasing", int64_t(s.anti_aliasing)},
                  {"refresh_rate", int64_t(s.refresh_hz)},
                  {"aspect_ratio", int64_t(s.aspect_ratio)},
                  {"upscaler", int64_t(s.upscaler)},
                  {"fsr_sharpness", int64_t(s.fsr_sharpness)},
                  {"brightness", int64_t(s.brightness)},
                  {"monitor", s.monitor},
                  {"hud_edges", s.hud_edges},
                  {"lan_adapter", s.lan_adapter},
                  {"internet_peers", s.internet_peers},
                  {"online_direct", s.online_direct},
                  {"language", int64_t(s.language)},
                  {"sharpening", int64_t(s.sharpen)},
                  {"texture_detail", int64_t(s.texture_detail)},
                  {"online_games", s.online_games},
                  {"lobby_url", s.lobby_url},
                  {"use_downloaded_content", s.use_dlc}};
    for (const Option& o : kGame.options) {
        if (o.flag) t.insert(o.key, *o.flag);
        else t.insert(o.key, int64_t(*o.value));
    }
    if (kGame.save) kGame.save(&t);
    return t;
}

}  // namespace

// mechassault-recomp patch (overnight audit, from upstream XboxXBE-Recomp b848b1b): written beside the real file and renamed over
// it, so a crash mid save keeps the old settings (std::filesystem::rename replaces the file on Windows and Linux)
void Save() {
    std::filesystem::path tmp = File();
    tmp += ".tmp";
    std::ofstream f(tmp);
    f << Table() << "\n";
    f.close();
    std::error_code ec;
    if (f) std::filesystem::rename(tmp, File(), ec);
    if (!f || ec) std::filesystem::remove(tmp, ec);
}

// mechassault-recomp patch (j, 2026-12-24): Alt+Enter. A window goes to the fullscreen mode it last left this run
// (Borderless when it started windowed: it changes nothing on the display, as the setup's own fullscreen), and a
// fullscreen mode (Fullscreen or Borderless) goes to the window. Kept in the settings like a pick in F1 > Display.
void ToggleFullscreen() {
    static DisplayMode last_full = DisplayMode::Borderless;
    Settings& s = Get();
    if (s.display_mode == DisplayMode::Windowed) {
        s.display_mode = last_full;
    } else {
        last_full = s.display_mode;
        s.display_mode = DisplayMode::Windowed;
    }
    LOGR("display: Alt+Enter, now %s", s.display_mode == DisplayMode::Windowed ? "windowed"
                                       : s.display_mode == DisplayMode::Borderless ? "borderless" : "fullscreen");
    Save();
    ApplyDisplay();
}

void LogSettings() {
    std::ostringstream text;
    text << Table();
    std::istringstream lines(text.str());
    LOGR("Settings:");
    for (std::string line; std::getline(lines, line);)
        if (!line.empty()) LOGR("  %s", line.c_str());
}

#ifndef _WIN32
// mechassault-recomp patch (native Linux build): SDL's displays; a display's "device" is its name
std::vector<Monitor> Monitors() {
    std::vector<Monitor> list;
    int n = 0;
    SDL_DisplayID* ids = SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetDisplays(&n) : nullptr;
    for (int i = 0; ids && i < n; i++) {
        Monitor m{};
        const char* name = SDL_GetDisplayName(ids[i]);
        m.device = name ? name : "Display " + std::to_string(i + 1);
        m.number = uint32_t(i + 1);
        if (const SDL_DisplayMode* d = SDL_GetDesktopDisplayMode(ids[i])) {
            m.width = uint32_t(d->w * d->pixel_density);
            m.height = uint32_t(d->h * d->pixel_density);
        }
        m.primary = ids[i] == SDL_GetPrimaryDisplay();
        list.push_back(m);
    }
    SDL_free(ids);
    return list;
}

// the chosen display's SDL_DisplayID as a pointer, the window's (or the primary) when none is chosen or found
void* ChosenMonitor() {
    const std::string& want = Get().monitor;
    int n = 0;
    SDL_DisplayID found = 0;
    if (SDL_DisplayID* ids = SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetDisplays(&n) : nullptr) {
        for (int i = 0; i < n && !want.empty(); i++)
            if (const char* name = SDL_GetDisplayName(ids[i]); name && want == name) found = ids[i];
        SDL_free(ids);
    }
    if (!found && Window()) found = SDL_GetDisplayForWindow(static_cast<SDL_Window*>(Window()));
    if (!found && SDL_WasInit(SDL_INIT_VIDEO)) found = SDL_GetPrimaryDisplay();
    return reinterpret_cast<void*>(uintptr_t(found));
}
#else
std::vector<Monitor> Monitors() {
    std::vector<Monitor> list;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR mon, HDC, LPRECT, LPARAM p) -> BOOL {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (!GetMonitorInfoW(mon, &mi)) return TRUE;
            Monitor m{};
            for (const wchar_t* c = mi.szDevice; *c; c++) m.device += char(*c < 0x80 ? *c : '?');
            size_t digits = m.device.find_last_not_of("0123456789") + 1;
            m.number = digits < m.device.size() ? uint32_t(std::stoul(m.device.substr(digits))) : 0;
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm)) {
                m.width = dm.dmPelsWidth;
                m.height = dm.dmPelsHeight;
            }
            m.primary = mi.dwFlags & MONITORINFOF_PRIMARY;
            reinterpret_cast<std::vector<Monitor>*>(p)->push_back(m);
            return TRUE;
        },
        LPARAM(&list));
    std::sort(list.begin(), list.end(), [](const Monitor& a, const Monitor& b) { return a.number < b.number; });
    return list;
}

void* ChosenMonitor() {
    const std::string& want = Get().monitor;
    HMONITOR found = nullptr;
    if (!want.empty()) {
        struct Find {
            const std::string* want;
            HMONITOR* found;
        } f{&want, &found};
        EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR mon, HDC, LPRECT, LPARAM p) -> BOOL {
                auto& f = *reinterpret_cast<Find*>(p);
                MONITORINFOEXW mi{};
                mi.cbSize = sizeof(mi);
                if (!GetMonitorInfoW(mon, &mi)) return TRUE;
                std::string device;
                for (const wchar_t* c = mi.szDevice; *c; c++) device += char(*c < 0x80 ? *c : '?');
                if (device != *f.want) return TRUE;
                *f.found = mon;
                return FALSE;
            },
            LPARAM(&f));
    }
    return found ? found : MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY);
}
#endif

Mode Desktop() {
#ifndef _WIN32
    return linuxhost::DesktopMode();  // breakdown-recomp patch (native Linux build)
#else
    HMONITOR mon = MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm))
        return {dm.dmPelsWidth, dm.dmPelsHeight};
    return {uint32_t(GetSystemMetrics(SM_CXSCREEN)), uint32_t(GetSystemMetrics(SM_CYSCREEN))};
#endif
}

Mode Output() {
    const Settings& s = Get();
    if (s.width && s.height) return {s.width, s.height};
    return Desktop();
}

bool Widescreen() {
    const Settings& s = Get();
    if (s.aspect_ratio != kAspectFill) return s.aspect_ratio == kAspect169;
    // asked per frame: the desktop mode lookup only runs when the resolution setting changes
    static std::atomic<uint64_t> key{~0ull};
    static std::atomic<bool> wide{true};
    uint64_t k = uint64_t(s.width) << 32 | s.height;
    if (key.exchange(k) != k) {
        Mode m = Output();
        wide = m.width * 2 >= m.height * 3;  // 3:2 or wider
    }
    return wide;
}

float PictureAspect() {
    switch (Get().aspect_ratio) {
        case kAspectWide:
        case kAspectWide169:
        case kAspectWide219: return 4.0f / 3.0f * WideView();
        case kAspect169: return 16.0f / 9.0f;
        case kAspectFill: return 0;
        default: return 4.0f / 3.0f;
    }
}

// Output for every frame: the desktop mode lookup reads the registry, so it runs again only when the resolution
// setting or the window's monitor changes
Mode CachedOutput() {
    struct Key {
        uint32_t width;
        uint32_t height;
        HMONITOR monitor;
        bool operator==(const Key&) const = default;
    };
    static std::mutex lock;
    static Key key{};
    static Mode mode{};
    const Settings& s = Get();
#ifdef _WIN32
    // mechassault-recomp patch: windowed, the picture's shape is the window's: a window the player resized (or one
    // made smaller to fit the desktop, main.cpp) kept the view of the resolution setting or the desktop (3440x1440
    // gave a 21:9 view letterboxed into whatever shape the window had).
    if (s.display_mode == DisplayMode::Windowed) {
        RECT rc{};
        HWND hwnd = static_cast<HWND>(Window());
        if (hwnd && GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0 && !IsIconic(hwnd)) {
            std::lock_guard<std::mutex> guard(lock);
            mode = {uint32_t(rc.right), uint32_t(rc.bottom)};
            key = {};  // the next non-windowed call looks the mode up again
            return mode;
        }
    }
#endif
#ifdef _WIN32
    Key now{s.width, s.height, MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY)};
#else
    Key now{s.width, s.height, nullptr};  // breakdown-recomp patch (native Linux build): the desktop mode is cheap here
#endif
    std::lock_guard<std::mutex> guard(lock);
    if (!(now == key) || !mode.height) {
        key = now;
        mode = Output();
    }
    return mode;
}

float WideView() {
    // mechassault-recomp patch: the fixed shapes, letterboxed or pillarboxed on a display of another
    if (Get().aspect_ratio == kAspectWide169) return (16.0f / 9.0f) / (4.0f / 3.0f);
    if (Get().aspect_ratio == kAspectWide219) return (21.0f / 9.0f) / (4.0f / 3.0f);
    if (Get().aspect_ratio != kAspectWide) return 1;
    Mode m = CachedOutput();
    if (!m.width || !m.height) return 1;
    // up to 32:9; a display narrower than 4:3 (5:4) keeps the 4:3 view
    return std::clamp(float(m.width) / float(m.height) / (4.0f / 3.0f), 1.0f, 8.0f / 3.0f);
}

namespace {
std::atomic<bool> g_low_end{false};
}
void SetLowEndGpu(bool low) { g_low_end = low; }
bool LowEndGpu() { return g_low_end; }

float RenderScale(uint32_t guest_height) {
    // breakdown-recomp patch: an integer multiple of the title's own resolution
    if (uint32_t n = Get().render_scale) return float(std::min(n, kMaxRenderScale));
    // Auto: as many pixels as the picture gets on screen. Widescreen and the stretched modes show the 4:3 render
    // wider than tall, so the shown width decides (3440x1440 renders 3440x2580 and is shrunk to the height)
    Mode m = CachedOutput();
    float aspect = PictureAspect();
    float shown_w = aspect > 0 ? std::min(float(m.width), m.height * aspect) : float(m.width);
    float h = std::max(float(m.height), shown_w * 0.75f) * (Get().render_percent / 100.0f);
    float scale = guest_height ? std::max(h / guest_height, 0.1f) : 1.0f;
    return g_low_end ? std::min(scale, 2.0f) : scale;  // mechassault-recomp patch: integrated GPUs (SetLowEndGpu)
}

}  // namespace app
