# breakdown-recomp patch (native Linux build): add_xbe_image for Linux. The runtime's Windows host (app/main.cpp, the
# setup window, the updater, the game code build, XAudio2) is left out for runtime/platform/linux (SDL3 window and
# events, Win32 stand-ins, D3DCompile over vkd3d-shader, the first start's windows and game code build) and
# audio/sdl_audio.cpp. D3D12 is vkd3d-proton's Linux library, the renderer's code unchanged.
#
# Two layouts:
# - development (default): the recompiled game code from generated/<game_dir> is linked into the executable.
# - XBE_LINUX_GAME_SO=ON, the release: the executable is linked against lib<target>-code.so by name, and the game
#   code is built on the player's PC into resources/runtime/lib<target>-code.so (platform/linux/game_code_linux.cpp)
#   with the compiler folder made here (clang and ld.lld from XBE_LINUX_TOOLCHAIN, xbe_recomp, the configs and
#   headers). A stand-in library with the game code's names and none of its code (made from generated/<game_dir>/
#   imports.def) goes to lib/, and is what loads until the player's is built.
#
# Needs: VKD3D_PROTON_DIR (a vkd3d-proton install: include/vkd3d-proton, lib*/libvkd3d-proton-d3d12.so) and VKD3D_DIR
# (a WineHQ vkd3d install: include/vkd3d/vkd3d_shader.h; libvkd3d-shader.so.1 is loaded at run time).

set(VKD3D_PROTON_DIR "" CACHE PATH "vkd3d-proton install (native Linux build)")
set(VKD3D_DIR "" CACHE PATH "WineHQ vkd3d install (its HLSL compiler)")
option(XBE_LINUX_GAME_SO "Release layout: the game code is built on the player's PC into a library" OFF)
set(XBE_LINUX_TOOLCHAIN "" CACHE PATH "Release layout: a folder with bin/clang and bin/ld.lld to ship (static builds)")
find_path(VKD3D_PROTON_INCLUDE vkd3d_d3d12.h PATHS ${VKD3D_PROTON_DIR}/include/vkd3d-proton REQUIRED NO_DEFAULT_PATH)
find_library(VKD3D_PROTON_D3D12 vkd3d-proton-d3d12 PATHS ${VKD3D_PROTON_DIR}/lib ${VKD3D_PROTON_DIR}/lib/x86_64-linux-gnu
             ${VKD3D_PROTON_DIR}/lib64 REQUIRED NO_DEFAULT_PATH)
find_path(VKD3D_SHADER_INCLUDE vkd3d_shader.h PATHS ${VKD3D_DIR}/include/vkd3d REQUIRED NO_DEFAULT_PATH)
find_path(VULKAN_INCLUDE vulkan/vulkan.h REQUIRED)  # headers only: vkd3d-proton and SDL load libvulkan

function(add_xbe_image target xbe config partitions game_dir)
    set(GEN ${XBE_GENERATED_DIR}/${game_dir})  # mechassault-recomp patch: XBE_GENERATED_DIR (XbeRecomp.cmake)
    set(GEN_SOURCES ${GEN}/x86_func_mapping.cpp)
    math(EXPR last "${partitions} - 1")
    foreach(i RANGE ${last})
        list(APPEND GEN_SOURCES ${GEN}/x86_recomp.${i}.cpp)
    endforeach()
    set(needed ${GEN}/image_symbols.h ${GEN}/imports.def)
    if(NOT XBE_LINUX_GAME_SO)
        list(APPEND needed ${GEN_SOURCES})
    endif()
    foreach(f ${needed})
        if(NOT EXISTS ${f})
            message(FATAL_ERROR "${f} is missing: the Linux build takes what the Windows build generated "
                                "(${XBE_GENERATED_DIR}/${game_dir})")
        endif()
    endforeach()
    file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/*.cpp)
    # the xbe's SHA-1: the executable checks the game it finds is the release it was made from (XBE_SHA1 when the xbe
    # is not in assets/ on this machine)
    set(xbe_file ${XBE_ASSETS_DIR}/${xbe})  # mechassault-recomp patch: XBE_ASSETS_DIR
    if(XBE_SHA1)
        set(xbe_sha1 ${XBE_SHA1})
    elseif(EXISTS ${xbe_file})
        file(SHA1 ${xbe_file} xbe_sha1)
    else()
        message(FATAL_ERROR "${xbe_file} is missing: give its SHA-1 as XBE_SHA1")
    endif()
    set(XBE_HASH ${CMAKE_CURRENT_BINARY_DIR}/${target}_xbe.cpp)
    file(CONFIGURE OUTPUT ${XBE_HASH} CONTENT "extern const char kImageSha1[] = \"${xbe_sha1}\";\n")

    # the runtime without its Windows host
    set(runtime ${XBE_RUNTIME_SOURCES})
    list(FILTER runtime EXCLUDE REGEX
         "/runtime/app/(main|setup|splash|handover|session|update|game_code|vblank|report|system_info)\\.cpp$|/audio/xaudio2\\.cpp$")
    file(GLOB platform CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/platform/linux/*.cpp)
    list(FILTER platform EXCLUDE REGEX "/hlsl_vkd3d\\.cpp$")
    # WineHQ vkd3d's headers only where its compiler is called: they share names with vkd3d-proton's
    add_library(${target}_hlsl STATIC ${XBE_SDK_DIR}/runtime/platform/linux/hlsl_vkd3d.cpp)
    target_include_directories(${target}_hlsl PRIVATE ${VKD3D_SHADER_INCLUDE} ${XBE_SDK_DIR}/runtime)
    target_compile_options(${target}_hlsl PRIVATE -g)

    if(XBE_LINUX_GAME_SO)
        # the stand-in: every name the game code exports, its functions traps and its tables empty
        set(stub ${CMAKE_CURRENT_BINARY_DIR}/${target}_code_stub.cpp)
        file(STRINGS ${GEN}/imports.def lines)
        set(text "// the game code's names without its code (CMake makes it from imports.def)\nextern \"C\" {\n")
        string(APPEND text "extern const int X86CodeIsStub = 1;\n")
        foreach(l ${lines})
            if(l MATCHES "^    ([A-Za-z0-9_]+) DATA$")
                string(APPEND text "extern const char ${CMAKE_MATCH_1}[16] = {};\n")
            elseif(l MATCHES "^    ([A-Za-z0-9_]+)( ==.*)?$")
                string(APPEND text "void ${CMAKE_MATCH_1}() { __builtin_trap(); }\n")
            endif()
        endforeach()
        string(APPEND text "}\n")
        if(EXISTS ${stub})
            file(READ ${stub} old)
        endif()
        if(NOT old STREQUAL text)
            file(WRITE ${stub} "${text}")
        endif()
        add_library(${target}_codestub SHARED ${stub})
        set_target_properties(${target}_codestub PROPERTIES OUTPUT_NAME ${target}-code LIBRARY_OUTPUT_DIRECTORY
                                                            ${CMAKE_BINARY_DIR}/lib)
        target_compile_options(${target}_codestub PRIVATE -w)
        set(code ${target}_codestub)

        # the compiler folder the release ships (resources/runtime/compiler)
        set(dir ${CMAKE_BINARY_DIR}/compiler)
        # mechassault-recomp patch: XBE_CONFIG_DIR (XbeRecomp.cmake), config/2002 for the original release's program
        file(GLOB configs CONFIGURE_DEPENDS ${XBE_CONFIG_DIR}/*.toml)
        file(GLOB freestanding CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/cpu/freestanding/*)
        file(GLOB layouts CONFIGURE_DEPENDS ${XBE_SDK_DIR}/xdk/*/layout.toml)
        set(copy_layouts)
        foreach(layout ${layouts})
            get_filename_component(build_dir ${layout} DIRECTORY)
            get_filename_component(build ${build_dir} NAME)
            list(APPEND copy_layouts COMMAND ${CMAKE_COMMAND} -E make_directory ${dir}/xdk/${build}
                 COMMAND ${CMAKE_COMMAND} -E copy_if_different ${layout} ${dir}/xdk/${build})
        endforeach()
        set(copy_tools)
        if(XBE_LINUX_TOOLCHAIN)
            set(copy_tools COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_LINUX_TOOLCHAIN}/bin/clang
                           ${XBE_LINUX_TOOLCHAIN}/bin/ld.lld ${dir})
        endif()
        add_custom_target(${target}_compiler ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory ${dir}/config ${dir}/include/cpu ${dir}/include/freestanding
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:xbe_recomp> ${XBE_SDK_DIR}/tools/LLVM-LICENSE.txt ${dir}
            ${copy_tools}
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${configs} ${dir}/config
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_SDK_DIR}/runtime/cpu/x86_ops.h
                    ${XBE_SDK_DIR}/runtime/cpu/x86_context.h ${dir}/include/cpu
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${freestanding} ${dir}/include/freestanding
            ${copy_layouts}
            DEPENDS xbe_recomp
            VERBATIM)
    else()
        # the recompiled game: the flags game_code_linux.cpp uses for the player's build
        add_library(${target}_code STATIC ${GEN_SOURCES})
        target_include_directories(${target}_code PRIVATE ${XBE_SDK_DIR}/runtime ${GEN})
        target_compile_options(${target}_code PRIVATE -O2 -fno-strict-aliasing -w)
        set(code ${target}_code)
    endif()

    add_executable(${target} ${runtime} ${platform} ${XBE_SDK_DIR}/runtime/audio/sdl_audio.cpp ${XBE_HOST_SOURCES}
                   ${GAME_SOURCES} ${XBE_IMGUI_SOURCES} ${XBE_HASH})
    # the Win32 and D3D header stand-ins come before anything else's
    target_include_directories(${target} BEFORE PRIVATE ${XBE_SDK_DIR}/runtime/platform/linux/include)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${XBE_SDK_DIR}/runtime ${GEN}
                               ${VKD3D_PROTON_INCLUDE} ${VULKAN_INCLUDE})
    target_include_directories(${target} SYSTEM PRIVATE ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
    target_compile_options(${target} PRIVATE -fno-strict-aliasing -g -Wno-unknown-pragmas)
    # ImGui 1.91.0's SDL3 backends predate SDL 3.2's renames (SDL_TRUE and the like)
    set_source_files_properties(${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
                                ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp PROPERTIES
                                COMPILE_DEFINITIONS SDL_ENABLE_OLD_NAMES)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS XBE_NATIVE_LINUX=1)
    if(XBE_LINUX_GAME_SO)
        target_compile_definitions(${target} PRIVATE XBE_GAME_CODE_SO=1)
        add_dependencies(${target} ${target}_compiler)
    endif()
    target_link_libraries(${target} PRIVATE ${code} ${target}_hlsl tomlplusplus::tomlplusplus SDL3::SDL3-static ncnn
                          ${VKD3D_PROTON_D3D12} dl pthread)
    # the runtime's symbols for the game code's library and for backtraces
    target_link_options(${target} PRIVATE -rdynamic -fuse-ld=lld -Wl,--no-dependent-libraries)  # #pragma comment(lib) is for Windows
    # the player's library (resources/runtime) before the stand-in and the other libraries (lib)
    set_target_properties(${target} PROPERTIES BUILD_RPATH "\$ORIGIN/resources/runtime;\$ORIGIN;\$ORIGIN/lib"
                                               INSTALL_RPATH "\$ORIGIN/resources/runtime;\$ORIGIN/lib"
                                               BUILD_WITH_INSTALL_RPATH OFF)
endfunction()
