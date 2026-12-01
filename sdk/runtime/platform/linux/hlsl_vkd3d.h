// breakdown-recomp patch (native Linux build): HLSL to DXBC (hlsl_vkd3d.cpp), behind the d3dcompiler.h stand-in
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace linuxhost {

// D3DCompile's work: true with the DXBC in out; messages gets the compiler's warnings or errors
bool CompileHlsl(const void* src, size_t size, const char* name, const char* entry, const char* profile, unsigned flags,
                 std::vector<uint8_t>& out, std::string& messages);

}  // namespace linuxhost
