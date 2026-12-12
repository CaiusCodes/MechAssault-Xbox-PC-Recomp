# Online Play's shared networking (README.md): the transport and signalling client the recomps link,
# and the local tools that test it. Its own project, so the game's build is untouched until the
# runtime takes it in.
#
#   cmake -S online -B out/online -G Ninja -DCMAKE_BUILD_TYPE=Release
#         -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link
#   cmake --build out/online --target online_tests
#
# Players connect directly; the relay of the research (TURN and the room relay, with their patches
# and tools) is on the archive/online-public-list-relay branch (j, 2026-12-10: removed here).
cmake_minimum_required(VERSION 3.25)
project(recomp_online C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# Mbed TLS: DTLS for the data channels and TLS for wss:// (as DW Engine builds libdatachannel).
# One configuration for Mbed TLS and every user of its headers (cmake/mbedtls_user_config.h).
add_compile_definitions(MBEDTLS_USER_CONFIG_FILE="mbedtls_user_config.h")
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/cmake)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
FetchContent_Declare(mbedtls
	GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
	GIT_TAG v3.6.8
	GIT_SHALLOW TRUE
	GIT_SUBMODULES framework
	GIT_CONFIG core.autocrlf=false)
# Mbed TLS and usrsctp take any compiler that simulates MSVC for MSVC and give it MSVC's flags (/W3, /wd4100...),
# which the GNU-style clang the game builds with reads as file names: they see plain clang there (restored after
# libdatachannel).
set(ONLINE_C_SIMULATE_ID "${CMAKE_C_SIMULATE_ID}")
if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
	set(CMAKE_C_SIMULATE_ID "")
endif()
FetchContent_MakeAvailable(mbedtls)
if(NOT TARGET MbedTLS::MbedTLS)
	# Imported, so libdatachannel's install(EXPORT) does not ask for it in an export set.
	add_library(MbedTLS::MbedTLS INTERFACE IMPORTED GLOBAL)
	set_target_properties(MbedTLS::MbedTLS PROPERTIES INTERFACE_LINK_LIBRARIES "mbedtls;mbedx509;mbedcrypto")
endif()

# libdatachannel with its own libjuice, usrsctp and plog; no media (data channels only).
set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
set(NO_MEDIA ON CACHE BOOL "" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(NO_SERVER ON CACHE BOOL "" FORCE) # no TURN server in libjuice
set(PATCH_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/cmake/apply_patch.cmake)
# Every build checks the signalling server's certificate on Windows too (net/trust_store.cpp).
set(LDC_PATCH
	${CMAKE_COMMAND} -DPATCH=${CMAKE_CURRENT_SOURCE_DIR}/patches/libdatachannel-windows-tls-verify.patch -P ${PATCH_SCRIPT})
FetchContent_Declare(libdatachannel
	GIT_REPOSITORY https://github.com/paullouisageneau/libdatachannel.git
	GIT_TAG v0.25.0
	GIT_SHALLOW TRUE
	GIT_SUBMODULES deps/libjuice deps/usrsctp deps/plog deps/json
	GIT_CONFIG core.autocrlf=false
	PATCH_COMMAND ${LDC_PATCH}
	UPDATE_DISCONNECTED TRUE)
FetchContent_MakeAvailable(libdatachannel)
set(CMAKE_C_SIMULATE_ID "${ONLINE_C_SIMULATE_ID}")

# The licences of what this puts into the executable, for the release's licenses folder (release.bat and
# tools/make_linux_release.sh copy <build>/licenses): libdatachannel and libjuice (MPL 2.0, with where their source
# is), usrsctp (BSD), plog and nlohmann/json (MIT), Mbed TLS (Apache 2.0).
foreach(pair
		"${libdatachannel_SOURCE_DIR}/LICENSE|libdatachannel-LICENSE.txt"
		"${libdatachannel_SOURCE_DIR}/deps/libjuice/LICENSE|libjuice-LICENSE.txt"
		"${libdatachannel_SOURCE_DIR}/deps/usrsctp/LICENSE.md|usrsctp-LICENSE.txt"
		"${libdatachannel_SOURCE_DIR}/deps/plog/LICENSE|plog-LICENSE.txt"
		"${libdatachannel_SOURCE_DIR}/deps/json/LICENSE.MIT|nlohmann-json-LICENSE.txt"
		"${mbedtls_SOURCE_DIR}/LICENSE|mbedtls-LICENSE.txt")
	string(REPLACE "|" ";" pair "${pair}")
	list(GET pair 0 from)
	list(GET pair 1 to)
	if(EXISTS "${from}")
		configure_file("${from}" "${CMAKE_BINARY_DIR}/licenses/${to}" COPYONLY)
	else()
		message(WARNING "Online Play: ${from} is missing, so a release's licenses folder will lack it")
	endif()
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/licenses/libdatachannel-SOURCE.txt"
	"libdatachannel v0.25.0 and libjuice, in this program for Online Play, are under the Mozilla Public License 2.0\n"
	"(libdatachannel-LICENSE.txt, libjuice-LICENSE.txt). Their source code:\n"
	"  https://github.com/paullouisageneau/libdatachannel (tag v0.25.0; libjuice is its deps/libjuice)\n"
	"This program's build changes one of libdatachannel's files with online/patches/libdatachannel-windows-tls-verify.patch,\n"
	"in this program's own source code: https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp\n")

# The shared library: signalling client, mesh session, the checks of what peers send.
add_library(recomp_online STATIC
	net/privacy.cpp
	net/signal_client.cpp
	net/session.cpp
	net/trust_store.cpp)
target_include_directories(recomp_online PUBLIC net
	${libdatachannel_SOURCE_DIR}/deps/json/single_include)
target_link_libraries(recomp_online PUBLIC LibDataChannel::LibDataChannelStatic MbedTLS::MbedTLS)
if(WIN32)
	target_link_libraries(recomp_online PRIVATE crypt32)
endif()

# Unit tests of the privacy checks (no network).
add_executable(online_tests tests/privacy_test.cpp)
target_link_libraries(online_tests PRIVATE recomp_online)
