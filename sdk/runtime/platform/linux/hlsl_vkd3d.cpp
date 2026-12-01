// breakdown-recomp patch (native Linux build): HLSL to DXBC through WineHQ's vkd3d-shader, the compiler Wine's
// d3dcompiler uses (so the same compiler our shaders pass under Proton). Loaded with dlopen into its own namespace
// (RTLD_LOCAL): vkd3d-proton carries its own fork of vkd3d-shader with some of the same names.
// Kept apart from the D3D12 headers: this file sees only upstream vkd3d's.
#include <dlfcn.h>

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <vkd3d_shader.h>

#include "core/log.h"
#include "platform/linux/hlsl_vkd3d.h"

namespace linuxhost {

namespace {

struct Api {
    decltype(&vkd3d_shader_compile) compile = nullptr;
    decltype(&vkd3d_shader_free_shader_code) free_code = nullptr;
    decltype(&vkd3d_shader_free_messages) free_messages = nullptr;
    decltype(&vkd3d_shader_get_version) version = nullptr;
};

const Api* Load() {
    static Api api;
    static std::once_flag once;
    std::call_once(once, [] {
        void* lib = dlopen("libvkd3d-shader.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib) {
            LOGE("shaders: libvkd3d-shader.so.1 not found (%s): no shaders can be compiled", dlerror());
            return;
        }
        api.compile = reinterpret_cast<decltype(api.compile)>(dlsym(lib, "vkd3d_shader_compile"));
        api.free_code = reinterpret_cast<decltype(api.free_code)>(dlsym(lib, "vkd3d_shader_free_shader_code"));
        api.free_messages = reinterpret_cast<decltype(api.free_messages)>(dlsym(lib, "vkd3d_shader_free_messages"));
        api.version = reinterpret_cast<decltype(api.version)>(dlsym(lib, "vkd3d_shader_get_version"));
        if (api.version) {
            unsigned major = 0, minor = 0;
            const char* v = api.version(&major, &minor);
            LOGI("shaders: HLSL through %s", v ? v : "vkd3d-shader");
        }
    });
    return api.compile && api.free_code && api.free_messages ? &api : nullptr;
}

}  // namespace

bool CompileHlsl(const void* src, size_t size, const char* name, const char* entry, const char* profile, unsigned flags,
                 std::vector<uint8_t>& out, std::string& messages) {
    const Api* api = Load();
    if (!api) {
        messages = "libvkd3d-shader.so.1 is missing";
        return false;
    }
    vkd3d_shader_hlsl_source_info hlsl{};
    hlsl.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hlsl.entry_point = entry;
    hlsl.profile = profile;
    // D3DCOMPILE_PACK_MATRIX_ROW_MAJOR (1 << 3) / COLUMN_MAJOR (1 << 4), as Wine's d3dcompiler passes them on
    std::vector<vkd3d_shader_compile_option> options;
    options.push_back({VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_1_15});
    if (flags & (1u << 3))
        options.push_back({VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ORDER, VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ROW_MAJOR});
    else if (flags & (1u << 4))
        options.push_back({VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ORDER, VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_COLUMN_MAJOR});
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &hlsl;
    info.source.code = src;
    info.source.size = size;
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    info.options = options.data();
    info.option_count = unsigned(options.size());
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    info.source_name = name ? name : "shader";
    vkd3d_shader_code code{};
    char* log = nullptr;
    int r = api->compile(&info, &code, &log);
    if (log) {
        messages = log;
        api->free_messages(log);
    }
    if (r < 0) return false;
    const uint8_t* p = static_cast<const uint8_t*>(code.code);
    out.assign(p, p + code.size);
    api->free_code(&code);
    return true;
}

}  // namespace linuxhost
