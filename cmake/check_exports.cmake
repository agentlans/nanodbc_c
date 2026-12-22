# Verifies that a shared nanodbc_c library exports only nODBC_* symbols.
# Usage: cmake -DNM=/usr/bin/nm -DLIB=/path/libnanodbc_c.so -P check_exports.cmake

execute_process(
    COMMAND "${NM}" -D --defined-only "${LIB}"
    OUTPUT_VARIABLE _symbols
    RESULT_VARIABLE _rc
)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "nm failed on ${LIB} (exit ${_rc})")
endif()

string(REPLACE "\n" ";" _lines "${_symbols}")
set(_leaked "")
foreach(_line IN LISTS _lines)
    # "<address> <type> <name>"; only code/data symbols matter.
    if(_line MATCHES "^[0-9a-fA-F]* +([TWVBDRSu]) +(.+)$")
        set(_name "${CMAKE_MATCH_2}")
        if(NOT _name MATCHES "^nODBC_")
            list(APPEND _leaked "${_name}")
        endif()
    endif()
endforeach()

if(_leaked)
    list(JOIN _leaked "\n  " _pretty)
    message(FATAL_ERROR "Leaked symbols in ${LIB}:\n  ${_pretty}")
endif()
message(STATUS "Symbol export check passed: only nODBC_* symbols exported")
