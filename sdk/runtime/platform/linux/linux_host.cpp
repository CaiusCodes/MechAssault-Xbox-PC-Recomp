// breakdown-recomp patch (native Linux build): display queries, the window icon, window events, and the pieces of the
// Windows app layer that have no Linux counterpart yet
#include "platform/linux/linux_host.h"

#include <cstdio>
#include <mutex>

#include "app/app.h"
#include "core/game_import.h"
#include "core/log.h"

namespace linuxhost {

namespace {
SDL_DisplayID WindowDisplay() {
    SDL_Window* w = static_cast<SDL_Window*>(app::Window());
    SDL_DisplayID d = w ? SDL_GetDisplayForWindow(w) : 0;
    return d ? d : SDL_GetPrimaryDisplay();
}
}  // namespace

double RefreshRate() {
    // read again once a second at most (a move to another display)
    static std::mutex m;
    static uint64_t next = 0;
    static double rate = 0;
    std::lock_guard lock(m);
    uint64_t now = SDL_GetTicks();
    if (now >= next) {
        next = now + 1000;
        const SDL_DisplayMode* mode = SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetCurrentDisplayMode(WindowDisplay()) : nullptr;
        rate = mode && mode->refresh_rate > 1 ? double(mode->refresh_rate) : 0;
    }
    return rate;
}

app::Mode DesktopMode() {
    const SDL_DisplayMode* mode = SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetDesktopDisplayMode(WindowDisplay()) : nullptr;
    if (mode && mode->w > 0 && mode->h > 0) {
        // the mode in pixels (a scaled desktop reports points)
        float density = mode->pixel_density > 0 ? mode->pixel_density : 1.0f;
        return {uint32_t(mode->w * density + 0.5f), uint32_t(mode->h * density + 0.5f)};
    }
    return {1280, 800};
}

void SetWindowIcon(SDL_Window* w) {
    std::filesystem::path png = app::ExeDir() / "resources" / "breakdown.png";
    if (SDL_Surface* s = SDL_LoadPNG(png.string().c_str())) {
        SDL_SetWindowIcon(w, s);
        SDL_DestroySurface(s);
    }
}

void WindowEvent(const SDL_Event&) {}

bool RunSetup(const gameimport::Profile&, app::GameFiles&) {
    LOGE("setup: the game is not imported yet (resources/game)");
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Breakdown",
                             "Your copy of Breakdown is not imported yet. Run ./Breakdown.sh --import <folder or .iso>.",
                             nullptr);
    return false;
}

}  // namespace linuxhost
