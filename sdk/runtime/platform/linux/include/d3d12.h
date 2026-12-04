// breakdown-recomp patch (native Linux build): Direct3D 12 as vkd3d-proton declares it (its Linux library implements it)
#pragma once
#include <windows.h>
#include <vulkan/vulkan.h>  // before vkd3d's own Vulkan forward declarations (C++ cannot forward declare its enums)
#include <vkd3d_d3d12.h>
#ifndef IID_PPV_ARGS
#define IID_PPV_ARGS(pp) __uuidof(**(pp)), reinterpret_cast<void**>(pp)
#endif
