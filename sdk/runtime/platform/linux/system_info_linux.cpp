// breakdown-recomp patch (native Linux build): the log's opening lines (app/system_info.cpp on Windows): what the game
// runs on and with which settings
#include <SDL3/SDL.h>

#include <sys/sysinfo.h>
#include <sys/utsname.h>

#include <cstdio>
#include <ctime>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "app/app.h"
#include "app/update.h"
#include "core/log.h"
#include "image_symbols.h"

namespace app {

namespace {

std::string OsVersion() {
    std::string name = "Linux";
    std::ifstream f("/etc/os-release");
    for (std::string l; std::getline(f, l);)
        if (l.rfind("PRETTY_NAME=", 0) == 0) {
            name = l.substr(12);
            if (name.size() >= 2 && name.front() == '"') name = name.substr(1, name.size() - 2);
        }
    utsname u{};
    if (uname(&u) == 0) name += std::string(", kernel ") + u.release;
    if (const char* deck = std::getenv("SteamDeck"); deck && *deck == '1') name += ", Steam Deck";
    if (std::getenv("GAMESCOPE_WAYLAND_DISPLAY")) name += ", gamescope";
    return name;
}

std::string CpuName() {
    std::ifstream f("/proc/cpuinfo");
    for (std::string l; std::getline(f, l);)
        if (l.rfind("model name", 0) == 0) {
            auto colon = l.find(':');
            if (colon != std::string::npos) return l.substr(l.find_first_not_of(' ', colon + 1));
        }
    return "unknown";
}

}  // namespace

std::vector<std::string> SystemSummary() {
    std::vector<std::string> out;
    auto line = [&](const char* fmt, auto... args) {
        char text[512];
        std::snprintf(text, sizeof(text), fmt, args...);
        out.emplace_back(text);
    };
    std::time_t now = std::time(nullptr);
    char date[32] = {};
    std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    line("%ls %ls (%s), %s, native Linux build", kGame.title, kGame.version ? kGame.version : L"(no version)", IMAGE_XBE,
         date);
    line("Path: %s%s", ExeDir().c_str(), Paths().portable ? " (release)" : " (build folder)");
    line("OS: %s", OsVersion().c_str());
    line("CPU: %s (%u threads)", CpuName().c_str(), std::thread::hardware_concurrency());
    struct sysinfo si{};
    if (sysinfo(&si) == 0) line("RAM: %.1f GB", double(si.totalram) * si.mem_unit / 1073741824.0);
    if (SDL_WasInit(SDL_INIT_VIDEO)) {
        line("Video: SDL %s", SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
        Mode desk = Desktop();
        line("Desktop: %ux%u", desk.width, desk.height);
        int n = 0;
        SDL_DisplayID* ids = SDL_GetDisplays(&n);
        SDL_Window* w = static_cast<SDL_Window*>(Window());
        SDL_DisplayID game = w ? SDL_GetDisplayForWindow(w) : 0;
        for (int i = 0; ids && i < n; i++)
            if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(ids[i]))
                line("Display %d: %dx%d at %.0f Hz%s%s", i + 1, m->w, m->h, double(m->refresh_rate),
                     ids[i] == SDL_GetPrimaryDisplay() ? " (primary)" : "", ids[i] == game ? " (game)" : "");
        SDL_free(ids);
    }
    return out;
}

void LogSystem() {
    for (const std::string& l : SystemSummary()) LOGR("%s", l.c_str());
    LogSettings();
}

bool OnWine() { return false; }

}  // namespace app
