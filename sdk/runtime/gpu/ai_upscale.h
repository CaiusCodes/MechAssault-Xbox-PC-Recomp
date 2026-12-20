#pragma once
#include <cstdint>
#include <vector>

// breakdown-recomp patch (j, 2026-12-08): the AI texture upscaler behind F1 > Graphics > AI textures. PBRify SPAN 4x
// (sdk/third_party/pbrify, CC0) run by ncnn on the GPU through Vulkan, or on the CPU where Vulkan is missing. Each
// player's own textures are upscaled on their own PC (texturedumper.cpp keeps the results in textures\ai\), so no
// upscaled art is ever shipped.
namespace gpu::ai {

// RGBA8 rows of w x h, tightly packed, in and out. out is 4x each way: colour from the model, alpha smoothly
// stretched. One upscale at a time (texturedumper's AI thread); false when the upscaler could not start or run.
bool Upscale4x(const uint8_t* rgba, uint32_t w, uint32_t h, std::vector<uint8_t>& out);

// what the upscaler runs on once it has started ("GPU name", "CPU"), empty before
const char* Device();

}  // namespace gpu::ai
