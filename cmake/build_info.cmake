# mechassault-recomp: writes build_info.h at every build, touching it only when it changes: the version from VERSION,
# the commit (+ for changes not committed) and git describe as people read it ("v0.5.1+3 (abc1234)", the tag alone on
# a tagged commit, * for changes not committed, empty outside git).
# cmake -DROOT=<repo> -DOUT=<header> -P cmake/build_info.cmake
file(READ "${ROOT}/VERSION" version)
string(STRIP "${version}" version)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE commit
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git status --porcelain --untracked-files=no WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE dirty
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
# a source copy without git (the native Linux build's container): build_describe.txt beside VERSION, written from git by
# whoever copied the sources (the commit on line 1, git describe --tags --long --always on line 2), so a Windows and a
# Linux build of the same commit name themselves the same way
if(NOT commit AND EXISTS "${ROOT}/build_describe.txt")
    file(STRINGS "${ROOT}/build_describe.txt" lines)
    list(GET lines 0 commit)
    list(GET lines 1 describe_file)
endif()
if(NOT commit)
    set(commit "local")
elseif(dirty)
    set(commit "${commit}+")
endif()
execute_process(COMMAND git describe --tags --long --always WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE describe
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT describe AND describe_file)
    set(describe "${describe_file}")
endif()
set(pretty "")
if(describe MATCHES "^(.+)-([0-9]+)-g([0-9a-f]+)$")
    if(CMAKE_MATCH_2 STREQUAL "0")
        set(pretty "${CMAKE_MATCH_1}")
    else()
        set(pretty "${CMAKE_MATCH_1}+${CMAKE_MATCH_2} (${CMAKE_MATCH_3})")
    endif()
elseif(describe)
    set(pretty "${describe}")
endif()
if(pretty AND dirty)
    set(pretty "${pretty}*")
endif()
set(text "#pragma once\n#define MECHASSAULT_VERSION \"${version}\"\n#define MECHASSAULT_COMMIT \"${commit}\"\n#define MECHASSAULT_DESCRIBE \"${pretty}\"\n")
if(EXISTS "${OUT}")
    file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL text)
    file(WRITE "${OUT}" "${text}")
endif()
