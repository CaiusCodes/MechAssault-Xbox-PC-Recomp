// breakdown-recomp patch (native Linux build): the game code built on the player's PC (game_code_linux.cpp) and the
// windows that show the first start's work (setup_linux.cpp)
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

#include "app/app.h"

namespace linuxhost {

enum class GameCodeStage { Translating, Compiling, Linking, Ready };

// written by the build, read by the window
struct GameCodeProgress {
    std::atomic<GameCodeStage> stage{GameCodeStage::Translating};
    std::atomic<uint64_t> bytes_done{0}, bytes_total{0};
    std::atomic<uint32_t> files_done{0}, files_total{0};
    std::atomic<uint32_t> first_wave{1};      // files compiled before the time left is worth showing
    std::atomic<int64_t> compile_start{0};    // steady clock ms
    std::atomic<bool> cancel{false};
};

GameCodeProgress& Progress();
// mechassault-recomp patch (j, 2026-12-20): the build's progress, 0 to 1, moving all the way (game_code_linux.cpp)
float Fraction();
const std::string& Failure();  // what failed, for the player
bool NeedsBuild(const app::GameFiles& game);
bool BuildGameCode(const app::GameFiles& game);  // on the calling thread; true built (or nothing to build)
bool RunBuildWindow(const app::GameFiles& game);  // the build behind a progress window; false failed or closed
[[noreturn]] void Restart();

}  // namespace linuxhost
