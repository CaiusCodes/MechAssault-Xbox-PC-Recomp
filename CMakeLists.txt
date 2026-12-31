# MechAssault (original Xbox), statically recompiled

cmake_minimum_required(VERSION 3.25)
# mechassault-recomp: the C runtime linked in, so a release's root holds only MechAssault.exe (no VC runtime DLLs)
option(MECHASSAULT_STATIC_CRT "Link the C runtime statically" ON)
if(MECHASSAULT_STATIC_CRT)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
project(game LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# mechassault-recomp: no build machine's folders in the released files. __FILE__, assertion texts and the lambda names in
# __PRETTY_FUNCTION__ name a source by its place in the source tree, the build tree or a dependency's own folder instead
# of its full path (libdatachannel's put the builder's user folder into the first v0.8 executable). Set here, before the
# SDK's and Online Play's dependencies are added, so their folders inherit it.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(prefix_maps "${CMAKE_BINARY_DIR}=build" "${CMAKE_SOURCE_DIR}=.")
    get_cmake_property(cache_vars CACHE_VARIABLES)
    foreach(var IN LISTS cache_vars)
        if(var MATCHES "^FETCHCONTENT_SOURCE_DIR_(.+)$" AND ${var})
            string(TOLOWER "${CMAKE_MATCH_1}" dep)
            list(APPEND prefix_maps "${${var}}=_deps/${dep}-src")
        endif()
    endforeach()
    foreach(map IN LISTS prefix_maps)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-ffile-prefix-map=${map}>")
    endforeach()
endif()

# the SDK: sdk/ here, two folders up inside the SDK's templates, a checkout beside this repository, else downloaded
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/sdk/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/sdk)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../..)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp)
else()
    include(FetchContent)
    FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/TGP482/XboxXBE-Recomp.git GIT_TAG main)
    FetchContent_MakeAvailable(xbe_sdk)
    set(SDK ${xbe_sdk_SOURCE_DIR})
endif()
include(${SDK}/cmake/XbeRecomp.cmake)

file(GLOB XBE_HOST_SOURCES CONFIGURE_DEPENDS src/*/*.cpp)
list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/game/")

# partitions as xbe_symbols wrote them into config/game.toml (XBE_CONFIG_DIR: config/2002 for the original release)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${XBE_CONFIG_DIR}/game.toml)
if(EXISTS ${XBE_CONFIG_DIR}/game.toml)
    file(STRINGS ${XBE_CONFIG_DIR}/game.toml GAME_PARTITIONS REGEX "^partitions *=")
    string(REGEX MATCH "[0-9]+" GAME_PARTITIONS "${GAME_PARTITIONS}")
endif()
# no config yet: build.bat writes it with xbe_symbols, the change reconfigures
if(NOT GAME_PARTITIONS)
    set(GAME_PARTITIONS 8)
endif()

# target name = GAME_EXE in build.bat, xbe = GAME_XBE
# mechassault-recomp: target must match library = "MechAssault.dll" in game.toml, and main.toml pulls in mechassault.toml
add_xbe_image(MechAssault default.xbe main.toml ${GAME_PARTITIONS} game)

# mechassault-recomp: the original 2002 release's program (issue #11), built in a folder of its own from config/2002:
#   cmake --preset release -B out/build/r2002 -DMECHASSAULT_RELEASE_DIR=2002 -DXBE_CONFIG_DIR=<repo>/config/2002
#         "-DXBE_ASSETS_DIR=<the 2002 game folder>" -DXBE_GENERATED_DIR=<repo>/generated-2002
# release.bat puts it in the package as resources\runtime\2002\MechAssault.exe, where it keeps its configs, import
# library, work folder and DLL in 2002 subfolders (sdk/runtime/app/game_code.cpp); the main program hands a 2002 copy
# over to it (GameInfo::release_exe)
set(MECHASSAULT_RELEASE_DIR "" CACHE STRING "empty for the main release (Rev 1); 2002 for the original release's program")
if(MECHASSAULT_RELEASE_DIR)
    target_compile_definitions(MechAssault PRIVATE "XBE_RELEASE_DIR=L\"${MECHASSAULT_RELEASE_DIR}\"")
endif()

# mechassault-recomp: Online Play's transport (online/README.md): the signalling client and the peer connections
# (libdatachannel, Mbed TLS), fetched and built with the game; sdk/runtime/xdk/online.cpp uses them. Windows only by
# default: elsewhere the game builds without Online Play. MECHASSAULT_ONLINE_LINUX=ON tries it in the native Linux
# build (not built or tested yet: online/ARCHITECTURE.md, "Linux")
# Off by default (j 2026-12-18): LAN / Virtual LAN is the supported multiplayer. The standard build has no signalling
# client and no peer connections at all, so settings.toml's lobby_url cannot turn Online Play on either (online::Offered
# is false without XBE_ONLINE). Configure with -DMECHASSAULT_ONLINE=ON for Online work.
option(MECHASSAULT_ONLINE "Online Play over the internet (online/); off: LAN / Virtual LAN only" OFF)
option(MECHASSAULT_ONLINE_LINUX "Online Play in the native Linux build too (untested)" OFF)
if(MECHASSAULT_ONLINE AND (WIN32 OR MECHASSAULT_ONLINE_LINUX))
    add_subdirectory(online EXCLUDE_FROM_ALL)
    target_link_libraries(MechAssault PRIVATE recomp_online)
    target_compile_definitions(MechAssault PRIVATE XBE_ONLINE=1)
    # the network libraries read what peers and the server send: the same stack cookies and Control Flow Guard checks
    # as the executable they are linked into (XBE_HARDEN, sdk/cmake/XbeRecomp.cmake)
    foreach(lib recomp_online datachannel-static juice-static usrsctp mbedtls mbedx509 mbedcrypto everest p256m)
        if(TARGET ${lib} AND XBE_HARDEN_COMPILE)
            target_compile_options(${lib} PRIVATE ${XBE_HARDEN_COMPILE})
        endif()
    endforeach()
endif()

# mechassault-recomp: Online Play through a relay server instead (online/relay/README.md, from Nikguy321's Android port),
# in the place of the peer connections above. Off: players get it once messages are encrypted and a host can kick and block
option(MECHASSAULT_RELAY "Online Play through a relay server (online/relay); for tests only" OFF)
if(MECHASSAULT_RELAY)
    if(MECHASSAULT_ONLINE)
        message(FATAL_ERROR "MECHASSAULT_RELAY and MECHASSAULT_ONLINE are two ways to do the same: choose one")
    endif()
    target_sources(MechAssault PRIVATE online/relay/client.cpp online/relay/direct.cpp online/relay/session.cpp
        online/relay/secret.cpp online/relay/monocypher/monocypher.c)
    target_include_directories(MechAssault PRIVATE online)
    target_compile_definitions(MechAssault PRIVATE XBE_RELAY=1)
    if(WIN32)
        target_link_libraries(MechAssault PRIVATE bcrypt)
    endif()
endif()

# mechassault-recomp (from Breakdown): Kenney's Input Prompts 1.5A (CC0, res/prompts/kenney), the icon fonts the button
# prompts are drawn with (src/game/kenney_icons.h), built into the executable: each font and its map as a byte array (the
# map ends in a 0), written again only when one changes
set(KENNEY_DIR ${CMAKE_CURRENT_SOURCE_DIR}/res/prompts/kenney)
set(KENNEY_CPP ${CMAKE_CURRENT_BINARY_DIR}/kenney/kenney_icons_data.cpp)
set(kenney_out "// generated from res/prompts/kenney by CMakeLists.txt\n#include <cstddef>\nnamespace mechassault::kenney::data {\n")
string(REPEAT "[0-9a-f]" 64 kenney_row)
foreach(kenney_set keyboard_mouse xbox_series playstation_series nintendo_switch steam_deck)
    foreach(kenney_kind ttf map)
        if(kenney_kind STREQUAL "ttf")
            set(kenney_file ${KENNEY_DIR}/${kenney_set}.ttf)
        else()
            set(kenney_file ${KENNEY_DIR}/${kenney_set}_map.txt)
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${kenney_file})
        file(READ ${kenney_file} kenney_hex HEX)
        string(REGEX REPLACE "(${kenney_row})" "\\1\n" kenney_hex "${kenney_hex}")
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," kenney_hex "${kenney_hex}")
        set(kenney_name ${kenney_set}_${kenney_kind})
        string(APPEND kenney_out "extern const unsigned char ${kenney_name}[] = {\n${kenney_hex}0};\n"
                                 "extern const size_t ${kenney_name}_size = sizeof(${kenney_name}) - 1;\n")
    endforeach()
endforeach()
string(APPEND kenney_out "}  // namespace mechassault::kenney::data\n")
file(WRITE ${KENNEY_CPP}.new "${kenney_out}")
configure_file(${KENNEY_CPP}.new ${KENNEY_CPP} COPYONLY)
target_sources(MechAssault PRIVATE ${KENNEY_CPP})

# mechassault-recomp: the version (VERSION) and commit, shown small in the menus' corner (app/overlay.cpp)
add_custom_target(build_info ALL
    COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/build_info/build_info.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_info.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/build_info/build_info.h)
add_dependencies(MechAssault build_info)
target_include_directories(MechAssault PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/build_info)
target_compile_definitions(MechAssault PRIVATE MECHASSAULT_BUILD_INFO=1)

# mechassault-recomp: no icon resource yet (res/ is empty); the window uses the default icon

# mechassault-recomp: the icon (res/mechassault.rc, drawn by scripts/icon/make_icon.py), with llvm-rc beside clang or rc.exe
# through CMake's RC support; a build without a resource compiler still works, without the icon
include(CheckLanguage)
check_language(RC)
if(CMAKE_RC_COMPILER)
    enable_language(RC)
    target_sources(MechAssault PRIVATE res/mechassault.rc)
else()
    message(WARNING "No resource compiler found: MechAssault.exe is built without its icon")
endif()

# mechassault-recomp: development builds. Relinking only the executable leaves MechAssault.dll older than it, and the
# executable's first-start check (runtime/app/game_code.cpp) would then rebuild the DLL itself on every launch. Ninja
# relinks the DLL after this whenever the executable's exports change, so marking it current here is safe.
add_custom_command(TARGET MechAssault POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E touch_nocreate $<TARGET_FILE_DIR:MechAssault>/MechAssault.dll
    VERBATIM)
