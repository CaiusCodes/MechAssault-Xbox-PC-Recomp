// breakdown-recomp patch (native Linux build): D3DCompile and D3DCreateBlob over WineHQ's vkd3d-shader
// (platform/linux/d3dcompiler_linux.cpp)
#pragma once
#include <d3d12.h>

#define D3DCOMPILE_DEBUG (1u << 0)
#define D3DCOMPILE_SKIP_VALIDATION (1u << 1)
#define D3DCOMPILE_SKIP_OPTIMIZATION (1u << 2)
#define D3DCOMPILE_PACK_MATRIX_ROW_MAJOR (1u << 3)
#define D3DCOMPILE_PACK_MATRIX_COLUMN_MAJOR (1u << 4)
#define D3DCOMPILE_PARTIAL_PRECISION (1u << 5)
#define D3DCOMPILE_AVOID_FLOW_CONTROL (1u << 9)
#define D3DCOMPILE_PREFER_FLOW_CONTROL (1u << 10)
#define D3DCOMPILE_ENABLE_STRICTNESS (1u << 11)
#define D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY (1u << 12)
#define D3DCOMPILE_IEEE_STRICTNESS (1u << 13)
#define D3DCOMPILE_OPTIMIZATION_LEVEL0 (1u << 14)
#define D3DCOMPILE_OPTIMIZATION_LEVEL1 0u
#define D3DCOMPILE_OPTIMIZATION_LEVEL2 ((1u << 14) | (1u << 15))
#define D3DCOMPILE_OPTIMIZATION_LEVEL3 (1u << 15)
#define D3DCOMPILE_WARNINGS_ARE_ERRORS (1u << 18)

struct D3D_SHADER_MACRO {
    const char* Name;
    const char* Definition;
};
struct ID3DInclude;

// C names: ImGui's D3D12 backend finds D3DCompile by name (GetProcAddress, dlsym here)
extern "C" HRESULT D3DCompile(const void* src, SIZE_T size, const char* name, const D3D_SHADER_MACRO* defines, ID3DInclude* include,
                   const char* entry, const char* target, UINT flags1, UINT flags2, ID3DBlob** code, ID3DBlob** errors);
extern "C" HRESULT D3DCreateBlob(SIZE_T size, ID3DBlob** blob);
