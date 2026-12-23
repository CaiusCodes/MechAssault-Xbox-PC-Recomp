#pragma once
#include <chrono>  // breakdown-recomp patch: BlankWaitTimer
#include <cstdint>
#include <mutex>

#include "gpu/shapes.h"
#include "gpu/state.h"

namespace d3d {

gpu::State& State();
std::recursive_mutex& Lock();
// mechassault-recomp patch: draws between these are a 3D model in a menu panel (src/game/mech_preview.cpp): clears
// keep the colour, viewports are narrowed for a wide screen, and the menus' viewport is restored at the end; the
// lights given (directional, world space: the colour and the way the light travels) and the ambient colour light it
struct PanelLight {
    float diffuse[3];
    float direction[3];
};
void BeginPanelScene(const PanelLight* lights = nullptr, int count = 0, uint32_t ambient = 0);
void EndPanelScene();
// mechassault-recomp patch: a triangle list of the game layer's own into the title's bound colour target, in order with
// the title's draws (gpu/shapes.h); the title's thread
void DrawShapes(const gpu::ShapeVertex* v, uint32_t count, const gpu::ShapeBox& box);
// breakdown-recomp patch: vertical blanks whose title callback has run, and a wait for the next one (false on the
// timeout, or when no blank thread runs)
uint64_t BlanksDone();
bool WaitBlankDone(uint64_t seen, uint32_t timeout_ms);
// breakdown-recomp patch: the time a thread waits for a vertical blank (BlockUntilVerticalBlank, WaitBlankDone, a
// title's own pacing), kept apart from its work in the title frame log; one on the stack covers its scope
uint64_t& ThreadBlankWaitNs();
struct BlankWaitTimer {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~BlankWaitTimer() {
        ThreadBlankWaitNs() += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    }
};

}  // namespace d3d
