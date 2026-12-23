// mechassault-recomp patch: flat coloured triangles the game layer draws into the title's own picture, in order with the
// title's draws (src/game/hud_remaster.cpp, the Remastered HUD): what the title draws later (a fade, a popup) covers
// them, and they are upscaled, smoothed and captured with the rest of the picture.
#pragma once
#include <atomic>
#include <cstdint>

namespace gpu {

struct ShapeVertex {
    float x, y;     // the title's 640 x 480 picture, before the widescreen squeeze (gpu/widescreen.h)
    uint32_t rgba;  // red in the low byte, alpha in the high one, blended over what is there
};

// where a group of triangles sits, for the widescreen layout (d3d12.cpp HudShift): the piece of the original HUD it
// stands for, in the title's picture, and whether two players' halves sit side by side
struct ShapeBox {
    float x0, y0, x1, y1;
    uint32_t split;
};

// how many pixels of the shown picture one unit of the title's picture is across, for one pixel wide soft edges
inline std::atomic<float> g_shape_pixels{1.0f};

}  // namespace gpu
