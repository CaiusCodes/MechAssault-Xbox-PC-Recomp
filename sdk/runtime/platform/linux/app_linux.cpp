// mechassault-recomp patch (native Linux build, after breakdown-recomp's): the app pieces whose Windows versions are left
// out (update.cpp, report.cpp) in the shape the rest of the runtime calls them. Updates: the check is the release page
// in the browser; installing in place is the Windows release's.
#include <SDL3/SDL.h>

#include <mutex>
#include <string>

#include "app/app.h"
#include "app/update.h"
#include "core/log.h"

namespace app {

int ReportCommand() {
    LOGR("report: --save-report is the Windows build's; on Linux send the logs folder");
    return 1;
}

namespace update {
namespace {
std::mutex g_lock;
Status g_status;
}  // namespace

const std::string& Version() {
    static const std::string v = kGame.version ? kGame.version : "";
    return v;
}
bool DevelopmentLayout() { return !Paths().portable; }
bool CanInstall() { return false; }
void OpenPage() {
    if (!kGame.update_repo || !*kGame.update_repo) return;
    std::string page = std::string("https://github.com/") + kGame.update_repo + "/releases/latest";
    LOGR("update: opening %s", page.c_str());
    if (!SDL_OpenURL(page.c_str())) LOGR("update: no browser opened (%s)", SDL_GetError());
}
// no check of its own: the release page shows the newest version
void Check() {
    if (ByLauncher()) {  // mechassault-recomp patch: RecompLauncher installs the releases
        LOGR("update: %s, no check", kByLauncherText);
        return;
    }
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_status.state = State::UpToDate;
        g_status.error.clear();
    }
    OpenPage();
}
void Install() {
    if (!ByLauncher()) OpenPage();
}
Status Current() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_status;
}
void Cleanup() {}
int CommandLine(bool) {
    LOGR("update: --check-updates is the Windows build's");
    return 1;
}

}  // namespace update
}  // namespace app
