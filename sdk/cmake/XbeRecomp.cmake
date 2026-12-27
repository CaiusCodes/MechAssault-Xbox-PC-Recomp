# Original Xbox static recompilation: xbe_recomp, the host runtime and add_xbe_image()
include_guard(GLOBAL)

get_filename_component(XBE_SDK_DIR ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)
# build scripts find the SDK's xdk folder and THIRD_PARTY.txt through this
file(TO_NATIVE_PATH "${XBE_SDK_DIR}" XBE_SDK_DIR_NATIVE)
file(WRITE ${CMAKE_BINARY_DIR}/sdk_dir.txt "${XBE_SDK_DIR_NATIVE}\n")

include(FetchContent)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zydis GIT_REPOSITORY https://github.com/zyantific/zydis.git GIT_TAG v4.1.1 GIT_SHALLOW TRUE)
FetchContent_Declare(tomlplusplus GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git GIT_TAG v3.4.0 GIT_SHALLOW TRUE)
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.91.0 GIT_SHALLOW TRUE)
# SDL3 for controllers, static so it links into the exe
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
# breakdown-recomp patch (native Linux build): the first start's windows draw with SDL's renderer there
if(WIN32)
    set(SDL_RENDER OFF CACHE BOOL "" FORCE)
else()
    set(SDL_RENDER ON CACHE BOOL "" FORCE)
endif()
set(SDL_GPU OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git GIT_TAG release-3.4.16 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(zydis tomlplusplus imgui SDL3)

# mechassault-recomp patch (from Breakdown, j 2026-12-17): ncnn runs the AI texture upscaler (gpu/ai_upscale.cpp) on the GPU through
# Vulkan (its own loader: no Vulkan SDK to build), or on the CPU without one. Static, with only the layers the model
# and ncnn's own convolution code use.
set(NCNN_VULKAN ON CACHE BOOL "" FORCE)
set(NCNN_SIMPLEVK ON CACHE BOOL "" FORCE)
set(NCNN_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_WITH_STATIC_CRT ON CACHE BOOL "" FORCE)
set(NCNN_OPENMP OFF CACHE BOOL "" FORCE)
set(NCNN_INT8 OFF CACHE BOOL "" FORCE)
set(NCNN_BF16 OFF CACHE BOOL "" FORCE)
set(NCNN_PIXEL_DRAWING OFF CACHE BOOL "" FORCE)
foreach(opt NCNN_BUILD_TOOLS NCNN_BUILD_EXAMPLES NCNN_BUILD_BENCHMARK NCNN_BUILD_TESTS NCNN_PYTHON NCNN_INSTALL_SDK)
    set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
set(XBE_NCNN_UNUSED_LAYERS
    absval argmax batchnorm bias bnll deconvolution dropout eltwise embed exp log lrn memorydata mvn pooling
    power prelu proposal reduction roipooling scale slice spp tanh threshold tile rnn lstm unaryop squeeze
    expanddims normalize permute priorbox detectionoutput interp deconvolutiondepthwise shufflechannel
    instancenorm reorg yolodetectionoutput quantize dequantize yolov3detectionoutput psroipooling roialign
    requantize selu deepcopy statisticspooling groupnorm layernorm softplus gru multiheadattention gelu
    pooling1d convolutiondepthwise1d convolution3d convolutiondepthwise3d pooling3d matmul deconvolution1d
    deconvolutiondepthwise1d deconvolution3d deconvolutiondepthwise3d einsum deformableconv2d glu fold unfold
    gridsample cumulativesum copyto erf diag celu shrink rmsnorm spectrogram inversespectrogram flip sdpa
    rotaryembed)
foreach(layer ${XBE_NCNN_UNUSED_LAYERS})
    set(WITH_LAYER_${layer} OFF CACHE BOOL "" FORCE)
endforeach()
FetchContent_Declare(ncnn GIT_REPOSITORY https://github.com/Tencent/ncnn.git GIT_TAG 20261020 GIT_SHALLOW TRUE
                     GIT_SUBMODULES glslang)
FetchContent_MakeAvailable(ncnn)

# mechassault-recomp patch: exploit mitigations for the executable, which holds the runtime and the network code (the
# game code DLL is built on the player's PC without a C runtime and is left as it was). Control Flow Guard checks the
# executable's and SDL's indirect calls, /cetcompat lets Windows keep a hardware shadow stack of return addresses on CPUs
# with CET, and stack cookies catch a local buffer overrun before its function returns. ASLR (with high entropy) and DEP
# are lld-link's defaults. The flags are clang's own (-Xclang -cfguard is what clang-cl's /guard:cf passes), as this
# builds with the GNU-style driver.
option(XBE_HARDEN "Build the executable with Control Flow Guard, CET compatibility and stack cookies" ON)
set(XBE_HARDEN_COMPILE "")
set(XBE_HARDEN_LINK "")
if(WIN32 AND XBE_HARDEN)
    set(XBE_HARDEN_COMPILE -fstack-protector-strong "SHELL:-Xclang -cfguard")
    set(XBE_HARDEN_LINK -Wl,/guard:cf -Wl,/cetcompat -Wl,/dynamicbase -Wl,/highentropyva -Wl,/nxcompat)
    if(TARGET SDL3-static)
        target_compile_options(SDL3-static PRIVATE ${XBE_HARDEN_COMPILE})
    endif()
endif()

# What the game needs to build its code on the player's PC (runtime/app/game_code.cpp), beside the executables: the
# recompiler, clang and lld from the toolchain building this, the game's configs, the XDK layouts they include and the
# headers the generated code includes
set(XBE_COMPILER_DIR ${CMAKE_BINARY_DIR}/compiler)
get_filename_component(XBE_LLVM_BIN ${CMAKE_CXX_COMPILER} DIRECTORY)
# mechassault-recomp patch: the clang.exe and lld-link.exe shipped to players come from Visual Studio's LLVM when it is
# installed: Microsoft signs those, and unsigned compilers in a download are what browsers' and antivirus programs'
# reputation checks flag. Any LLVM that compiles the generated code will do (the player's build only compiles C++ and
# links a DLL against the executable's import library). XBE_SHIP_LLVM_BIN picks another folder.
file(GLOB XBE_VS_LLVM_BINS "$ENV{ProgramFiles}/Microsoft Visual Studio/*/*/VC/Tools/Llvm/x64/bin/clang.exe")
set(XBE_SHIP_LLVM_DEFAULT ${XBE_LLVM_BIN})
if(XBE_VS_LLVM_BINS)
    list(SORT XBE_VS_LLVM_BINS)
    list(GET XBE_VS_LLVM_BINS -1 XBE_VS_CLANG)
    get_filename_component(XBE_SHIP_LLVM_DEFAULT ${XBE_VS_CLANG} DIRECTORY)
endif()
set(XBE_SHIP_LLVM_BIN ${XBE_SHIP_LLVM_DEFAULT} CACHE PATH "the clang.exe and lld-link.exe shipped for the player's build")
message(STATUS "Shipping clang and lld-link from ${XBE_SHIP_LLVM_BIN}")
# mechassault-recomp patch: XBE_CONFIG_DIR, the folder of the configs this build recompiles from (a second release's,
# e.g. config/2002, into its own build folder with XBE_ASSETS_DIR and XBE_GENERATED_DIR below)
set(XBE_CONFIG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/config" CACHE PATH "the folder with the configs this build recompiles from")
file(GLOB XBE_GAME_CONFIGS CONFIGURE_DEPENDS ${XBE_CONFIG_DIR}/*.toml)
set(XBE_COMPILER_HEADERS ${XBE_SDK_DIR}/runtime/cpu/x86_ops.h ${XBE_SDK_DIR}/runtime/cpu/x86_context.h)
file(GLOB XBE_FREESTANDING_HEADERS CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/cpu/freestanding/*)
file(GLOB XBE_LAYOUTS CONFIGURE_DEPENDS ${XBE_SDK_DIR}/xdk/*/layout.toml)
set(XBE_COPY_LAYOUTS)
foreach(layout ${XBE_LAYOUTS})
    get_filename_component(build_dir ${layout} DIRECTORY)
    get_filename_component(build ${build_dir} NAME)
    list(APPEND XBE_COPY_LAYOUTS COMMAND ${CMAKE_COMMAND} -E make_directory ${XBE_COMPILER_DIR}/xdk/${build}
         COMMAND ${CMAKE_COMMAND} -E copy_if_different ${layout} ${XBE_COMPILER_DIR}/xdk/${build})
endforeach()
if(WIN32)  # breakdown-recomp patch: the native Linux build links the game code in (below)
add_custom_target(compiler_files ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${XBE_COMPILER_DIR}/config ${XBE_COMPILER_DIR}/include/cpu
            ${XBE_COMPILER_DIR}/include/freestanding
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_SHIP_LLVM_BIN}/clang.exe ${XBE_SHIP_LLVM_BIN}/lld-link.exe
            ${XBE_SDK_DIR}/tools/LLVM-LICENSE.txt ${XBE_COMPILER_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_GAME_CONFIGS} ${XBE_COMPILER_DIR}/config
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_COMPILER_HEADERS} ${XBE_COMPILER_DIR}/include/cpu
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_FREESTANDING_HEADERS} ${XBE_COMPILER_DIR}/include/freestanding
    ${XBE_COPY_LAYOUTS}
    VERBATIM)
endif()

# x86 to C++ recompiler
file(GLOB XBE_RECOMP_SOURCES CONFIGURE_DEPENDS ${XBE_SDK_DIR}/tools/recomp/*.cpp)
add_executable(xbe_recomp ${XBE_RECOMP_SOURCES})
set_target_properties(xbe_recomp PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${XBE_COMPILER_DIR})
target_include_directories(xbe_recomp PRIVATE ${XBE_SDK_DIR}/runtime ${XBE_SDK_DIR}/tools/recomp)
target_compile_definitions(xbe_recomp PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(xbe_recomp PRIVATE Zydis tomlplusplus::tomlplusplus)
# mechassault-recomp patch: UTF-8 as the ANSI code page (utf8.manifest): the game runs it with paths in the player's
# game folder, whose name may hold characters the system's code page cannot
target_sources(xbe_recomp PRIVATE ${XBE_SDK_DIR}/cmake/utf8.manifest)

# XDK signature scanner that writes a new title's config
add_executable(xbe_symbols ${XBE_SDK_DIR}/tools/symbols/main.cpp)
target_include_directories(xbe_symbols PRIVATE ${XBE_SDK_DIR}/runtime)
target_compile_definitions(xbe_symbols PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(xbe_symbols PRIVATE Zydis tomlplusplus::tomlplusplus)

set(XBE_IMGUI_SOURCES
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp)
if(WIN32)
    list(APPEND XBE_IMGUI_SOURCES ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp)
else()
    list(APPEND XBE_IMGUI_SOURCES ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
                                  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
endif()

# breakdown-recomp patch: the settings menu reads every controller through SDL (overlay.cpp), not XInput pad 1 here
set_source_files_properties(${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp PROPERTIES
    COMPILE_DEFINITIONS IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)

file(GLOB XBE_RUNTIME_SOURCES CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/*/*.cpp)
# breakdown-recomp patch (native Linux build): runtime/platform/linux holds the Linux host; SDL3's sound output for Linux
list(FILTER XBE_RUNTIME_SOURCES EXCLUDE REGEX "/audio/sdl_audio\.cpp$")
# SDL's headers go to the input code alone (it is linked LINK_ONLY)
set_source_files_properties(${XBE_SDK_DIR}/runtime/core/input.cpp PROPERTIES INCLUDE_DIRECTORIES "${sdl3_SOURCE_DIR}/include")

# One executable per recompiled image: the SDK runtime, XBE_HOST_SOURCES shared by every image of the game, and
# src/<game_dir> hooks only this image has. The image's code goes to <target>.dll beside it, which the executable delay
# loads: built here from config/<config> (partitions as that config sets them, library = "<target>.dll"), while a
# release leaves it out and the executable builds it from the player's xbe (runtime/app/game_code.cpp, which compiles
# with the same flags). Expects assets/<xbe> and the config's out = "generated/<game_dir>". At run time the game may be
# a disc image instead.
# mechassault-recomp patch: XBE_ASSETS_DIR and XBE_GENERATED_DIR (cache) let one checkout build a second release
# into its own build folder (cmake -B out/build/rev1 -DXBE_ASSETS_DIR=... -DXBE_GENERATED_DIR=...) without touching
# the default build's assets\ and generated\; the recompiler gets them as its xbe and out overrides
set(XBE_ASSETS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets" CACHE PATH "the folder with the xbe this build recompiles")
set(XBE_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "where the recompiled code is written")
if(NOT WIN32)
    include(${CMAKE_CURRENT_LIST_DIR}/XbeRecompLinux.cmake)
    return()
endif()
function(add_xbe_image target xbe config partitions game_dir)
    set(GEN ${XBE_GENERATED_DIR}/${game_dir})
    set(GEN_SOURCES ${GEN}/x86_func_mapping.cpp)
    math(EXPR last "${partitions} - 1")
    foreach(i RANGE ${last})
        list(APPEND GEN_SOURCES ${GEN}/x86_recomp.${i}.cpp)
    endforeach()
    file(GLOB configs CONFIGURE_DEPENDS ${XBE_CONFIG_DIR}/*.toml ${XBE_SDK_DIR}/xdk/*/*.toml)
    add_custom_command(
        OUTPUT ${GEN}/codegen.stamp
        BYPRODUCTS ${GEN_SOURCES} ${GEN}/x86_recomp_shared.h ${GEN}/image_symbols.h ${GEN}/hook_exports.h
                   ${GEN}/exports.def ${GEN}/imports.def ${GEN}/code.lib
        COMMAND xbe_recomp ${XBE_CONFIG_DIR}/${config} ${XBE_ASSETS_DIR}/${xbe} ${GEN} --xdk ${XBE_SDK_DIR}/xdk
        COMMAND ${XBE_LLVM_BIN}/lld-link.exe /lib /machine:x64 /def:${GEN}/imports.def /out:${GEN}/code.lib
        COMMAND ${CMAKE_COMMAND} -E touch ${GEN}/codegen.stamp
        DEPENDS xbe_recomp ${configs} ${XBE_ASSETS_DIR}/${xbe}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Recompiling ${xbe}"
        VERBATIM)
    add_custom_target(recompile_${target} DEPENDS ${GEN}/codegen.stamp)
    file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/*.cpp)
    # the xbe's SHA-1: the executable checks the game it finds is the release it was made from
    set(xbe_file ${XBE_ASSETS_DIR}/${xbe})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${xbe_file})
    file(SHA1 ${xbe_file} xbe_sha1)
    set(XBE_HASH ${CMAKE_CURRENT_BINARY_DIR}/${target}_xbe.cpp)
    file(CONFIGURE OUTPUT ${XBE_HASH} CONTENT "extern const char kImageSha1[] = \"${xbe_sha1}\";\n")
    add_executable(${target} WIN32 ${XBE_RUNTIME_SOURCES} ${XBE_HOST_SOURCES} ${GAME_SOURCES} ${XBE_IMGUI_SOURCES} ${XBE_HASH})
    add_dependencies(${target} recompile_${target} compiler_files)
    # the import library of what the executable exports to its DLL goes to the compiler folder
    set_target_properties(${target} PROPERTIES ENABLE_EXPORTS ON ARCHIVE_OUTPUT_DIRECTORY ${XBE_COMPILER_DIR})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${XBE_SDK_DIR}/runtime ${GEN})
    target_include_directories(${target} SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    # breakdown-recomp patch: full debug info for the runtime (CodeView), so a profile or a crash offset names its
    # internal functions too; it does not change the code, and the .pdb is not shipped
    target_compile_options(${target} PRIVATE -fno-strict-aliasing -g)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(${target} PRIVATE tomlplusplus::tomlplusplus $<LINK_ONLY:SDL3::SDL3-static> ncnn d3d12 dxgi dxguid d3dcompiler xaudio2 ole32 windowscodecs dbghelp winmm dwmapi ws2_32)
    target_link_libraries(${target} PRIVATE ${GEN}/code.lib delayimp)
    # mechassault-recomp patch: the debug directory names the .pdb alone, not the build machine's full path (the
    # builder's user folder ended up in released executables)
    target_link_options(${target} PRIVATE -fuse-ld=lld -g -Wl,/delayload:${target}.dll -Wl,/pdbaltpath:%_PDB%)
    target_compile_options(${target} PRIVATE ${XBE_HARDEN_COMPILE})
    target_link_options(${target} PRIVATE ${XBE_HARDEN_LINK})
    # mechassault-recomp patch: UTF-8 as the ANSI code page, for a game folder of any name (utf8.manifest)
    target_sources(${target} PRIVATE ${XBE_SDK_DIR}/cmake/utf8.manifest)

    # without a C runtime: the executable passes on what the code calls
    add_library(${target}_code SHARED ${GEN_SOURCES})
    set_target_properties(${target}_code PROPERTIES OUTPUT_NAME ${target} CXX_EXTENSIONS OFF)
    set_source_files_properties(${GEN_SOURCES} PROPERTIES GENERATED TRUE)
    add_dependencies(${target}_code recompile_${target})
    target_include_directories(${target}_code PRIVATE ${XBE_SDK_DIR}/runtime ${GEN})
    target_include_directories(${target}_code SYSTEM PRIVATE ${XBE_SDK_DIR}/runtime/cpu/freestanding)
    target_compile_definitions(${target}_code PRIVATE X86_GAME_CODE)
    target_compile_options(${target}_code PRIVATE -fms-compatibility-version=19.40 -O2 -fno-strict-aliasing -nostdinc
        -nostdinc++ -w)
    target_link_libraries(${target}_code PRIVATE ${target})
    target_link_options(${target}_code PRIVATE -fuse-ld=lld -Wl,/noentry,/nodefaultlib,/opt:noicf
        -Wl,/def:${GEN}/exports.def)
    # a stamp from an earlier build on the executable's first start would outrank this DLL
    add_custom_command(TARGET ${target}_code POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f ${XBE_COMPILER_DIR}/work/${target}/built.txt)
endfunction()
