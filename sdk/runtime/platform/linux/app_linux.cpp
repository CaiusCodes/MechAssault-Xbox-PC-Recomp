// mechassault-recomp patch (native Linux build, after breakdown-recomp's): the app pieces whose Windows versions are left
// out (report.cpp) in the shape the rest of the runtime calls them. Updates are update_linux.cpp's.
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

}  // namespace app
