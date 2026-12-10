# Online Play's shared networking (README.md): the transport and signalling client the recomps link,
# and the local tools that test it. Its own project, so the game's build is untouched until the
# runtime takes it in.
#
#   cmake -S online -B out/online -G Ninja -DCMAKE_BUILD_TYPE=Release
#         -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link
#   cmake --build out/online --target online_tests online_peer online_probe local_turn
#
# ONLINE_STOCK_LIBJUICE=ON builds against libjuice without the relay-only patch: only the leak
# test's negative control uses that build.
cmake_minimum_required(VERSION 3.25)
project(recomp_online C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(ONLINE_STOCK_LIBJUICE "Build without the relay-only libjuice patch (negative control)" OFF)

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
set(NO_SERVER OFF CACHE BOOL "" FORCE) # libjuice's TURN server: tools/local_turn.cpp
set(PATCH_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/cmake/apply_patch.cmake)
# Every build checks the signalling server's certificate on Windows too (net/trust_store.cpp).
set(LDC_PATCH
	${CMAKE_COMMAND} -DPATCH=${CMAKE_CURRENT_SOURCE_DIR}/patches/libdatachannel-windows-tls-verify.patch -P ${PATCH_SCRIPT})
if(NOT ONLINE_STOCK_LIBJUICE)
	list(APPEND LDC_PATCH
		COMMAND ${CMAKE_COMMAND} -DPATCH=${CMAKE_CURRENT_SOURCE_DIR}/patches/libjuice-relay-policy.patch -P ${PATCH_SCRIPT}
		COMMAND ${CMAKE_COMMAND} -DPATCH=${CMAKE_CURRENT_SOURCE_DIR}/patches/libdatachannel-relay-policy.patch -P ${PATCH_SCRIPT})
endif()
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
if(ONLINE_STOCK_LIBJUICE)
	set(ONLINE_RELAY_POLICY 0)
else()
	set(ONLINE_RELAY_POLICY 1)
endif()

# The shared library: signalling client, mesh session, privacy checks.
add_library(recomp_online STATIC
	net/privacy.cpp
	net/relay_seal.cpp
	net/signal_client.cpp
	net/session.cpp
	net/trust_store.cpp)
target_include_directories(recomp_online PUBLIC net
	${libdatachannel_SOURCE_DIR}/deps/json/single_include)
target_compile_definitions(recomp_online PUBLIC ONLINE_RELAY_POLICY=${ONLINE_RELAY_POLICY})
target_link_libraries(recomp_online PUBLIC LibDataChannel::LibDataChannelStatic MbedTLS::MbedTLS)
if(WIN32)
	target_link_libraries(recomp_online PRIVATE crypt32)
endif()

# Tools (tools/README.md).
add_executable(online_peer tools/online_peer.cpp)
target_link_libraries(online_peer PRIVATE recomp_online)

add_executable(online_probe tools/online_probe.cpp)
target_link_libraries(online_probe PRIVATE recomp_online)
if(WIN32)
	target_link_libraries(online_probe PRIVATE ws2_32)
endif()

add_executable(local_turn tools/local_turn.cpp)
target_include_directories(local_turn PRIVATE ${libdatachannel_SOURCE_DIR}/deps/libjuice/include
	${libdatachannel_SOURCE_DIR}/deps/json/single_include)
target_link_libraries(local_turn PRIVATE LibJuice::LibJuiceStatic)
if(WIN32)
	target_link_libraries(local_turn PRIVATE ws2_32)
endif()

# Unit tests of the privacy checks (no network).
add_executable(online_tests tests/privacy_test.cpp)
target_link_libraries(online_tests PRIVATE recomp_online)
add_executable(relay_seal_tests tests/relay_seal_test.cpp)
target_link_libraries(relay_seal_tests PRIVATE recomp_online)
