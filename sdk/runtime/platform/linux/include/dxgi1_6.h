// breakdown-recomp patch (native Linux build): DXGI's types and formats as vkd3d-proton declares them, and its own swap
// chain (IDXGIVkSwapChain from the command queue's IDXGIVkSwapChainFactory); there is no DXGI factory on Linux
#pragma once
#include <d3d12.h>
#include <vkd3d_dxgi1_5.h>
#include <vkd3d_swapchain_factory.h>

#ifndef DXGI_PRESENT_ALLOW_TEARING
#define DXGI_PRESENT_ALLOW_TEARING 0x200u
#endif
#define DXGI_ERROR_DEVICE_HUNG _HRESULT_TYPEDEF_(0x887A0006)
#define DXGI_ERROR_DEVICE_RESET _HRESULT_TYPEDEF_(0x887A0007)
#define DXGI_ERROR_DRIVER_INTERNAL_ERROR _HRESULT_TYPEDEF_(0x887A0020)
