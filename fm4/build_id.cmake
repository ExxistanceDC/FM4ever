# Writes fm4ever_build_id.h (FM4EVER_BUILD_ID): the short git commit of the code built, with
# "-modified" when fm4\, renderer\, setup\, sdk\ or patches\ differ from it; "unknown" without git.
# Run at every build by the fm4_build_id target; the header is rewritten only when the id changes, so
# only the few files that include it are compiled again.
#   cmake -DGIT=<git> -DREPO=<repository root> -DOUT=<header> -P build_id.cmake
set(id "unknown")
if(GIT)
    execute_process(COMMAND "${GIT}" -C "${REPO}" rev-parse --short=7 HEAD
        OUTPUT_VARIABLE head RESULT_VARIABLE rc OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(rc EQUAL 0 AND head)
        set(id "${head}")
        execute_process(COMMAND "${GIT}" -C "${REPO}" status --porcelain --untracked-files=no
            -- fm4 renderer setup sdk patches
            OUTPUT_VARIABLE dirty ERROR_QUIET)
        if(dirty)
            string(APPEND id "-modified")
        endif()
    endif()
endif()
file(WRITE "${OUT}.tmp"
    "// Written by fm4\\build_id.cmake at every build.\n#pragma once\n#define FM4EVER_BUILD_ID \"${id}\"\n")
file(COPY_FILE "${OUT}.tmp" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUT}.tmp")
