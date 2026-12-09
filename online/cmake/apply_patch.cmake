# Applies one patch in the current directory once: a patch already in place is left alone, so a
# re-run of FetchContent's patch step does nothing. Usage: cmake -DPATCH=<file> -P apply_patch.cmake
# --ignore-whitespace: a clone made with core.autocrlf=true has CRLF line ends.
if(NOT PATCH)
	message(FATAL_ERROR "apply_patch.cmake: no PATCH given")
endif()
execute_process(COMMAND git apply --ignore-whitespace --reverse --check "${PATCH}"
	RESULT_VARIABLE already OUTPUT_QUIET ERROR_QUIET)
if(already EQUAL 0)
	message(STATUS "Patch already applied: ${PATCH}")
	return()
endif()
execute_process(COMMAND git apply --ignore-whitespace "${PATCH}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "Patch does not apply: ${PATCH}")
endif()
message(STATUS "Applied ${PATCH}")
