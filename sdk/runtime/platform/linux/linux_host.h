// breakdown-recomp patch (native Linux build): what the Linux host (main_linux.cpp, linux_host.cpp) gives the rest of
// the runtime beyond app.h
#pragma once
#include <SDL3/SDL.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>

#include <string>
#include <vector>

#include "app/app.h"

namespace gameimport {
struct Profile;
struct Check;
}

namespace app {
const std::vector<std::string>& Args();  // the command line after the program name
// mechassault-recomp patch: MechAssault has no --test mode (Breakdown's test_mode.cpp); its test runs are set up by
// environment variables (XBE_PAD_SCRIPT, XBE_BACKGROUND, ...). These keep the Linux host's calls in Breakdown's shape.
inline bool Testing() { return false; }
inline void TestStart() {}
inline void TestEnd(const char*) {}
inline std::string TestOption(const char*) { return {}; }
inline std::filesystem::path TestOut() { return Paths().logs; }
// XBE_BACKGROUND=1: a test run on a desktop someone is using (no raise, no focus)
inline bool Background() { return std::getenv("XBE_BACKGROUND") != nullptr; }
// the game's name as plain text (window titles, messages, file names)
inline std::string GameName() {
    std::string s;
    for (const wchar_t* c = kGame.name; c && *c; c++) s += *c < 0x80 ? char(*c) : '?';
    return s;
}
}  // namespace app

namespace linuxhost {

double RefreshRate();                 // the game window's display, Hz; 0 when unknown
void SetWindowIcon(SDL_Window* w);    // the game's icon (resources/<name>.png, lower case, when there)
void WindowEvent(const SDL_Event& e); // window events the host keeps track of (focus, size, mouse)
// first start of a portable release: the player's copy imported (a folder or a disc image) without the Windows setup
// window; false when it is not done
bool RunSetup(const gameimport::Profile& profile, app::GameFiles& game);
// mechassault-recomp patch: why a copy of a release this build does not run is turned down (GameInfo::release_note,
// the original 2002 release), in plain words; empty for any other copy
std::string ReleaseNote(const gameimport::Check& check);
// the desktop's size on the display the window is on (or the primary one)
app::Mode DesktopMode();

// relative mouse motion passed to the game's window hook as WM_INPUT's lparam (mouse_look.cpp)
inline intptr_t MotionParam(int dx, int dy) { return intptr_t((uint64_t(uint32_t(dx)) << 32) | uint32_t(dy)); }
inline void MotionOf(intptr_t lp, int& dx, int& dy) {
    dx = int32_t(uint64_t(lp) >> 32);
    dy = int32_t(uint32_t(uint64_t(lp)));
}

}  // namespace linuxhost
