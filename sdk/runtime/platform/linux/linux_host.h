// breakdown-recomp patch (native Linux build): what the Linux host (main_linux.cpp, linux_host.cpp) gives the rest of
// the runtime beyond app.h
#pragma once
#include <SDL3/SDL.h>

#include <cstdint>

#include <string>
#include <vector>

#include "app/app.h"

namespace gameimport {
struct Profile;
}

namespace app {
const std::vector<std::string>& Args();  // the command line after the program name
}  // namespace app

namespace linuxhost {

double RefreshRate();                 // the game window's display, Hz; 0 when unknown
void SetWindowIcon(SDL_Window* w);    // the game's icon (res/breakdown.png beside the exe, when there)
void WindowEvent(const SDL_Event& e); // window events the host keeps track of (focus, size, mouse)
// first start of a portable release: the player's copy imported (a folder or a disc image) without the Windows setup
// window; false when it is not done
bool RunSetup(const gameimport::Profile& profile, app::GameFiles& game);
// the desktop's size on the display the window is on (or the primary one)
app::Mode DesktopMode();

// relative mouse motion passed to the game's window hook as WM_INPUT's lparam (mouse_look.cpp)
inline intptr_t MotionParam(int dx, int dy) { return intptr_t((uint64_t(uint32_t(dx)) << 32) | uint32_t(dy)); }
inline void MotionOf(intptr_t lp, int& dx, int& dy) {
    dx = int32_t(uint64_t(lp) >> 32);
    dy = int32_t(uint32_t(uint64_t(lp)));
}

}  // namespace linuxhost
