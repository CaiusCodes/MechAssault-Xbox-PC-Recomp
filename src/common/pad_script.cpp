// mechassault-recomp: scripted pad 1 for unattended Windows test runs (the Linux harness has its own). XBE_PAD_SCRIPT
// names a text file of lines "<seconds> <control> [hold ms, default 150] [value]", seconds from the first poll;
// controls: a b x y black white lt rt start back l3 r3 up down left right, lx ly rx ry (value -32768..32767, held
// for the hold time); "dump" logs every guest thread's stack and starts an F3 frame capture (XBE_CAPTURE_DIR).
// "peek" logs the XBE_PEEK values only; "addf <chain> <amount>" / "logf <chain>" change / log a float through a pointer
// chain ("387C8C>10>26C"), "logd <chain>" logs a double; "memdump <tag> [1]" writes the image's data (1: all committed memory) for
// scripts/memdiff.py.
// "menu" opens or closes the F1 settings menu; "set <key> <value>" changes a video setting live as the F1 menu would
// (render_scale, aspect_ratio, anti_aliasing, upscaler, fsr_sharpness, brightness, fps_cap, vsync, width, height,
// display_mode 0 fullscreen 1 borderless 2 windowed). "mouse <dx> <dy>" is one raw mouse report of those counts (the
// spike guard sees it as a real one). "plug 054C:0CE6" makes up a controller with those USB ids (input::SimulatePad),
// "unplug" takes it away; with "0 keys" in it a script stands for the keyboard rather than a controller while none is
// plugged in, and "kbd" counts as a key pressed, for the button prompts; "restart" is the Restart mission key.
// '#' starts a comment. Merged into whatever the keyboard and controllers give.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/prompts.h"
#include "gpu/shaders.h"  // g_smooth_magnified
#include "kernel/kernel.h"
#include "kernel/memory.h"

#include "app/app.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace app {
void ToggleMenu();  // app/overlay.cpp
}

namespace mechassault {

extern uint32_t g_fov_percent;  // src/game/widescreen.cpp
extern uint32_t g_hud_style;  // src/game/hud_remaster.cpp
void SetOriginal(bool on);    // src/game/original.cpp
void MouseReport(int dx, int dy);  // src/common/mouse_aim.cpp
void OnChar(uint32_t c);           // src/common/keyboard_pad.cpp: a typed character
bool InPlay();                     // src/game/campaign.cpp
void AskRestart();
void NoteKeyboardUse();            // src/common/keyboard_pad.cpp

namespace {

struct Step {
    double at, until;
    std::string control;
    int value;
    std::string key;  // "set": the setting
    int port = 0;     // a control written "2:a" goes to controller port 2 (index 1)
    float add = 0;    // "addf": the amount
};

// "387C8C>10>26C": 0x387C8C, then for each '>' the pointer there plus that offset; 0 when a pointer is null
uint32_t Chain(const std::string& text) {
    uint32_t at = uint32_t(std::strtoul(text.c_str(), nullptr, 16));
    for (size_t p = text.find('>'); p != std::string::npos && at; p = text.find('>', p + 1)) {
        uint32_t ptr = kernel::R32(at);
        at = ptr ? ptr + uint32_t(std::strtoul(text.c_str() + p + 1, nullptr, 16)) : 0;
    }
    return at;
}

std::vector<Step> Load() {
    std::vector<Step> steps;
    const char* path = std::getenv("XBE_PAD_SCRIPT");
    // a copy that relaunched itself plays XBE_PAD_SCRIPT_RELAUNCHED instead, when that is set: the developers' tests of
    // what follows a relaunch, such as a match's end (2026-12-11); Linux too
    if (app::Relaunched())
        if (const char* again = std::getenv("XBE_PAD_SCRIPT_RELAUNCHED")) path = again;
    if (!path || !*path) return steps;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream s(line);
        Step st{};
        double hold = 150;
        if (!(s >> st.at >> st.control)) continue;
        if (st.control == "addf" || st.control == "logf" || st.control == "logd") {
            s >> st.key >> st.add;
            st.until = st.at;
            steps.push_back(st);
            continue;
        }
        if (st.control == "mouse") {
            s >> st.value >> st.add;
            st.until = st.at;
            steps.push_back(st);
            continue;
        }
        if (st.control == "set" || st.control == "memdump") {
            s >> st.key >> st.value;
            st.until = st.at;
            steps.push_back(st);
            continue;
        }
        if (st.control == "plug" || st.control == "unplug" || st.control == "keys" || st.control == "kbd" ||
            st.control == "restart") {
            s >> st.key;
            st.until = st.at;
            steps.push_back(st);
            continue;
        }
        s >> hold >> st.value;
        if (st.control.rfind("2:", 0) == 0) {
            st.port = 1;
            st.control.erase(0, 2);
        }
        st.until = st.at + hold / 1000.0;
        steps.push_back(st);
    }
    LOGR("pad script: %zu steps from %s", steps.size(), path);
    return steps;
}

// XBE_PAD_LIVE (developers' tests, 2026-12-15): a file the test harness (scripts/online_harness.py) appends lines to
// while the game runs: "<control> [hold ms] [value]" presses that control at once, as a script step would; "char <n>"
// is one typed character (WM_CHAR n, as the window would pass it: keyboard_pad.cpp). Read a few times a second.
// A control written "2:a" goes to controller port 2, which shows as connected from the first such line on.
struct LivePress {
    std::chrono::steady_clock::time_point until;
    std::string control;
    int value = 0;
    int port = 0;
};
void LivePad(int port, input::Pad& pad) {
    static const char* const path = std::getenv("XBE_PAD_LIVE");
    if (!path || !*path) return;
    static bool second = false;  // a "2:" line was seen
    if (port == 1) {
        if (!second) return;
    } else if (port != 0) {
        return;
    }
    pad.connected = true;
    static int playing = -1;  // the harness waits on these: a match (or mission) under way, or a menu or pause menu
    if (const int now_playing = InPlay() ? 1 : 0; port == 0 && now_playing != playing) {
        playing = now_playing;
        LOGI("menulog: %s", playing ? "in play" : "not in play");
    }
    using clock = std::chrono::steady_clock;
    static std::vector<LivePress> held;
    static std::streamoff done = 0;
    static clock::time_point read_at{};
    static std::string partial;
    const auto now = clock::now();
    if (port == 0 && now - read_at > std::chrono::milliseconds(50)) {
        read_at = now;
        std::ifstream f(path, std::ios::binary);
        if (f) {
            f.seekg(0, std::ios::end);
            const std::streamoff size = f.tellg();
            if (size < done) done = 0;  // started over
            if (size > done) {
                f.seekg(done);
                std::string chunk(size_t(size - done), '\0');
                f.read(chunk.data(), std::streamsize(chunk.size()));
                done = size;
                partial += chunk;
                for (size_t nl; (nl = partial.find('\n')) != std::string::npos;) {
                    std::string line = partial.substr(0, nl);
                    partial.erase(0, nl + 1);
                    std::istringstream in(line);
                    LivePress p;
                    double hold = 150;
                    if (!(in >> p.control)) continue;
                    if (p.control == "char") {
                        int c = 0;
                        in >> c;
                        if (c > 0) OnChar(uint32_t(c));
                        continue;
                    }
                    if (p.control.rfind("2:", 0) == 0) {
                        p.control.erase(0, 2);
                        p.port = 1;
                        second = true;
                    }
                    in >> hold >> p.value;
                    p.until = now + std::chrono::milliseconds(int64_t(std::clamp(hold, 10.0, 60000.0)));
                    held.push_back(p);
                }
            }
        }
    }
    static const char* kButtons[] = {"up", "down", "left", "right", "start", "back", "l3", "r3"};
    static const char* kAnalog[] = {"a", "b", "x", "y", "black", "white", "lt", "rt"};
    held.erase(std::remove_if(held.begin(), held.end(), [&](const LivePress& p) { return now >= p.until; }), held.end());
    for (const LivePress& p : held) {
        if (p.port != port) continue;
        for (int b = 0; b < 8; b++) {
            if (p.control == kButtons[b]) pad.buttons |= uint16_t(1u << b);
            if (p.control == kAnalog[b]) pad.analog[b] = 0xFF;
        }
        const int16_t v = int16_t(p.value);
        if (p.control == "lx") pad.lx = v;
        if (p.control == "ly") pad.ly = v;
        if (p.control == "rx") pad.rx = v;
        if (p.control == "ry") pad.ry = v;
    }
}

}  // namespace

void ScriptPad(int port, input::Pad& pad) {
    LivePad(port, pad);
    static const std::vector<Step> steps = Load();
    static const bool second = [] {
        for (const Step& st : steps)
            if (st.port == 1) return true;
        return false;
    }();
    if (steps.empty() || port > 1 || (port == 1 && !second)) return;
    using clock = std::chrono::steady_clock;
    static const clock::time_point start = clock::now();
    double now = std::chrono::duration<double>(clock::now() - start).count();
    static const char* kButtons[] = {"up", "down", "left", "right", "start", "back", "l3", "r3"};
    static const char* kAnalog[] = {"a", "b", "x", "y", "black", "white", "lt", "rt"};
    static const bool keys = std::any_of(steps.begin(), steps.end(), [](const Step& s) { return s.control == "keys"; });
    if (!keys) pad.connected = true;
    static size_t dumped = 0;
    for (size_t i = 0; i < steps.size(); i++) {
        const Step& st = steps[i];
        if (st.port != port) continue;
        if (st.control == "mouse" && now >= st.at && i >= dumped) {
            dumped = i + 1;
            MouseReport(st.value, int(st.add));
        }
        if ((st.control == "plug" || st.control == "unplug" || st.control == "kbd" || st.control == "restart") &&
            now >= st.at && i >= dumped) {
            dumped = i + 1;
            unsigned vendor = 0, product = 0;
            if (st.control == "plug") std::sscanf(st.key.c_str(), "%x:%x", &vendor, &product);
            if (st.control == "restart") AskRestart();
            else if (st.control == "kbd") NoteKeyboardUse();
            else input::SimulatePad(uint16_t(vendor), uint16_t(product));
        }
        // "prompts": the last frame's button prompt rectangles, in the window's client pixels
        if (st.control == "prompts" && now >= st.at && i >= dumped) {
            dumped = i + 1;
            gpu::PromptFrame f = gpu::Prompts();
            for (const gpu::PromptRect& r : f.rects)
                LOGR("prompt %016llX at %.0f,%.0f to %.0f,%.0f", (unsigned long long)r.key, f.x + r.x0 * f.w,
                     f.y + r.y0 * f.h, f.x + r.x1 * f.w, f.y + r.y1 * f.h);
        }
        if ((st.control == "dump" || st.control == "peek") && now >= st.at && i >= dumped) {
            dumped = i + 1;
            if (st.control == "dump") gpu::g_capture = true;
            // XBE_PEEK="366F1C*+0,366F1C*+4,33DAC0": guest dwords to log; '*' reads the pointer there first
            if (const char* peek = std::getenv("XBE_PEEK")) {
                std::string list = peek;
                for (size_t p = 0; p < list.size();) {
                    size_t e = list.find(',', p);
                    std::string item = list.substr(p, e == std::string::npos ? std::string::npos : e - p);
                    p = e == std::string::npos ? list.size() : e + 1;
                    uint32_t addr = uint32_t(std::strtoul(item.c_str(), nullptr, 16)), off = 0;
                    if (auto plus = item.find('+'); plus != std::string::npos)
                        off = uint32_t(std::strtoul(item.c_str() + plus + 1, nullptr, 16));
                    uint32_t ptr = item.find('*') != std::string::npos ? kernel::R32(addr) : addr;
                    uint32_t at = ptr ? ptr + off : 0;
                    LOGR("peek %s: [%08X] = %08X", item.c_str(), at, at ? kernel::R32(at) : 0);
                }
            }
            for (auto& t : kernel::Threads())
                if (st.control == "dump" && t->ctx) {
                    LOGR("thread %X", t->id);
                    kernel::LogGuestStack(*t->ctx, 32);
                }
        }
        // "addf <chain> <amount>" adds to the float there, "logf <chain>" logs it (chains as Chain reads them)
        if ((st.control == "addf" || st.control == "logf") && now >= st.at && i >= dumped) {
            dumped = i + 1;
            if (uint32_t at = Chain(st.key)) {
                float v;
                uint32_t bits = kernel::R32(at);
                std::memcpy(&v, &bits, 4);
                if (st.control == "addf") {
                    float w = v + st.add;
                    std::memcpy(&bits, &w, 4);
                    kernel::W32(at, bits);
                }
                LOGR("pad script: %s %s [%08X] %.3f%s", st.control.c_str(), st.key.c_str(), at, v,
                     st.control == "addf" ? (" -> " + std::to_string(v + st.add)).c_str() : "");
            } else {
                LOGR("pad script: %s %s: null pointer", st.control.c_str(), st.key.c_str());
            }
        }
        // "logd <chain>" logs the double there (the game's frame step, 0x38D748 in Rev 1, is one)
        if (st.control == "logd" && now >= st.at && i >= dumped) {
            dumped = i + 1;
            if (uint32_t at = Chain(st.key)) {
                uint64_t bits = uint64_t(kernel::R32(at + 4)) << 32 | kernel::R32(at);
                double v;
                std::memcpy(&v, &bits, 8);
                LOGR("pad script: logd %s [%08X] %.6f", st.key.c_str(), at, v);
            }
        }
        // "memdump <tag>": the image's data, 0x2E0000 up to its end, into <XBE_CAPTURE_DIR or captures>\mem_<tag>.bin
        // as (va, size, bytes) blocks, for scripts/memdiff.py and finding the game's variables
        if (st.control == "memdump" && now >= st.at && i >= dumped) {
            dumped = i + 1;
            const char* dir = std::getenv("XBE_CAPTURE_DIR");
            std::string path = std::string(dir ? dir : "captures") + "\\mem_" + st.key + ".bin";
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                // "memdump <tag> 1": every committed page of the 64 MB instead, the heap's objects too
                // "memdump <tag> 2": the contiguous memory window (0x80000000 up), where textures and targets live
                const uint32_t lo = st.value == 2 ? 0x80000000u : st.value == 1 ? 0x10000 : 0x2E0000,
                               hi = st.value == 2 ? 0x84000000u : st.value == 1 ? 0x4000000
                                                     : 0x10000 + kernel::R32(0x1010C);  // the image's end (header)
                for (uint32_t va = lo; va < hi;) {
                    if (st.value && !mem::IsCommitted(va)) {
                        va += 0x1000;
                        continue;
                    }
                    uint32_t end = va;
                    while (end < hi && (!st.value || mem::IsCommitted(end))) end = std::min(hi, end + 0x1000);
                    uint32_t size = end - va;
                    std::fwrite(&va, 4, 1, f);
                    std::fwrite(&size, 4, 1, f);
                    std::fwrite(kernel::g_base + va, 1, size, f);
                    va = end;
                }
                std::fclose(f);
                LOGR("pad script: memory to %s", path.c_str());
            }
        }
        if (st.control == "set" && now >= st.at && i >= dumped) {
            dumped = i + 1;
            app::Settings& g = app::Get();
            uint32_t v = uint32_t(st.value);
            bool display = false;
            if (st.key == "render_scale") g.render_scale = v;
            else if (st.key == "aspect_ratio") g.aspect_ratio = v;
            else if (st.key == "anti_aliasing") g.anti_aliasing = v;
            else if (st.key == "upscaler") g.upscaler = v;
            else if (st.key == "fsr_sharpness") g.fsr_sharpness = v;
            else if (st.key == "sharpening") g.sharpen = v;
            else if (st.key == "texture_detail") g.texture_detail = v;
            else if (st.key == "ai_textures") g.ai_textures = v == 2 || v == 4 ? v : 0;  // AI textures live: 0, 2, 4
            else if (st.key == "brightness") g.brightness = v;
            else if (st.key == "fps_cap") g.fps_cap = v;
            else if (st.key == "vsync") g.vsync = v != 0;
            else if (st.key == "width") g.width = v, display = true;
            else if (st.key == "height") g.height = v, display = true;
            else if (st.key == "display_mode") g.display_mode = app::DisplayMode(v), display = true;
            else if (st.key == "fov_percent") g_fov_percent = v;
            else if (st.key == "smooth_terrain") gpu::g_smooth_magnified = v != 0;  // A/B screenshots
            else if (st.key == "soft_shadows") gpu::g_soft_shadows = v != 0;
            else if (st.key == "shadow_reach") gpu::g_shadow_reach = v != 0;
            else if (st.key == "hud_edges") g.hud_edges = v != 0;
            else if (st.key == "hud_style") g_hud_style = v;  // src/game/hud_remaster.cpp
            else if (st.key == "original") SetOriginal(v != 0);  // F1 > Display > Original mode, as the switch
            else  // any of the game's own settings, by its name in settings.toml
                for (const app::Option& o : app::kGame.options)
                    if (st.key == o.key) {
                        if (o.flag) *o.flag = v != 0;
                        else *o.value = v;
                    }
            LOGR("pad script: set %s %u", st.key.c_str(), v);
            if (display) app::ApplyDisplay();
        }
        if (st.control == "menu" && now >= st.at && i >= dumped) {
            dumped = i + 1;
            app::ToggleMenu();
        }
        if (now < st.at || now >= st.until) continue;
        for (int b = 0; b < 8; b++) {
            if (st.control == kButtons[b]) pad.buttons |= uint16_t(1u << b);
            if (st.control == kAnalog[b]) pad.analog[b] = 0xFF;
        }
        int16_t v = int16_t(st.value);
        if (st.control == "lx") pad.lx = v;
        if (st.control == "ly") pad.ly = v;
        if (st.control == "rx") pad.rx = v;
        if (st.control == "ry") pad.ry = v;
    }
}

}  // namespace mechassault
