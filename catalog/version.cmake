# Which commit of the Toolbox this program was built from, for the log of a fall: cmake -DSOURCE=... -DOUT=... -P version.cmake
# "+" behind it: the source of the catalogue had changes that were not committed. The header is written only when it says something else.
execute_process(COMMAND git -C "${SOURCE}" rev-parse --short HEAD OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT commit)
    set(commit "of no known commit")
else()
    execute_process(COMMAND git -C "${SOURCE}" status --porcelain -- . OUTPUT_VARIABLE changes ERROR_QUIET)
    if(changes)
        string(APPEND commit "+")
    endif()
endif()
file(CONFIGURE OUTPUT "${OUT}" CONTENT "#pragma once\n#define CATALOG_VERSION \"${commit}\"\n")
