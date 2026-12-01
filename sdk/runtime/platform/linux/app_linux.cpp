// breakdown-recomp patch (native Linux build): the app pieces whose Windows versions are left out (update.cpp,
// report.cpp, game_code.cpp) in the shape the rest of the runtime calls them
#include <SDL3/SDL.h>

#include <mutex>
#include <string>

#include "app/app.h"
#include "app/update.h"
#include "core/log.h"
#include <windows.h>  // win32compat::Utf8

namespace app {

std::string Utf8(const std::wstring& w) { return win32compat::Utf8(w.c_str()); }

// ---- updates: the release page in the browser (installing in place is the Windows release's) ----
namespace {
std::mutex g_update_lock;
UpdateState g_update;
}  // namespace

void OpenUpdatePage() {
    if (!kGame.update_repo || !*kGame.update_repo) return;
    std::string page = std::string("https://github.com/") + kGame.update_repo + "/releases/latest";
    LOGR("update: opening %s", page.c_str());
    if (!SDL_OpenURL(page.c_str())) LOGR("update: no browser opened (%s)", SDL_GetError());
}
void CheckForUpdates() {
    {
        std::lock_guard lock(g_update_lock);
        g_update.stage = UpdateStage::UpToDate;
        g_update.message = "See the release page";
    }
    OpenUpdatePage();
}
void InstallUpdate() { OpenUpdatePage(); }
UpdateState Update() {
    std::lock_guard lock(g_update_lock);
    return g_update;
}
bool CanInstallUpdates() { return false; }

// ---- the game code: linked into this executable in a development build ----
bool PrepareGameCode(const GameFiles&) { return true; }

}  // namespace app
