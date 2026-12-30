// breakdown-recomp patch: the PC overlay every title gets: FPS counter, frame timing diagnostics and the settings
// menu (F1). Only settings the runtime applies are offered; each applies at once and is saved to the settings file.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef _WIN32
#include <psapi.h>
#include <shellapi.h>  // mechassault-recomp patch: F1 > Extras' Open buttons
#else
#include <sys/resource.h>
#include <filesystem>
#include <thread>
#include "platform/linux/linux_host.h"  // breakdown-recomp patch (native Linux build)
#endif

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>  // NavDisableMouseHover, RenderNavHighlight

#include "app/app.h"
#include "app/overlay.h"
#include "core/frame_stats.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/widescreen.h"
#include "app/update.h"
#include "xdk/online.h"  // mechassault-recomp patch: Online Play's rows
#ifdef MECHASSAULT_BUILD_INFO
#include "build_info.h"
#endif

#pragma comment(lib, "psapi.lib")

namespace app {

namespace {

std::atomic<bool> g_menu{false};
bool g_menu_drawn = false;  // the menu window was up last frame (render thread)

struct Resolution {
    uint32_t w, h;
    bool operator==(const Resolution&) const = default;
};

#ifndef _WIN32
// breakdown-recomp patch (native Linux build): the display's modes, refresh rates and the process's use through SDL and
// /proc. Linux keeps the desktop's mode (a window cannot change it), so the sizes are render sizes.
SDL_DisplayID GameDisplay() {
    SDL_Window* w = static_cast<SDL_Window*>(Window());
    SDL_DisplayID d = w ? SDL_GetDisplayForWindow(w) : 0;
    return d ? d : SDL_GetPrimaryDisplay();
}
std::vector<Resolution> Resolutions() {
    std::vector<Resolution> out;
    int n = 0;
    if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(GameDisplay(), &n)) {
        for (int i = 0; i < n; i++) {
            Resolution r{uint32_t(modes[i]->w * modes[i]->pixel_density), uint32_t(modes[i]->h * modes[i]->pixel_density)};
            if (r.w >= 640 && r.h >= 480 && std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
        }
        SDL_free(modes);
    }
    std::sort(out.begin(), out.end(), [](const Resolution& a, const Resolution& b) {
        return a.w != b.w ? a.w > b.w : a.h > b.h;
    });
    return out;
}
std::vector<uint32_t> RefreshRates(uint32_t, uint32_t) {
    std::vector<uint32_t> out;
    if (uint32_t hz = uint32_t(linuxhost::RefreshRate() + 0.5)) out.push_back(hz);
    return out;
}
bool EvenFor60(uint32_t hz) {
    for (uint32_t k = 1; k <= 4; k++)
        if (hz + 1 >= 60 * k && hz <= 60 * k + 1) return true;
    return false;
}
uint32_t RefreshHz() { return uint32_t(linuxhost::RefreshRate() + 0.5); }
struct ProcessUse {
    double cpu_percent = 0;
    double cpu_cores = 0;
    double working_mb = 0, private_mb = 0;
};
ProcessUse SampleProcess() {
    static ProcessUse use;
    static double last_wall = 0, last_cpu = 0;
    static auto next = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (now < next) return use;
    next = now + std::chrono::milliseconds(500);
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    double cpu = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
    double wall = std::chrono::duration<double>(now.time_since_epoch()).count();
    if (last_wall && wall > last_wall) {
        use.cpu_cores = (cpu - last_cpu) / (wall - last_wall);
        use.cpu_percent = 100.0 * use.cpu_cores / std::max(1u, std::thread::hardware_concurrency());
    }
    last_wall = wall;
    last_cpu = cpu;
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        unsigned long size = 0, resident = 0, shared = 0;
        if (std::fscanf(f, "%lu %lu %lu", &size, &resident, &shared) == 3) {
            double page = double(sysconf(_SC_PAGESIZE)) / 1048576.0;
            use.working_mb = resident * page;
            use.private_mb = (resident - shared) * page;
        }
        std::fclose(f);
    }
    return use;
}
#else
// the chosen monitor's modes, largest first, 640x480 and up (mechassault-recomp patch: ChosenMonitor, so a display
// just picked lists its own before the window has moved there)
std::vector<Resolution> Resolutions() {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(static_cast<HMONITOR>(ChosenMonitor()), &mi);
    std::vector<Resolution> out;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(mi.szDevice, i, &dm); i++) {
        Resolution r{dm.dmPelsWidth, dm.dmPelsHeight};
        if (r.w >= 640 && r.h >= 480 && std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
    }
    std::sort(out.begin(), out.end(), [](const Resolution& a, const Resolution& b) {
        return a.w != b.w ? a.w > b.w : a.h > b.h;
    });
    return out;
}

// breakdown-recomp patch: the refresh rates the monitor has at this size, highest first
std::vector<uint32_t> RefreshRates(uint32_t w, uint32_t h) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(static_cast<HMONITOR>(ChosenMonitor()), &mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!w || !h) {
        EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm);
        w = dm.dmPelsWidth;
        h = dm.dmPelsHeight;
    }
    std::vector<uint32_t> out;
    for (DWORD i = 0; EnumDisplaySettingsW(mi.szDevice, i, &dm); i++)
        if (dm.dmPelsWidth == w && dm.dmPelsHeight == h && dm.dmDisplayFrequency > 1 &&
            std::find(out.begin(), out.end(), dm.dmDisplayFrequency) == out.end())
            out.push_back(dm.dmDisplayFrequency);
    std::sort(out.rbegin(), out.rend());
    return out;
}

// a whole multiple of 60 Hz (59 and 119 Hz modes too): every 60 fps frame shows for the same time
bool EvenFor60(uint32_t hz) {
    for (uint32_t k = 1; k <= 4; k++)
        if (hz + 1 >= 60 * k && hz <= 60 * k + 1) return true;
    return false;
}

uint32_t RefreshHz() {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (GetMonitorInfoW(MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY), &mi) &&
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm))
        return dm.dmDisplayFrequency;
    return 0;
}

// process CPU use as a share of the whole machine, and memory, sampled twice a second
struct ProcessUse {
    double cpu_percent = 0;  // of all logical processors
    double cpu_cores = 0;    // the same as busy cores
    double working_mb = 0, private_mb = 0;
};
ProcessUse SampleProcess() {
    static ProcessUse use;
    static ULONGLONG last_wall = 0, last_cpu = 0;
    static auto next = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (now < next) return use;
    next = now + std::chrono::milliseconds(500);
    FILETIME c, e, k, u, wall;
    GetSystemTimeAsFileTime(&wall);
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        auto q = [](FILETIME f) { return (ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        ULONGLONG cpu = q(k) + q(u), w = q(wall);
        if (last_wall && w > last_wall) {
            SYSTEM_INFO si;
            GetSystemInfo(&si);
            use.cpu_cores = double(cpu - last_cpu) / double(w - last_wall);
            use.cpu_percent = 100.0 * use.cpu_cores / std::max<DWORD>(si.dwNumberOfProcessors, 1);
        }
        last_wall = w;
        last_cpu = cpu;
    }
    PROCESS_MEMORY_COUNTERS_EX pm{};
    pm.cb = sizeof(pm);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm))) {
        use.working_mb = pm.WorkingSetSize / 1048576.0;
        use.private_mb = pm.PrivateUsage / 1048576.0;
    }
    return use;
}
#endif

void Changed(bool display = false) {
    Save();
    if (display) ApplyDisplay();
}

// mechassault-recomp patch: a new display mode, resolution or refresh rate asks to be kept, and goes back to the
// previous one after 15 seconds without an answer (a mode the display cannot show leaves nothing to click)
struct Revert {
    bool active = false;
    DisplayMode mode{};
    uint32_t width = 0, height = 0, refresh_hz = 0;
    std::chrono::steady_clock::time_point deadline;
};
Revert g_revert;
constexpr int kRevertSeconds = 15;

void DisplayChanged(const Settings& before) {
    if (!g_revert.active) {
        g_revert.active = true;
        g_revert.mode = before.display_mode;
        g_revert.width = before.width;
        g_revert.height = before.height;
        g_revert.refresh_hz = before.refresh_hz;
    }
    g_revert.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kRevertSeconds);
    Changed(true);
}

void RevertPrompt() {
    if (!g_revert.active) return;
    Settings& s = Get();
    auto left = std::chrono::duration_cast<std::chrono::seconds>(g_revert.deadline - std::chrono::steady_clock::now());
    bool revert = left.count() < 0, keep = false;
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.2f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::Begin("Keep these display settings?", nullptr,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoMove)) {
        // mechassault-recomp patch (j, 2026-12-07): over the F1 menu, which otherwise stays in front of it
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImGui::Text("Going back to the previous ones in %lld s.", (long long)std::max<int64_t>(left.count() + 1, 0));
        if (ImGui::Button("Keep")) keep = true;
        ImGui::SameLine();
        if (ImGui::Button("Revert now")) revert = true;
    }
    ImGui::End();
    if (keep) {
        g_revert.active = false;
        LOGR("display: new settings kept");
    } else if (revert) {
        s.display_mode = g_revert.mode;
        s.width = g_revert.width;
        s.height = g_revert.height;
        s.refresh_hz = g_revert.refresh_hz;
        g_revert.active = false;
        LOGR("display: reverted to the previous settings");
        Changed(true);
    }
}

void FpsCounter(bool detailed) {
    framestats::Summary s = framestats::Title().Summarize(120);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    ImGui::SetNextWindowPos(ImVec2(8, 8), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.45f);
    if (!ImGui::Begin("##fps", nullptr, flags)) {
        ImGui::End();
        return;
    }
    ImGui::Text("%.0f FPS", s.avg_fps);  // mechassault-recomp patch (j, 2026-12-07): the frame rate only
    if (detailed) {
        framestats::Summary l = framestats::Title().Summarize();  // the whole history, about 17-34 s
        ProcessUse p = SampleProcess();
        ImGui::Separator();
        ImGui::Text("1%% low %.1f FPS   p99 %.1f ms   max %.1f ms", l.low1_fps, l.p99_ms, l.max_ms);
        ImGui::Text("stalls %u of %u frames   jitter %.2f ms", l.stalls, l.frames, l.jitter_ms);
        ImGui::Text("present %.2f ms   limiter %.2f ms", s.present_ms, s.pace_ms);
        static float graph[240];
        size_t n = framestats::Title().Intervals(graph, 240);
        float top = 50.0f;  // ms; taller when a frame took longer
        for (size_t i = 0; i < n; i++) top = std::max(top, graph[i] * 1.1f);
        char label[64];
        std::snprintf(label, sizeof(label), "frame time, last %zu frames (0-%.0f ms)", n, top);
        ImGui::PlotLines("##ft", graph, int(n), 0, label, 0.0f, top,
                         ImVec2(360 * ImGui::GetIO().FontGlobalScale, 70 * ImGui::GetIO().FontGlobalScale));
        ImGui::Text("CPU %.1f%% (%.2f cores)   memory %.0f MB (private %.0f MB)", p.cpu_percent, p.cpu_cores,
                    p.working_mb, p.private_mb);
        Mode out = Output();
        float scale = RenderScale(480);
        ImGui::Text("output %ux%u @ %u Hz  vsync %s  render %.0fx%.0f", out.width, out.height, RefreshHz(),
                    Get().vsync ? "on" : "off", 640 * scale, 480 * scale);
    }
    ImGui::End();
}

// breakdown-recomp patch: every controller drives the menu (SDL, so PlayStation and Switch pads too; the Win32
// backend's own XInput reading is compiled out)
// mechassault-recomp patch: XBE_MENU_KEYS=<seconds>:<button>,... (tests): controller buttons held for 0.12 s (less
// than the menu's repeat) at those times after the menu opens (up down left right a b lb rb), as the held menu buttons
uint32_t TestMenuButtons() {
    struct Press {
        double at;
        uint32_t bit;
    };
    static const std::vector<Press> presses = [] {
        std::vector<Press> out;
        const char* spec = std::getenv("XBE_MENU_KEYS");
        if (!spec) return out;
        static const std::pair<const char*, uint32_t> kNames[] = {
            {"up", input::kMenuUp},     {"down", input::kMenuDown}, {"left", input::kMenuLeft}, {"right", input::kMenuRight},
            {"a", input::kMenuA},       {"b", input::kMenuB},       {"lb", input::kMenuLB},     {"rb", input::kMenuRB}};
        std::string s = spec;
        for (size_t i = 0; i < s.size();) {
            size_t end = s.find(',', i);
            std::string item = s.substr(i, end == std::string::npos ? std::string::npos : end - i);
            i = end == std::string::npos ? s.size() : end + 1;
            size_t colon = item.find(':');
            if (colon == std::string::npos) continue;
            for (auto [name, bit] : kNames)
                if (_stricmp(item.substr(colon + 1).c_str(), name) == 0) out.push_back({std::atof(item.c_str()), bit});
        }
        return out;
    }();
    static std::chrono::steady_clock::time_point opened{};
    if (presses.empty() || !g_menu) {
        opened = {};
        return 0;
    }
    auto now = std::chrono::steady_clock::now();
    if (opened == std::chrono::steady_clock::time_point{}) opened = now;
    double t = std::chrono::duration<double>(now - opened).count();
    uint32_t held = 0;
    for (const Press& p : presses)
        if (t >= p.at && t < p.at + 0.12) held |= p.bit;
    static uint32_t last = 0;
    if (held & ~last) LOGR("settings menu test: buttons %03X at %.2f s", held & ~last, t);
    last = held;
    return held;
}

void FeedControllers(const input::MenuPad& m) {
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    constexpr std::pair<ImGuiKey, uint32_t> kKeys[] = {
        {ImGuiKey_GamepadFaceDown, input::kMenuA},  {ImGuiKey_GamepadFaceRight, input::kMenuB},
        {ImGuiKey_GamepadFaceLeft, input::kMenuX},  {ImGuiKey_GamepadFaceUp, input::kMenuY},
        {ImGuiKey_GamepadDpadUp, input::kMenuUp},   {ImGuiKey_GamepadDpadDown, input::kMenuDown},
        {ImGuiKey_GamepadDpadLeft, input::kMenuLeft}, {ImGuiKey_GamepadDpadRight, input::kMenuRight},
        {ImGuiKey_GamepadL1, input::kMenuLB},       {ImGuiKey_GamepadR1, input::kMenuRB}};
    for (auto [key, bit] : kKeys) io.AddKeyEvent(key, (m.buttons & bit) != 0);
    auto stick = [&](ImGuiKey key, float v) { io.AddKeyAnalogEvent(key, v > 0.3f, std::clamp(v, 0.0f, 1.0f)); };
    stick(ImGuiKey_GamepadLStickLeft, -m.lx);
    stick(ImGuiKey_GamepadLStickRight, m.lx);
    stick(ImGuiKey_GamepadLStickUp, m.ly);
    stick(ImGuiKey_GamepadLStickDown, -m.ly);
}

// mechassault-recomp patch: the F1 menu, design A "Command" (j, 2026-11-24): a panel in the middle of the screen with
// the game dimmed behind it; the reticle and MECHASSAULT / SETTINGS at the top, the pages as tabs under it (LB and RB),
// the open one with a glowing red line; each page a two-column table of names and controls (a < value > picker, a red
// switch, a thin red slider), the pointed-at or chosen row lit by a red-to-purple bar; its description under the table;
// a foot strip with the buttons' uses, Reset, Check for updates and the version. Pages: Display, Graphics, Game,
// Controls (the game's, GameInfo::menu through MenuPage), Network and Cheats (the game's: the campaign unlock, any
// 'Mech; j 2026-12-11).

// ---- the menu's rows (overlay.h): a page is a table of names and controls; Hint fills the foot area ----
bool g_rows = false;     // a rows table is open
int g_rows_id = 0;       // tables this frame
float g_row_top = 0;     // the current row's top, screen y
std::string g_hint;      // the hovered or selected row's description, this frame
bool g_slider_hovered = false;  // Slider's handle is under the mouse or selected (its value text is the last item)
int g_tab = 0;           // the page shown, kept while the menu is closed
ImVec2 g_sel_row, g_sel_row_next;  // the lit row's top and bottom, screen y: last frame's (drawn), this frame's
int g_focus_first = 0;  // the page's first control takes the focus: 1 (menu opened, page clicked), 2 (LB or RB: lit)

// right after a row's control: the page's first one takes the focus when the menu opens or the page changes, so a
// controller starts at the top of the page
void FocusIfFirst() {
    if (!g_focus_first || !g_rows) return;
    const bool lit = g_focus_first == 2;
    g_focus_first = 0;
    if (ImGui::GetCurrentWindow()->Appearing) {
        ImGui::SetItemDefaultFocus();
    } else {
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        if (lit) ImGui::GetCurrentContext()->NavDisableHighlight = false;
    }
}

bool MouseMode() { return !ImGui::GetCurrentContext()->NavDisableMouseHover; }

struct Look {
    ImVec4 bg, text, muted, accent, accent_hi;
};
const Look& CurrentLook() {
    auto rgb = [](int r, int g, int b, float a = 1.0f) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); };
    // MechAssault's icon and menus: near black, warm greys, the reticle's red
    static const Look kLook = {rgb(17, 14, 15), rgb(236, 230, 226), rgb(142, 127, 123), rgb(196, 40, 47),
                               rgb(236, 74, 60)};
    return kLook;
}

// the menu font: Bahnschrift (else Segoe UI) from Windows' fonts loaded large and drawn smaller (FontGlobalScale), so
// it stays sharp up to 4K; ImGui's own font when it is missing. MA_MENU_FONT names another .ttf
constexpr float kFontLoadPx = 34.0f;
constexpr float kFontPx = 15.0f;  // at 720p, scaled with the display's height up to 3x
bool g_font_loaded = false;

void Style(float scale) {
    const Look& L = CurrentLook();
    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    st.WindowRounding = 6;
    st.ChildRounding = 0;
    st.FrameRounding = 3;
    st.PopupRounding = 3;
    st.GrabRounding = 3;
    st.TabRounding = 3;
    st.ScrollbarRounding = 3;
    st.WindowBorderSize = 0;
    st.ChildBorderSize = 0;
    st.PopupBorderSize = 1;
    st.FrameBorderSize = 0;
    st.TabBorderSize = 0;
    st.WindowPadding = ImVec2(18, 14);
    st.FramePadding = ImVec2(8, 4);
    st.ItemSpacing = ImVec2(8, 6);
    st.ItemInnerSpacing = ImVec2(6, 4);
    st.CellPadding = ImVec2(4, 5);
    st.ScrollbarSize = 8;
    st.GrabMinSize = 10;
    st.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    st.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    st.ScaleAllSizes(scale);
    auto ink = [](float a) { return ImVec4(1, 1, 1, a); };  // the foreground, faint
    const ImVec4 none = ImVec4(0, 0, 0, 0), opaque_bg = ImVec4(L.bg.x, L.bg.y, L.bg.z, 1);
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = L.text;
    c[ImGuiCol_TextDisabled] = L.muted;
    c[ImGuiCol_WindowBg] = L.bg;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_PopupBg] = ImVec4(opaque_bg.x * 1.4f, opaque_bg.y * 1.4f, opaque_bg.z * 1.4f, 1);
    c[ImGuiCol_Border] = ink(0.10f);
    c[ImGuiCol_BorderShadow] = none;
    c[ImGuiCol_FrameBg] = ink(0.07f);
    c[ImGuiCol_FrameBgHovered] = ink(0.11f);
    c[ImGuiCol_FrameBgActive] = ink(0.15f);
    c[ImGuiCol_TitleBg] = opaque_bg;
    c[ImGuiCol_TitleBgActive] = opaque_bg;
    c[ImGuiCol_TitleBgCollapsed] = opaque_bg;
    c[ImGuiCol_ScrollbarBg] = none;
    c[ImGuiCol_ScrollbarGrab] = ink(0.14f);
    c[ImGuiCol_ScrollbarGrabHovered] = ink(0.22f);
    c[ImGuiCol_ScrollbarGrabActive] = ink(0.30f);
    c[ImGuiCol_CheckMark] = L.accent_hi;
    c[ImGuiCol_SliderGrab] = L.accent;
    c[ImGuiCol_SliderGrabActive] = L.accent_hi;
    c[ImGuiCol_Button] = ink(0.07f);
    c[ImGuiCol_ButtonHovered] = ink(0.13f);
    c[ImGuiCol_ButtonActive] = ink(0.19f);
    c[ImGuiCol_Header] = ink(0.09f);
    c[ImGuiCol_HeaderHovered] = ink(0.13f);
    c[ImGuiCol_HeaderActive] = ink(0.17f);
    c[ImGuiCol_Separator] = ink(0.10f);
    c[ImGuiCol_SeparatorHovered] = ink(0.10f);
    c[ImGuiCol_SeparatorActive] = ink(0.10f);
    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = none;
    c[ImGuiCol_ResizeGripActive] = none;
    c[ImGuiCol_Tab] = none;
    c[ImGuiCol_TabHovered] = ink(0.08f);
    c[ImGuiCol_TabSelected] = ink(0.05f);
    c[ImGuiCol_TabSelectedOverline] = L.accent;
    c[ImGuiCol_TabDimmed] = none;
    c[ImGuiCol_TabDimmedSelected] = ink(0.05f);
    c[ImGuiCol_TabDimmedSelectedOverline] = L.accent;
    c[ImGuiCol_TableHeaderBg] = none;
    c[ImGuiCol_TableBorderStrong] = ink(0.08f);
    c[ImGuiCol_TableBorderLight] = ink(0.05f);
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = ink(0.03f);
    c[ImGuiCol_PlotLines] = L.accent_hi;
    c[ImGuiCol_PlotLinesHovered] = L.accent_hi;
    c[ImGuiCol_TextSelectedBg] = ImVec4(L.accent.x, L.accent.y, L.accent.z, 0.45f);
    c[ImGuiCol_NavHighlight] = L.accent_hi;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.5f);
}

// text drawn letter by letter with extra space between, measured the way it is drawn
float TrackedWidth(const char* text, float size, float tracking) {
    float w = 0;
    ImFont* f = ImGui::GetFont();
    for (const char* p = text; *p; p++) w += f->CalcTextSizeA(size, FLT_MAX, 0, p, p + 1).x + tracking;
    return w > 0 ? w - tracking : 0;
}
void DrawTracked(ImDrawList* d, ImVec2 at, float size, ImU32 col, const char* text, float tracking) {
    ImFont* f = ImGui::GetFont();
    for (const char* p = text; *p; p++) {
        d->AddText(f, size, at, col, p, p + 1);
        at.x += f->CalcTextSizeA(size, FLT_MAX, 0, p, p + 1).x + tracking;
    }
}

ImVec4 Rgba(int r, int g, int b, float a) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); }

// a < value > picker over (label, value) pairs in the current row: its arrows, or left and right on a controller or
// the keys, step through them; a click in the middle, A or Enter opens the whole list. True when the value changed
template <typename T>
bool Choice(const char* id, T& value, const std::vector<std::pair<std::string, T>>& items) {
    const int n = int(items.size());
    int cur = -1;
    for (int i = 0; i < n; i++)
        if (items[size_t(i)].second == value) cur = i;
    const float em = ImGui::GetFontSize(), h = ImGui::GetFrameHeight();
    const float w = std::max(ImGui::GetContentRegionAvail().x, 4.0f * h);
    const ImVec2 a = ImGui::GetCursorScreenPos(), z(a.x + w, a.y + h);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h));
    FocusIfFirst();
    const ImGuiID iid = ImGui::GetItemID(), popup = ImHashStr("##ChoicePopup", 0, iid);
    const bool hovered = ImGui::IsItemHovered(), focused = ImGui::IsItemFocused();
    const bool open = ImGui::IsPopupOpen(popup, ImGuiPopupFlags_None);
    const float lx = a.x + 0.9f * em, rx = z.x - 0.9f * em;  // the arrows' middles
    int step = 0;
    if (pressed) {
        const float x = ImGui::GetIO().MousePos.x;
        const bool mouse = MouseMode() && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        step = mouse && x < lx + 0.9f * em ? -1 : mouse && x > rx - 0.9f * em ? 1 : 0;
        if (!step && !open) ImGui::OpenPopupEx(popup);
    }
    if (focused && !open) {  // left and right step it, and do not move to another setting
        for (ImGuiKey k : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow})
            ImGui::SetKeyOwner(k, iid);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)) step = 1;
    }
    bool changed = false;
    if (step && n) {
        int next = cur < 0 ? 0 : std::clamp(cur + step, 0, n - 1);
        if (next != cur) {
            cur = next;
            value = items[size_t(cur)].second;
            changed = true;
            if (std::getenv("XBE_MENU_KEYS")) LOGR("settings menu test: stepped to %s", items[size_t(cur)].first.c_str());
        }
    }
    ImDrawList* d = ImGui::GetWindowDrawList();
    const Look& L = CurrentLook();
    d->AddRectFilled(a, z, IM_COL32(255, 255, 255, hovered || open ? 26 : 15), 0.2f * em);
    ImGui::RenderNavHighlight(ImRect(a, z), iid);
    const ImU32 lit = ImGui::GetColorU32(L.accent), dim = ImGui::GetColorU32(ImVec4(L.accent.x, L.accent.y, L.accent.z, 0.3f));
    const float cy = a.y + h * 0.5f, s = 0.27f * em, th = std::max(1.5f, 0.11f * em);
    const ImVec2 left[3] = {{lx + s * 0.5f, cy - s}, {lx - s * 0.5f, cy}, {lx + s * 0.5f, cy + s}};
    const ImVec2 right[3] = {{rx - s * 0.5f, cy - s}, {rx + s * 0.5f, cy}, {rx - s * 0.5f, cy + s}};
    d->AddPolyline(left, 3, cur > 0 ? lit : dim, ImDrawFlags_None, th);
    d->AddPolyline(right, 3, cur + 1 < n ? lit : dim, ImDrawFlags_None, th);
    const std::string shown = cur >= 0 ? items[size_t(cur)].first : std::string("Custom");
    const ImVec2 ts = ImGui::CalcTextSize(shown.c_str());
    d->PushClipRect(ImVec2(lx + s, a.y), ImVec2(rx - s, z.y), true);
    d->AddText(ImVec2(std::max(a.x + (w - ts.x) * 0.5f, lx + s), cy - ts.y * 0.5f), ImGui::GetColorU32(ImGuiCol_Text),
               shown.c_str());
    d->PopClipRect();
    if (ImGui::BeginComboPopup(popup, ImRect(a, z), ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < n; i++) {
            bool sel = i == cur;
            ImGui::PushID(i);
            if (ImGui::Selectable(items[size_t(i)].first.c_str(), sel) && !sel) {
                value = items[size_t(i)].second;
                changed = true;
            }
            ImGui::PopID();
            if (sel && ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

// mechassault-recomp patch (Original switch, 2026-12-26): the rows drawn while one lives greyed out when the game
// holds that setting (GameInfo::held, the setting's key in the settings file)
struct Held {
    bool on;
    explicit Held(const char* key) : on(kGame.held && kGame.held(key)) {
        if (on) ImGui::BeginDisabled();
    }
    ~Held() {
        if (on) ImGui::EndDisabled();
    }
};

// a row with a choice, a toggle or a slider, and its description
template <typename T>
bool RowChoice(const char* label, T& value, const std::vector<std::pair<std::string, T>>& items, const char* hint) {
    Row(label);
    ImGui::PushID(label);
    bool changed = Choice<T>("##v", value, items);
    ImGui::PopID();
    Hint(hint);
    return changed;
}
bool RowCheck(const char* label, bool& value, const char* hint) {
    Row(label);
    ImGui::PushID(label);
    bool changed = Toggle("##v", value);
    ImGui::PopID();
    Hint(hint);
    return changed;
}
bool RowSlider(const char* label, uint32_t& value, int lo, int hi, const char* format, const char* hint) {
    Row(label);
    ImGui::PushID(label);
    bool changed = Slider("##v", value, lo, hi, format);
    ImGui::PopID();
    Hint(hint);
    return changed;
}

void DisplayPage(Settings& s, const Settings& before) {
    // mechassault-recomp patch (7-page menu, j 2026-12-27): Original mode's switch is on GAME now; this page still has
    // rows it holds, so it says why they are greyed out
    if (kGame.held && kGame.held("aspect_ratio")) Note("Original mode is on: greyed settings are as on the Xbox");
    if (RowChoice<DisplayMode>("Window mode", s.display_mode,
                               {{"Fullscreen", DisplayMode::Fullscreen},
                                {"Borderless", DisplayMode::Borderless},
                                {"Windowed", DisplayMode::Windowed}},
                               "Fullscreen switches the display's mode. Borderless is a window covering the screen."))
        DisplayChanged(before);
    // which display; a new one starts at its desktop resolution and rate
    static std::vector<Monitor> monitors;
    bool new_monitor = false;
    if (ImGui::IsWindowAppearing() || monitors.empty()) monitors = Monitors();
    if (monitors.size() > 1) {
        std::vector<std::pair<std::string, std::string>> list{{"Automatic", ""}};
        for (const Monitor& m : monitors)
            list.push_back({"Display " + std::to_string(m.number) + "  (" + std::to_string(m.width) + " x " +
                                std::to_string(m.height) + (m.primary ? ", main)" : ")"),
                            m.device});
        if (RowChoice<std::string>("Monitor", s.monitor, list, "Which display the game opens on. Moving the game window to another display picks it here too.")) {
            s.width = s.height = 0;
            s.refresh_hz = 0;
            new_monitor = true;
            DisplayChanged(before);
        }
    }
    static std::vector<Resolution> modes;
    if (ImGui::IsWindowAppearing() || modes.empty() || new_monitor) modes = Resolutions();
    // no "Desktop" entry (j, 2026-11-24): the default (0 x 0) shows as the desktop's own size
    std::vector<std::pair<std::string, Resolution>> res;
    // mechassault-recomp patch (j, 2026-12-07): smallest first, so the right arrow goes bigger (Resolutions() lists the
    // largest first)
    for (auto it = modes.rbegin(); it != modes.rend(); ++it)
        res.push_back({std::to_string(it->w) + " x " + std::to_string(it->h), *it});
    Resolution cur{s.width, s.height};
    if (!cur.w || !cur.h) {
#ifndef _WIN32
        Mode desk = Desktop();  // mechassault-recomp patch (native Linux build)
        cur = {desk.width, desk.height};
#else
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (GetMonitorInfoW(static_cast<HMONITOR>(ChosenMonitor()), &mi) &&
            EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm))
            cur = {dm.dmPelsWidth, dm.dmPelsHeight};
#endif
    }
    if (RowChoice<Resolution>("Resolution", cur, res,
                              "The size of the window or screen. How sharp the game is drawn is Internal resolution, "
                              "under Graphics.")) {
        s.width = cur.w;
        s.height = cur.h;
        DisplayChanged(before);
    }
    // the display's rate and whether 60 fps divides it evenly: the refresh rate's and V-Sync's description
    char pacing[200] = "";
    if (uint32_t now_hz = RefreshHz(); now_hz > 1 && !EvenFor60(now_hz))
        std::snprintf(pacing, sizeof(pacing), " Your display runs at %u Hz, which 60 fps doesn't divide evenly: use "
                      "G-Sync or FreeSync, or 60 or 120 Hz, for the smoothest motion.", now_hz);
    if (s.display_mode == DisplayMode::Fullscreen) {
        static std::vector<uint32_t> rates;
        static uint64_t rates_for = ~0ull;
        uint64_t key = uint64_t(s.width) << 32 | s.height;
        if (ImGui::IsWindowAppearing() || key != rates_for) {
            rates = RefreshRates(s.width, s.height);
            rates_for = key;
        }
        std::vector<std::pair<std::string, uint32_t>> hz{{"Desktop", 0}};
        // mechassault-recomp patch: lowest first, so the right arrow goes higher (RefreshRates lists the highest first)
        for (auto it = rates.rbegin(); it != rates.rend(); ++it)
            hz.push_back({std::to_string(*it) + " Hz" + (EvenFor60(*it) ? "  (smooth 60)" : ""), *it});
        std::string hint = std::string("Rates marked smooth 60 show every 60 fps frame for the same time.") + pacing;
        if (RowChoice<uint32_t>("Refresh rate", s.refresh_hz, hz, hint.c_str())) DisplayChanged(before);
    }
    // MechAssault draws 4:3: the widescreen choices widen its camera (src/game/widescreen.cpp), Stretch stretches
    if (Held h("aspect_ratio"); RowChoice<uint32_t>("Aspect ratio", s.aspect_ratio,
                            {{"Fit screen", kAspectWide},
                             {"16:9", kAspectWide169},
                             {"21:9", kAspectWide219},
                             {"4:3 (original)", kAspect43},
                             {"Stretch", kAspectFill}},
                            "Fit screen shows more of the scene at the sides, in your screen's shape. 16:9 and 21:9 do "
                            "the same at those shapes. Menus and movies stay 4:3."))
        Changed();
    // HUD at the edges is on CAMERA & HUD now, beside HUD style (src/common/game_info.cpp HudRows)
    if (RowSlider("Brightness", s.brightness, 50, 200, "%d%%", "100% is the original picture.")) Changed();
    Heading("Frame rate");
    if (Held h("fps_cap"); RowChoice<uint32_t>("FPS limit", s.fps_cap,
                            // mechassault-recomp patch (j 2026-12-30): 30 to 240, then Unlimited and Display; a
                            // saved value no longer listed (165) moves to the next lower one (settings.cpp FpsCapListed)
                            {{"30", 30}, {"60", 60}, {"120", 120}, {"144", 144}, {"240", 240},
                             {"Unlimited", 0}, {"Display", kFpsCapRefresh}},
                            "A cap only: the game keeps its normal speed at any frame rate. A limit above your "
                            "display's refresh rate is reached with V-Sync on too: the picture may then tear."))
        Changed();
    std::string vsync = std::string("Frames wait for the display, so the picture never tears, unless the FPS limit is "
                                    "set above the display's refresh rate.") + pacing;
    if (RowCheck("V-Sync", s.vsync, vsync.c_str())) Changed();
    if (RowChoice<uint32_t>("FPS counter", s.perf_overlay, {{"Off", 0}, {"On", 1}, {"Detailed", 2}},
                            "Top left corner. F2 steps it. Detailed adds frame times, a graph, CPU and memory."))
        Changed();
}

// mechassault-recomp patch (7-page menu, j 2026-12-27): three groups. Sharpness: how the picture is made; Textures:
// with AI upscaling (from the old TEXTURES page); World: the game's draw distance and shadows (GameInfo::menu, with
// Terrain filtering at the end of Textures)
void GraphicsPage(Settings& s) {
    Heading("Sharpness");
    std::vector<std::pair<std::string, uint32_t>> scales;
    for (uint32_t i = 1; i <= kMaxRenderScale; i++)
        scales.push_back({std::to_string(i) + "x", i});  // mechassault-recomp patch (j 2026-12-30): no sizes beside them
    scales.push_back({LowEndGpu() ? "Auto (up to 2x)" : "Auto", 0});
    char hint[200];
    float now = RenderScale(480);
    std::snprintf(hint, sizeof(hint), "How sharp the game is drawn: 1x is the Xbox's 640 x 480, now %.0f x %.0f. Auto "
                  "matches your screen.", 640 * now, 480 * now);
    if (RowChoice<uint32_t>("Internal resolution", s.render_scale, scales, hint)) {
        if (!s.render_scale) s.render_percent = 100;
        Changed();
    }
    if (RowChoice<uint32_t>("Upscaling", s.upscaler, {{"FSR 1", 1}, {"Bilinear", 0}},
                            "When the internal resolution is below your screen's: FSR 1 keeps edges crisp."))
        Changed();
    // one Sharpening row (was FSR sharpening and Sharpening): FSR's own while it upscales (gpu/d3d12.cpp Upscale: the
    // picture more than 2% taller than the render), else the sharpening of the finished picture (Sharpen)
    const bool fsr = s.upscaler == 1 && ImGui::GetIO().DisplaySize.y > 480.0f * RenderScale(480) * 1.02f;
    uint32_t& sharp = fsr ? s.fsr_sharpness : s.sharpen;
    if (RowSlider("Sharpening", sharp, 0, 20, sharp ? "%d" : "Off",
                  fsr ? "How much FSR 1 sharpens as it upscales (it is upscaling now). At a higher internal resolution "
                        "this row sharpens the finished picture instead, with its own amount."
                      : "Sharpens the finished picture (contrast-adaptive sharpening). While FSR 1 upscales, this row "
                        "is FSR's own sharpening, with its own amount."))
        Changed();
    if (RowChoice<uint32_t>("Anti-aliasing", s.anti_aliasing, {{"Off", 0}, {"FXAA", 1}, {"SMAA", 2}},
                            "Smooths jagged edges. SMAA keeps textures sharper than FXAA."))
        Changed();
    Heading("Textures");
    if (Held h("ai_textures"); RowChoice<uint32_t>("AI upscaling", s.ai_textures, {{"Off", 0}, {"AI 2x", 2}, {"AI 4x", 4}},
                            "Experimental. Sharper textures, upscaled by AI on this PC from your own game files. "
                            "Turn it off to see the original textures."))
        Changed();
    if (Held h("anisotropic_filtering"); RowChoice<uint32_t>("Anisotropic filtering", s.aniso,
                            {{"Original", 0}, {"2x", 2}, {"4x", 4}, {"8x", 8}, {"16x", 16}},
                            "Keeps floors and walls sharp at an angle."))
        Changed();
    if (Held h("texture_detail"); RowSlider("Texture detail", s.texture_detail, 0, 15, s.texture_detail ? "+%d" : "Original",
                  "Sharper textures in the distance. High values can shimmer while moving; anisotropic filtering helps."))
        Changed();
    if (kGame.menu) kGame.menu();  // the game's rows on this page (MenuPage("Graphics"): Terrain filtering, World)
}

// mechassault-recomp patch (7-page menu, j 2026-12-27): the old NETWORK page's rows that players still need, as one
// row on GAME that opens: the join address and Players from the internet (and Online Play's switch where it is built).
// The adapter choice left the menu: lan_adapter in settings.toml (the game searches every network by itself)
void InternetRows(Settings& s) {
    static bool open = false;
    if (ImGui::IsWindowAppearing()) open = false;
    Row("Internet play");
    if (Button("##internet", open ? "Hide" : "Show")) open = !open;
    Hint("Only to play over the internet without a virtual LAN, or over Tailscale: the host's address to join, and "
         "letting players from the internet in. A home network, Radmin VPN, ZeroTier or Hamachi need nothing here.");
    if (!open) {
        if (s.internet_peers) Note("Players from the internet are allowed.");
        return;
    }
    static char join[128] = {};
    static bool loaded = false;
    if (!loaded || ImGui::IsWindowAppearing()) {
        std::snprintf(join, sizeof(join), "%s", s.join_ip.c_str());
        loaded = true;
    }
    Row("    Join address");
    if (ImGui::InputTextWithHint("##join", "a host's address", join, sizeof(join))) {
        s.join_ip = join;
        Changed();
    }
    Hint("The address of a host to join: its Tailscale address, or its public address when it forwards UDP ports 21000 "
         "to 21002 and allows players from the internet. Then Multiplayer > LAN / Virtual LAN in the game.");
    // mechassault-recomp patch (j, 2026-12-09): xdk/xnet.cpp Allowed
    if (RowCheck("    Allow internet players", s.internet_peers,
                 "Off: LAN / Virtual LAN only hears this PC's own networks (LAN or virtual LAN) and the join address. On: "
                 "anyone who can reach your forwarded ports can send the game data. Only for a host whose friends "
                 "join by its address; turn it off afterwards."))
        Changed();
    online::MenuRows();  // mechassault-recomp patch: Online Play (Direct Connection's switch), where it is built
}

// mechassault-recomp patch (from Breakdown, j 2026-12-17): the texture pack, dumping and their folders; on EXTRAS
// under the cheats since the 7-page menu (j 2026-12-27), AI upscaling on GRAPHICS

std::string Utf8Name(const std::filesystem::path& p) {
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// the texture packs: the folders in textures\replacement, by name
std::vector<std::string> TexturePacks() {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(Paths().textures / "replacement", ec), end; !ec && it != end;
         it.increment(ec)) {
        std::string name = Utf8Name(it->path().filename());
        if (it->is_directory(ec) && !name.empty() && name[0] != '.') out.push_back(name);
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) {
            return std::tolower(static_cast<unsigned char>(x)) < std::tolower(static_cast<unsigned char>(y));
        });
    });
    return out;
}

// a folder in the system's file manager, made first when missing
void OpenFolder(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    LOGR("settings menu: opening %s", Utf8Name(dir).c_str());
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", dir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    std::string url = "file://";
    for (unsigned char c : Utf8Name(dir)) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            url += char(c);
        } else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            url += hex;
        }
    }
    if (!SDL_OpenURL(url.c_str())) LOGR("settings menu: no file manager opened (%s)", SDL_GetError());
#endif
}

// a button filling the control column
bool RowButton(const char* label, const char* button, const char* hint) {
    Row(label);
    ImGui::PushID(label);
    bool pressed = Button("##b", button);  // the menu's own button look
    ImGui::PopID();
    Hint(hint);
    return pressed;
}

void TextureRows(Settings& s) {
    const std::filesystem::path root = Paths().textures;
    Heading("Texture packs");
    static std::vector<std::string> packs;
    static uint32_t frames = 0;
    if (ImGui::IsWindowAppearing() || frames++ % 120 == 0) packs = TexturePacks();  // packs added while it is open
    const std::string off = "\x01off";
    std::vector<std::pair<std::string, std::string>> items{{"Off", off}, {"All", ""}};
    for (const std::string& p : packs) items.push_back({p, p});
    if (!s.texture_pack.empty() && std::find(packs.begin(), packs.end(), s.texture_pack) == packs.end())
        items.push_back({s.texture_pack + " (missing)", s.texture_pack});
    std::string pack = s.custom_textures ? s.texture_pack : off;
    if (Held h("custom_textures"); RowChoice<std::string>("Texture pack", pack, items,
                               "Images that replace the game's textures. All uses the whole texture pack folder; a "
                               "pack's name uses only its own folder.")) {
        s.custom_textures = pack != off;
        if (s.custom_textures) s.texture_pack = pack;
        Changed();
    }
    std::filesystem::path pack_dir = root / "replacement";
    if (s.custom_textures && !s.texture_pack.empty())
        pack_dir /= std::filesystem::path(std::u8string(s.texture_pack.begin(), s.texture_pack.end()));
    if (RowButton("Pack folder", "Open",
                  "Opens the texture pack folder (the pack's own when one is picked). Put each pack in a folder of "
                  "its own here."))
        OpenFolder(pack_dir);

    Heading("Make your own");
    if (RowCheck("Dump textures", s.dump_textures,
                 "Saves each texture the game shows, once. An edited copy with the same name in a texture pack "
                 "replaces it. Slows the game while on."))
        Changed();
    if (RowChoice<uint32_t>("Dump format", s.texture_dump_format, {{"PNG", 0}, {"DDS", 1}},
                            "PNG opens in any paint program. DDS keeps the console's own compression."))
        Changed();
    if (RowButton("Dumps folder", "Open", "Opens the folder the dumped textures go to."))
        OpenFolder(root / "dumps");
}

// mechassault-recomp patch (6-page menu, j 2026-12-27): GAME first, with Original mode; NETWORK's rows that players
// need went to GAME, TEXTURES' to GRAPHICS (AI upscaling) and EXTRAS (packs, dumping, under the cheats), the HUD rows
// from DISPLAY joined CAMERA; CONTROLS shows the controller's settings or the keyboard and mouse's, by a switch at its
// top (src/common/controls_page.cpp)
constexpr int kPages = 6;
constexpr const char* kPageNames[kPages] = {"GAME", "DISPLAY", "GRAPHICS", "CAMERA & HUD", "CONTROLS", "EXTRAS"};
constexpr int kGamePage = 0, kDisplay = 1, kGraphics = 2, kCamera = 3, kControls = 4, kExtras = 5;

bool g_page_top = false;  // mechassault-recomp patch (Original switch): the game's rows at a page's top (MenuPage)

void Page(Settings& s, const Settings& before, int i) {
    Rows(true);
    // mechassault-recomp patch: Online Play's Direct Connection warning waits for an answer on GAME: it alone
    // (xdk/online.h)
    if (i == kGamePage && online::Asking()) {
        online::MenuRows();
        Rows(false);
        return;
    }
    // mechassault-recomp patch (Original switch, 2026-12-26): the game's rows at the top of every page, before the
    // page's own: MenuPage("Top <page>") is true for them
    g_page_top = true;
    if (kGame.menu) kGame.menu();
    g_page_top = false;
    if (i == kDisplay) DisplayPage(s, before);
    if (i == kGraphics) GraphicsPage(s);  // the game's rows at its end
    if (i != kDisplay && i != kGraphics && kGame.menu) kGame.menu();  // the game's pages (MenuPage)
    if (i == kGamePage) InternetRows(s);  // under the game's Multiplayer heading
    if (i == kExtras) TextureRows(s);    // under the cheats
    Rows(false);
}

// mechassault-recomp patch (6-page menu, j 2026-12-27): the foot's Reset page: the page's settings back to their
// defaults, the runtime's here and the game's through GameInfo::reset (GAME has none to reset)
void ResetPage(Settings& s, int i) {
    const Settings d;
    if (i == kDisplay) {
        s.display_mode = d.display_mode;
        s.width = d.width;
        s.height = d.height;
        s.refresh_hz = d.refresh_hz;
        s.aspect_ratio = d.aspect_ratio;
        s.brightness = d.brightness;
        s.fps_cap = d.fps_cap;
        s.vsync = d.vsync;
        s.perf_overlay = d.perf_overlay;
    } else if (i == kGraphics) {
        s.render_percent = d.render_percent;
        s.render_scale = d.render_scale;
        s.upscaler = d.upscaler;
        s.fsr_sharpness = d.fsr_sharpness;
        s.sharpen = d.sharpen;
        s.anti_aliasing = d.anti_aliasing;
        s.ai_textures = d.ai_textures;
        s.aniso = d.aniso;
        s.texture_detail = d.texture_detail;
    } else if (i == kCamera) {
        s.hud_edges = d.hud_edges;
    } else if (i == kExtras) {
        s.custom_textures = d.custom_textures;
        s.texture_pack = d.texture_pack;
        s.dump_textures = d.dump_textures;
        s.texture_dump_format = d.texture_dump_format;
    }
    if (kGame.reset) kGame.reset(kPageNames[i]);
    LOGR("settings menu: reset page %s", kPageNames[i]);
    Changed(i == kDisplay || i == kGraphics);
}

// Check for updates' state, a line under its button (empty when there is nothing to say)
std::string UpdateLine(const update::Status& st) {
    using update::State;
    char line[160] = "";
    switch (st.state) {
        case State::Idle: break;
        case State::Checking: std::snprintf(line, sizeof(line), "Checking..."); break;
        case State::UpToDate: std::snprintf(line, sizeof(line), "Up to date"); break;
        case State::NoReleases: std::snprintf(line, sizeof(line), "No releases yet"); break;
        case State::Failed: std::snprintf(line, sizeof(line), "Could not check for updates"); break;
        case State::Available:
            std::snprintf(line, sizeof(line), "Version %s is available%s", st.latest.c_str(),
                          st.error.empty() ? "" : " (the last try failed, see the log)");
            break;
        case State::Installing:
            std::snprintf(line, sizeof(line), "Updating to %s...  %.0f%%", st.latest.c_str(), st.progress * 100);
            break;
        case State::Installed: std::snprintf(line, sizeof(line), "Restarting..."); break;
    }
    return line;
}

// the version for the foot, in capitals
std::string VersionText() {
    std::string text;
    for (char ch : update::Version()) text += char(std::toupper(static_cast<unsigned char>(ch)));
    return text;
}

std::atomic<const char*> g_pad_names[4] = {"A", "B", "LB", "RB"};  // SetPadNames

// a button's use in the foot: its key caps ("<>" draws the left and right arrows), then what it does, centred on y;
// the width it took (d null: the width only, nothing drawn)
float KeyHint(ImDrawList* d, float x, float y, float em, std::initializer_list<const char*> keys, const char* what) {
    ImFont* f = ImGui::GetFont();
    const float ks = 0.6f * em, kh = 1.15f * em, kp = 0.3f * em, x0 = x;
    const ImU32 line = IM_COL32(255, 255, 255, 64), text = ImGui::GetColorU32(ImGuiCol_Text),
                muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    for (const char* k : keys) {
        const bool arrows = std::strcmp(k, "<>") == 0;
        const float tw = arrows ? 1.3f * em : f->CalcTextSizeA(ks, FLT_MAX, 0, k).x, kw = std::max(tw + 2 * kp, kh);
        if (!d) {
            x += kw + 0.25f * em;
            continue;
        }
        d->AddRect(ImVec2(x, y - kh * 0.5f), ImVec2(x + kw, y + kh * 0.5f), line, 0.18f * em, 0, std::max(1.0f, 0.045f * em));
        if (arrows) {
            const float cx = x + kw * 0.5f, s = 0.2f * em;
            d->AddTriangleFilled(ImVec2(cx - 0.6f * em, y), ImVec2(cx - 0.2f * em, y - s), ImVec2(cx - 0.2f * em, y + s), text);
            d->AddTriangleFilled(ImVec2(cx + 0.6f * em, y), ImVec2(cx + 0.2f * em, y + s), ImVec2(cx + 0.2f * em, y - s), text);
        } else {
            d->AddText(f, ks, ImVec2(x + (kw - tw) * 0.5f, y - ks * 0.56f), text, k);
        }
        x += kw + 0.25f * em;
    }
    x += 0.2f * em;
    const float ws = 0.68f * em, wt = 0.04f * em;
    if (d) DrawTracked(d, ImVec2(x, y - ws * 0.56f), ws, muted, what, wt);
    return x - x0 + TrackedWidth(what, ws, wt) + 1.4f * em;
}

// a text button in the foot, muted until pointed at or chosen; at.x its left, at.y its middle. True when pressed
bool FootButton(const char* id, const char* label, ImVec2 at, float size) {
    const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, label);
    const float m = size * 0.45f;
    ImGui::SetCursorScreenPos(ImVec2(at.x - m, at.y - ts.y * 0.5f - m));
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(ts.x + 2 * m, ts.y + 2 * m));
    const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    ImGui::RenderNavHighlight(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), ImGui::GetItemID());
    ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), size, ImVec2(at.x, at.y - ts.y * 0.5f),
                                        ImGui::GetColorU32(lit ? ImGuiCol_Text : ImGuiCol_TextDisabled), label);
    return pressed;
}

// the reticle beside the title: a ring, its cross reaching past it
void Reticle(ImDrawList* d, ImVec2 c, float r, float reach, float thick, ImU32 col) {
    d->AddCircle(c, r, col, 40, thick);
    d->AddLine(ImVec2(c.x, c.y - r - reach), ImVec2(c.x, c.y + r + reach), col, thick);
    d->AddLine(ImVec2(c.x - r - reach, c.y), ImVec2(c.x + r + reach, c.y), col, thick);
}

// XBE_MENU_TAB=<name> (tests, screenshots): the page the menu opens on
int TestPage() {
    static int page = [] {
        const char* want = std::getenv("XBE_MENU_TAB");
        if (!want) return -1;
        for (int i = 0; i < kPages; i++)
            if (_stricmp(want, kPageNames[i]) == 0) return i;
        if (_stricmp(want, "Gameplay") == 0) return kGamePage;
        // the pages' names before the 7-page menu (older test scripts)
        static const std::pair<const char*, int> kOld[] = {{"NETWORK", kGamePage}, {"TEXTURES", kExtras},
                                                           {"CHEATS", kExtras},    {"CONTROLLER", kControls},
                                                           {"KEYBOARD", kControls}, {"CAMERA", kCamera}};
        for (auto [name, page] : kOld)
            if (_stricmp(want, name) == 0) return page;
        return -1;
    }();
    return page;
}

void Menu() {
    Settings& s = Get();
    const Settings before = s;  // what a display change can go back to
    ImGuiIO& io = ImGui::GetIO();
    const float em = ImGui::GetFontSize();
    const Look& L = CurrentLook();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    // the panel in the middle of the screen, the game dimmed behind it and a soft shadow under it
    const float pw = std::min(46.0f * em, W - 2.0f * em), ph = std::min(35.0f * em, H - 1.5f * em);
    const ImVec2 p0(std::floor((W - pw) * 0.5f), std::floor((H - ph) * 0.5f)), p1(p0.x + pw, p0.y + ph);
    const float r = 0.45f * em, pad = 1.9f * em;
    {
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        bg->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), IM_COL32(6, 4, 5, 140));
        for (int i = 1; i <= 8; i++) {
            float g = float(i) * 0.4f * em;
            bg->AddRectFilled(ImVec2(p0.x - g, p0.y - g + 1.2f * em), ImVec2(p1.x + g, p1.y + g + 1.2f * em),
                              IM_COL32(0, 0, 0, 16), r + g);
        }
    }
    ImGui::SetNextWindowPos(p0, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(pw, ph), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    static int want_tab = -1;
    if (!g_menu_drawn) {
        ImGui::SetNextWindowFocus();  // a controller can move in it at once
        if (TestPage() >= 0) want_tab = TestPage();
        g_focus_first = 1;
    }
    g_menu_drawn = true;
    static bool popup_before = false;  // B that closed a list this frame must not close the menu too
    bool open = true;
    g_hint.clear();
    g_rows_id = 0;
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                             ImGuiWindowFlags_NoBackground;
    bool began = ImGui::Begin("Settings##mechassault-recomp", nullptr, flags);
    ImGui::PopStyleVar();
    if (began) {
        ImDrawList* d = ImGui::GetWindowDrawList();
        const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text), muted = ImGui::GetColorU32(ImGuiCol_TextDisabled),
                    red = ImGui::GetColorU32(L.accent);
        {  // near black, a little lighter at the top. It stops short of 13, 11, 12: Windows' window captures
           // (PrintWindow, so the test screenshots) show that exact colour as black
            const int v0 = d->VtxBuffer.Size;
            d->AddRectFilled(p0, p1, IM_COL32(18, 15, 16, 245), r);
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(d, v0, d->VtxBuffer.Size, p0, ImVec2(p0.x, p1.y),
                                                          IM_COL32(22, 18, 19, 255), IM_COL32(14, 12, 13, 255));
        }
        d->AddRect(p0, p1, IM_COL32(255, 255, 255, 15), r);
        // LB and RB change the page
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
            !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) want_tab = (g_tab + kPages - 1) % kPages;
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) want_tab = (g_tab + 1) % kPages;
            if (want_tab >= 0 && want_tab != g_tab) g_focus_first = 2;
        }
        // the title: the reticle, the game's name in spaced capitals, SETTINGS under it; F1 CLOSE at the right
        std::string title;
        for (const wchar_t* c = kGame.short_title; *c; c++) title += *c < 0x80 ? char(std::toupper(int(*c))) : '?';
        const float top = p0.y + 1.3f * em, tsize = 1.3f * em;
        Reticle(d, ImVec2(p0.x + pad + 0.75f * em, top + 0.85f * em), 0.68f * em, 0.26f * em, std::max(1.5f, 0.09f * em), red);
        const float tx = p0.x + pad + 2.15f * em;
        DrawTracked(d, ImVec2(tx, top), tsize, text, title.c_str(), 0.26f * em);
        DrawTracked(d, ImVec2(tx + std::max(1.0f, 0.035f * em), top), tsize, text, title.c_str(), 0.26f * em);  // heavier
        DrawTracked(d, ImVec2(tx + 0.03f * em, top + tsize * 1.1f), 0.56f * em, muted, "SETTINGS", 0.22f * em);
        {
            const char* close = "F1  CLOSE";
            const float cs = 0.64f * em, ct = 0.09f * em, cw = TrackedWidth(close, cs, ct), m = 0.4f * em;
            const ImVec2 at(p1.x - pad - cw, top + 0.6f * em);
            ImGui::SetCursorScreenPos(ImVec2(at.x - m, at.y - m));
            if (ImGui::InvisibleButton("##close", ImVec2(cw + 2 * m, cs + 2 * m))) open = false;
            const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            ImGui::RenderNavHighlight(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), ImGui::GetItemID());
            DrawTracked(d, at, cs, lit ? text : muted, close, ct);
            Hint("Closes the menu. On a controller: B, or Back and Start together.");
        }
        // the pages as tabs: spaced capitals, the open one white over a glowing red line
        const float tabs_y = p0.y + 4.3f * em, tab_h = 2.1f * em, ls = 0.7f * em, lt = 0.13f * em;
        float x = p0.x + pad, names = 0;
        for (const char* n : kPageNames) names += TrackedWidth(n, ls, lt);
        // the gap round each name, less when they would run past the edge
        const float gap = std::clamp((p1.x - p0.x - 2 * pad - names) / kPages - 0.25f * em, 0.6f * em, 1.9f * em);
        for (int i = 0; i < kPages; i++) {
            if (want_tab == i && g_tab != i) {
                g_tab = i;
                LOGR("settings menu: page %s", kPageNames[i]);
            }
            const float w = TrackedWidth(kPageNames[i], ls, lt) + gap;
            ImGui::SetCursorScreenPos(ImVec2(x, tabs_y));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##tab", ImVec2(w, tab_h)) && g_tab != i) {
                g_tab = i;
                g_focus_first = 1;
                LOGR("settings menu: page %s", kPageNames[i]);
            }
            const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            ImGui::RenderNavHighlight(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), ImGui::GetItemID());
            ImGui::PopID();
            const bool sel = g_tab == i;
            DrawTracked(d, ImVec2(x + gap * 0.5f, tabs_y + (tab_h - ls) * 0.5f - 0.08f * em), ls, sel || lit ? text : muted,
                        kPageNames[i], lt);
            if (sel) {
                const float lh = std::max(2.0f, 0.13f * em), y = tabs_y + tab_h - lh;
                for (int g = 4; g >= 1; g--) {
                    const float e = float(g) * 0.16f * em;
                    d->AddRectFilled(ImVec2(x - e, y - e), ImVec2(x + w + e, y + lh + e),
                                     ImGui::GetColorU32(ImVec4(L.accent.x, L.accent.y, L.accent.z, 0.09f)), e);
                }
                d->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + lh), red);
            }
            x += w + 0.25f * em;
        }
        const float rule = tabs_y + tab_h;
        d->AddLine(ImVec2(p0.x, rule), ImVec2(p1.x, rule), IM_COL32(255, 255, 255, 18));
        // the page's rows; the lit row's bar (last frame's place) under them
        const float foot_h = 2.5f * em, hint_h = 4.1f * em, inset = 0.8f * em;
        const float body_top = rule + 0.6f * em, body_bottom = p1.y - foot_h - hint_h;
        ImGui::SetCursorScreenPos(ImVec2(p0.x + pad - inset, body_top));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(inset, 0));
        ImGui::BeginChild("##page", ImVec2(pw - 2 * (pad - inset), body_bottom - body_top),
                          ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar();
        // mechassault-recomp patch (7-page menu, j 2026-12-27): a page opens at its top. The page's window is the same
        // for every page, so it kept the last page's scroll, and a long page opened partway down with its first rows
        // (the one picked) out of sight
        static int scrolled_for = -1;
        if (scrolled_for != g_tab || ImGui::IsWindowAppearing()) ImGui::SetScrollY(0.0f);
        scrolled_for = g_tab;
        if (g_sel_row.y > g_sel_row.x) {
            ImDrawList* cd = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos();
            const float right = wp.x + ImGui::GetWindowWidth() -
                                (ImGui::GetCurrentWindow()->ScrollbarY ? ImGui::GetStyle().ScrollbarSize : 0.0f);
            const float mid = wp.x + (right - wp.x) * 0.7f;  // red into purple, then fading out
            const ImU32 red = IM_COL32(196, 40, 47, 107), purple = IM_COL32(150, 40, 110, 46), clear = IM_COL32(150, 40, 110, 0);
            cd->AddRectFilledMultiColor(ImVec2(wp.x, g_sel_row.x), ImVec2(mid, g_sel_row.y), red, purple, purple, red);
            cd->AddRectFilledMultiColor(ImVec2(mid, g_sel_row.x), ImVec2(right, g_sel_row.y), purple, clear, clear, purple);
        }
        g_sel_row_next = ImVec2(0, 0);
        Page(s, before, g_tab);
        ImGui::EndChild();
        g_sel_row = g_sel_row_next;
        g_focus_first = 0;  // a page without rows
        if (static ImGuiID logged = 0; std::getenv("XBE_MENU_KEYS") && ImGui::GetFocusID() != logged) {  // tests
            logged = ImGui::GetFocusID();
            LOGR("settings menu test: focus %08X (%.40s)", logged, g_hint.c_str());
        }
        // the foot: a darker strip with the buttons' uses; the version at the right, Check for updates and Reset before it
        const ImVec2 f0(p0.x, p1.y - foot_h);
        d->AddRectFilled(f0, p1, IM_COL32(0, 0, 0, 90), r, ImDrawFlags_RoundCornersBottom);
        const float fy = f0.y + foot_h * 0.5f, fs = 0.68f * em;
        float bx = p1.x - pad;
        if (std::string ver = VersionText(); !ver.empty()) {
            const float vs = 0.6f * em, vt = 0.13f * em;
            bx -= TrackedWidth(ver.c_str(), vs, vt);
            DrawTracked(d, ImVec2(bx, fy - vs * 0.56f), vs, ImGui::GetColorU32(ImVec4(L.accent.x, L.accent.y, L.accent.z, 0.7f)),
                        ver.c_str(), vt);
            bx -= 1.6f * em;
        }
        auto foot_button = [&](const char* id, const std::string& label, const char* hint) {
            bx -= ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, label.c_str()).x;
            bool pressed = FootButton(id, label.c_str(), ImVec2(bx, fy), fs);
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) g_hint = hint;
            bx -= 1.5f * em;
            return pressed;
        };
        // mechassault-recomp patch (from Breakdown, j 2026-11-29: "there is no Exit game in the main menu"): the console
        // game has no way out, which on a Steam Deck or a controller-only PC left the Steam menu or a keyboard
        // mechassault-recomp patch (7-page menu, j 2026-12-27): Exit game and Reset page each ask for a second press,
        // as Remove downloaded content does; the question goes after a few seconds, or with the page or the menu
        static int asking = 0;  // 1 Reset page, 2 Exit game
        static double asked_at = 0;
        static int asked_tab = -1;
        if (asking && (ImGui::GetTime() - asked_at > 4.0 || asked_tab != g_tab || ImGui::IsWindowAppearing())) asking = 0;
        auto ask = [&](int what) {
            if (asking == what) {
                asking = 0;
                return true;
            }
            asking = what;
            asked_at = ImGui::GetTime();
            asked_tab = g_tab;
            return false;
        };
        if (foot_button("##exit", asking == 2 ? "Press again to exit" : "Exit game",
                        "Closes MechAssault, after a second press. Anything since your last save in the game is lost.") &&
            ask(2))
            PostMessageW(static_cast<HWND>(Window()), WM_CLOSE, 0, 0);
        const update::Status u = update::Current();
        const bool busy = u.state == update::State::Checking || u.state == update::State::Installing ||
                          u.state == update::State::Installed;
        if (update::ByLauncher()) {
            // mechassault-recomp patch: started by RecompLauncher, which installs each release itself
            foot_button("##update", "Updates: RecompLauncher",
                        "RecompLauncher keeps MechAssault up to date: it installs each new version itself.");
        } else if (u.state == update::State::Available && update::CanInstall()) {
            if (foot_button("##update", "Update to " + u.latest,
                            "Downloads the new version, closes the game and opens the setup, which gets it ready for your "
                            "PC. Your saves, settings and game stay as they are."))
                update::Install();
        } else if (u.state == update::State::Available && !update::DevelopmentLayout()) {
            // mechassault-recomp patch (from Breakdown): under Proton, no tar.exe to unpack the update with
            if (foot_button("##update", "Download " + u.latest,
                            "Opens the release page in your browser. Unpack its MechAssault.zip over this folder; your "
                            "saves, settings and game stay as they are."))
                update::OpenPage();
        } else {
            std::string state = UpdateLine(u);  // Checking..., Up to date and so on, in the button's place
            if (foot_button("##update", state.empty() ? std::string("Check for updates") : state,
                            update::DevelopmentLayout() && u.state == update::State::Available
                                ? "This is a build folder, not a release: update it with git pull and build.bat."
                                : "Looks for a newer version and installs it through the setup. Your saves, settings and "
                                  "game stay as they are.") &&
                !busy)
                update::Check();
        }
        if (g_tab != kGamePage &&
            foot_button("##reset", asking == 1 ? "Press again to reset" : "Reset page",
                        g_tab == kControls ? "Puts the settings shown back to their defaults, after a second press: the "
                                             "controller's, or the mouse's and every key."
                                           : "Puts every setting on this page back to its default, after a second press.") &&
            ask(1))
            ResetPage(s, g_tab);
        // the buttons' uses at the left, after the right side is laid out: a use that would run into the buttons is left
        // out (mechassault-recomp patch, j 2026-12-07: "Choose" drew under "Reset" in a 1920-wide window)
        {
            float fx = p0.x + pad;
            struct Use {
                std::initializer_list<const char*> keys;
                const char* what;
            };
            const char *a = g_pad_names[0], *b = g_pad_names[1], *lb = g_pad_names[2], *rb = g_pad_names[3];
            const Use uses[] = {{{a}, "Change"}, {{b}, "Close"}, {{lb, rb}, "Page"}, {{"<>"}, "Choose"}};
            for (const Use& u : uses) {
                if (fx + KeyHint(nullptr, fx, fy, em, u.keys, u.what) > bx) break;
                fx += KeyHint(d, fx, fy, em, u.keys, u.what);
            }
        }
        // the description: the pointed-at or chosen setting's
        const float hy = body_bottom + 0.3f * em;
        d->AddLine(ImVec2(p0.x + pad, hy), ImVec2(p1.x - pad, hy), IM_COL32(255, 255, 255, 18));
        ImGui::SetCursorScreenPos(ImVec2(p0.x + pad, hy + 0.65f * em));
        ImGui::PushTextWrapPos(pw - pad);
        ImGui::PushStyleColor(ImGuiCol_Text, Rgba(181, 169, 165, 1.0f));
        ImGui::TextUnformatted(g_hint.empty() ? "Point at a setting to see what it does." : g_hint.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        want_tab = -1;

        // B closes the menu once nothing inside it (an open list, an item being edited) takes it
        bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !popup && !popup_before &&
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !ImGui::IsAnyItemActive()) {
            open = false;
            LOGR("settings menu: B on a controller closes it");
        }
        popup_before = popup;
    }
    ImGui::End();
    if (!open) {
        g_menu = false;
        LOGR("settings menu closed");
    }
}

}  // namespace

void Rows(bool on) {
    if (on == g_rows) return;
    if (!on) {
        ImGui::EndTable();
        g_rows = false;
        return;
    }
    char id[16];
    std::snprintf(id, sizeof(id), "##rows%d", g_rows_id++);
    // as wide on a page without a scrollbar as on one with it, so the controls line up from page to page
    float w = ImGui::GetContentRegionAvail().x;
    if (!ImGui::GetCurrentWindow()->ScrollbarY) w -= ImGui::GetStyle().ScrollbarSize;
    g_rows = ImGui::BeginTable(id, 2, ImGuiTableFlags_None, ImVec2(std::max(w, 1.0f), 0));
    if (g_rows) {
        ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##control", ImGuiTableColumnFlags_WidthFixed, 13.0f * ImGui::GetFontSize());
    }
}

bool Toggle(const char* id, bool& value) {
    float h = ImGui::GetFrameHeight() * 0.8f, w = h * 1.8f;
    ImVec2 at = ImGui::GetCursorScreenPos();
    at.x += std::max(0.0f, (ImGui::GetContentRegionAvail().x - w) * 0.5f);  // in the middle of the control column
    at.y += (ImGui::GetFrameHeight() - h) * 0.5f;
    ImGui::SetCursorScreenPos(at);
    bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h));
    FocusIfFirst();
    if (pressed) value = !value;
    ImGuiID iid = ImGui::GetItemID();
    ImRect bb(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    ImGui::RenderNavHighlight(bb, iid);
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* d = ImGui::GetWindowDrawList();
    ImU32 track = value ? ImGui::GetColorU32(ImGuiCol_SliderGrab)
                        : ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
    d->AddRectFilled(bb.Min, bb.Max, track, h * 0.5f);
    float r = h * 0.5f - std::max(2.0f, h * 0.12f);
    ImVec2 knob(value ? bb.Max.x - h * 0.5f : bb.Min.x + h * 0.5f, bb.Min.y + h * 0.5f);
    d->AddCircleFilled(knob, r, ImGui::GetColorU32(value ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    return pressed;
}

// a thin red track with a white handle, its value right of it; dragged with the mouse, stepped with left and right
bool Slider(const char* id, uint32_t& value, int lo, int hi, const char* format) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float em = ImGui::GetFontSize(), h = ImGui::GetFrameHeight(), text_w = 4.0f * em;
    const float w = std::max(ImGui::GetContentRegionAvail().x - text_w - st.ItemInnerSpacing.x, 1.0f);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(w, h));
    FocusIfFirst();
    const ImGuiID iid = ImGui::GetItemID();
    int v = std::clamp(int(value), lo, hi);
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left) && hi > lo) {
        float f = std::clamp((ImGui::GetIO().MousePos.x - a.x) / w, 0.0f, 1.0f);
        v = lo + int(std::lround(f * float(hi - lo)));
    }
    if (ImGui::IsItemFocused()) {  // left and right step it, and do not move to another setting
        for (ImGuiKey k : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow})
            ImGui::SetKeyOwner(k, iid);
        int dir = (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow) ? 1 : 0) -
                  (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ? 1 : 0);
        if (dir) {  // a round step, about a thirtieth of the range
            float raw = float(hi - lo) / 30.0f;
            int step = raw < 1.5f ? 1 : raw < 3.5f ? 2 : raw < 7.5f ? 5 : raw < 15.0f ? 10 : 20;
            v = std::clamp(lo + int(std::lround(float(v + dir * step - lo) / float(step))) * step, lo, hi);
            if (std::getenv("XBE_MENU_KEYS")) LOGR("settings menu test: slider to %d", v);
        }
    }
    const bool changed = uint32_t(v) != value;
    value = uint32_t(v);
    g_slider_hovered = ImGui::IsItemHovered();
    ImDrawList* d = ImGui::GetWindowDrawList();
    const Look& L = CurrentLook();
    const float cy = a.y + h * 0.5f, t = std::max(1.5f, 0.13f * em), f = hi > lo ? float(v - lo) / float(hi - lo) : 0.0f;
    d->AddRectFilled(ImVec2(a.x, cy - t), ImVec2(a.x + w, cy + t), IM_COL32(255, 255, 255, 31), t);
    if (f > 0) d->AddRectFilled(ImVec2(a.x, cy - t), ImVec2(a.x + w * f, cy + t), ImGui::GetColorU32(L.accent), t);
    const float hx = a.x + w * f, hw = std::max(1.0f, 0.09f * em);
    d->AddRectFilled(ImVec2(hx - hw, cy - 0.4f * em), ImVec2(hx + hw, cy + 0.4f * em), IM_COL32_WHITE, hw);
    ImGui::RenderNavHighlight(ImRect(a, ImVec2(a.x + w, a.y + h)), iid);
    char text[32];
    std::snprintf(text, sizeof(text), format, v);
    ImGui::SameLine(0, st.ItemInnerSpacing.x);
    ImGui::AlignTextToFramePadding();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, text_w - ImGui::CalcTextSize(text).x));
    ImGui::PushStyleColor(ImGuiCol_Text, Rgba(207, 198, 194, 1.0f));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    return changed;
}

void Row(const char* label) {
    Rows(true);
    // mechassault-recomp patch: no table when the window has no room this frame (minimized: a changed display mode
    // steps aside when the game loses the focus), and a row then crashed in TableNextRow
    if (!g_rows) return;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    g_row_top = ImGui::GetCursorScreenPos().y;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
}

void Hint(const char* text) {
    // the control under the mouse or selected with a pad or keys (IsItemHovered follows the selection while they
    // drive), or with the mouse anywhere along its row
    bool row = false;
    if (g_rows && MouseMode() && ImGui::IsWindowHovered()) {
        float y = ImGui::GetIO().MousePos.y;
        row = y >= g_row_top && y < ImGui::GetItemRectMax().y + ImGui::GetStyle().ItemSpacing.y;
    }
    if (row || ImGui::IsItemHovered() || g_slider_hovered) {
        g_hint = text;
        if (g_rows) {  // the row's bar (Menu)
            float pad = ImGui::GetStyle().CellPadding.y;
            g_sel_row_next = ImVec2(g_row_top - pad, ImGui::GetItemRectMax().y + pad);
        }
    }
    g_slider_hovered = false;
}

void Heading(const char* text) {
    Rows(true);
    if (!g_rows) return;  // mechassault-recomp patch: as Row
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
    ImGui::TextDisabled("%s", text);
    ImGui::TableNextColumn();
}

void MenuRow(const char* label) { Row(label); }
void MenuHint(const char* text) { Hint(text); }
// the game's rows for a page (GameInfo::menu is called on every page): true on that page, its rows open
bool MenuPage(const char* name) {
    const char* page = kPageNames[g_tab];
    // mechassault-recomp patch (Original switch): "Top <page>" only at the page's top (Page), the others never there
    const bool top = std::strncmp(name, "Top ", 4) == 0;
    if (top != g_page_top) return false;
    if (top) {
        // mechassault-recomp patch (7-page menu, j 2026-12-27): the game's top rows still name the old pages
        // (src/game/original.cpp): Original mode's switch ("Top Display") is on GAME now, and the old pages' notes go
        // to the pages their rows moved to
        static const std::pair<const char*, int> kTop[] = {{"Top Display", kGamePage}, {"Top Graphics", kGraphics},
                                                           {"Top Textures", kExtras},  {"Top Cheats", kExtras},
                                                           {"Top Controls", kControls}, {"Top Camera", kCamera}};
        for (auto [old, at] : kTop)
            if (_stricmp(name, old) == 0) {
                if (at != g_tab) return false;
                Rows(true);
                return true;
            }
        name += 4;
    }
    bool on = _stricmp(name, page) == 0 || (g_tab == kGamePage && _stricmp(name, "Gameplay") == 0);
    if (on) Rows(true);
    return on;
}
void EndMenuPage() {}
void SetPadNames(const char* a, const char* b, const char* previous, const char* next) {
    g_pad_names[0] = a, g_pad_names[1] = b, g_pad_names[2] = previous, g_pad_names[3] = next;
}
bool Pick(const char* id, int& index, const char* const* names, int count) {
    std::vector<std::pair<std::string, int>> items;
    for (int i = 0; i < count; i++) items.push_back({names[i], i});
    return Choice<int>(id, index, items);
}

// mechassault-recomp patch: a button filling the control column, its label in the middle (dimmed when off: it then
// does nothing)
bool Button(const char* id, const char* label, bool enabled) {
    const float em = ImGui::GetFontSize(), h = ImGui::GetFrameHeight();
    const float w = std::max(ImGui::GetContentRegionAvail().x, 4.0f * h);
    const ImVec2 a = ImGui::GetCursorScreenPos(), z(a.x + w, a.y + h);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h)) && enabled;
    FocusIfFirst();
    const bool hovered = ImGui::IsItemHovered() && enabled;
    ImDrawList* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(a, z, IM_COL32(255, 255, 255, hovered ? 26 : 15), 0.2f * em);
    if (enabled) d->AddRect(a, z, ImGui::GetColorU32(ImVec4(CurrentLook().accent.x, CurrentLook().accent.y,
                                                             CurrentLook().accent.z, hovered ? 0.8f : 0.45f)),
                            0.2f * em, 0, std::max(1.0f, 0.06f * em));
    ImGui::RenderNavHighlight(ImRect(a, z), ImGui::GetItemID());
    const ImVec2 ts = ImGui::CalcTextSize(label);
    d->PushClipRect(a, z, true);
    d->AddText(ImVec2(std::max(a.x + (w - ts.x) * 0.5f, a.x + 0.4f * em), a.y + (h - ts.y) * 0.5f),
               ImGui::GetColorU32(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled), label);
    d->PopClipRect();
    return pressed;
}

// mechassault-recomp patch: a muted line under the row before it, wrapped in the name column
void Note(const char* text) {
    Rows(true);
    if (!g_rows) return;  // as Row
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, Rgba(181, 169, 165, 1.0f));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::TableNextColumn();
}

bool MenuOpen() { return g_menu.load(std::memory_order_relaxed); }
void ToggleMenu() {
    g_menu = !g_menu;
    LOGR("settings menu %s", g_menu ? "opened" : "closed");
}

// the build, small and faint in the bottom right corner of the title screen alone (j 2026-11-26), known by its logo
// (gpu::wide::g_title_shown)
void BuildTag() {
#ifdef MECHASSAULT_BUILD_INFO
    if (!gpu::wide::g_title_shown.load() || g_menu) return;
    ImGuiIO& io = ImGui::GetIO();
    std::string tag = update::Version().empty() ? "v" MECHASSAULT_VERSION "  " MECHASSAULT_COMMIT : update::Version();
    const char* text = tag.c_str();
    float size = ImGui::GetFontSize() * 0.9f;
    ImVec2 t = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, text);
    float pad = size * 0.8f;
    ImGui::GetForegroundDrawList()->AddText(ImGui::GetFont(), size,
                                            ImVec2(io.DisplaySize.x - t.x - pad, io.DisplaySize.y - t.y - pad),
                                            IM_COL32(200, 196, 192, 90), text);
#endif
}

void LoadMenuFont() {
    ImGuiIO& io = ImGui::GetIO();
    std::string path;
#ifdef _WIN32
    char dir[MAX_PATH];
    UINT n = GetWindowsDirectoryA(dir, MAX_PATH);
    if (n && n < MAX_PATH) {
        path = std::string(dir) + "\\Fonts\\bahnschrift.ttf";  // as design A was drawn
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) path = std::string(dir) + "\\Fonts\\segoeui.ttf";
    }
#else
    // mechassault-recomp patch (from Breakdown, native Linux build): a sans serif the system has (the release may ship
    // its own resources/menu.ttf)
    for (const char* f : {"resources/menu.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                          "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                          "/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                          "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"}) {
        std::filesystem::path p = f[0] == '/' ? std::filesystem::path(f) : PackageDir() / f;  // mechassault-recomp patch: PackageDir
        std::error_code ec;
        if (std::filesystem::is_regular_file(p, ec)) {
            path = p.string();
            break;
        }
    }
#endif
    if (const char* f = std::getenv("MA_MENU_FONT")) path = f;  // another font
    if (path.empty() || GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    static const ImWchar kRanges[] = {0x0020, 0x00FF, 0x2013, 0x2014, 0x2018, 0x201D, 0x2026, 0x2026, 0x2039, 0x203A, 0};
    g_font_loaded = io.Fonts->AddFontFromFileTTF(path.c_str(), kFontLoadPx, &cfg, kRanges) != nullptr;
    if (!g_font_loaded) io.Fonts->AddFontDefault();
}

void DrawOverlay() {
    ImGuiIO& io = ImGui::GetIO();
    input::MenuPad pad = input::ReadMenuPad();
    if (pad.toggle) ToggleMenu();
    // which controller buttons reach the open menu (B closes it, LB and RB change the page)
    static uint32_t logged_buttons = 0;
    if (g_menu && pad.buttons != logged_buttons) LOGR("settings menu: controller buttons %03X", pad.buttons);
    logged_buttons = g_menu ? pad.buttons : 0;
    pad.buttons |= TestMenuButtons();
    FeedControllers(pad);
    // readable from 720p to 4K: the font at kFontPx on a 720-line display, the menu's sizes with it
    float scale = std::clamp(io.DisplaySize.y / 720.0f, 1.0f, 3.0f);
    io.FontGlobalScale = g_font_loaded ? scale * kFontPx / kFontLoadPx : scale;
    static float styled = 0;
    if (styled != scale) {
        Style(g_font_loaded ? scale * kFontPx / 13.0f : scale);
        styled = scale;
    }
    io.MouseDrawCursor = false;
    if (uint32_t o = Get().perf_overlay) FpsCounter(o >= 2);
    BuildTag();
    // mechassault-recomp patch: Online Play's Direct Connection warning opens the menu on its page once; closed without
    // an answer, it is not now (xdk/online.h)
    static int warned = 0;
    if (const int ask = online::Asking()) {
        if (ask != warned) {
            warned = ask;
            if (!g_menu) ToggleMenu();
            g_tab = kGamePage;
            g_focus_first = 1;
        } else if (!g_menu) {
            online::NotNow();
        }
    }
    if (g_menu) Menu();
    else g_menu_drawn = false;
    RevertPrompt();  // also with the menu closed
    DrawBugToast();  // an F8 mark was saved
}

}  // namespace app
