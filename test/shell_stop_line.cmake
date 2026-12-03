# A program that a fault ends while its output stands mid-line: the shell's "[STOP] ..." text is
# a line of its own, and the lines between "-- NAME placed" and "-- program exited", with the
# [STOP] line taken out, are what nd500x printed before the stop text existed (before 220047b):
# the program's bytes, then one line end. ONEFAULT writes "1" with no line end, then traps.
#   cmake -DND500X=<nd500x> -DMAKEDOM=<test_run_dump> -DWORK=<dir> -P shell_stop_line.cmake
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/GUEST" "${WORK}/SCRATCH")
file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = GUEST\n")
file(WRITE "${WORK}/USERS.JSON" [[{"users": [
 {"name": "GUEST", "directory_index": 0, "user_index": 9}]}]])
execute_process(COMMAND "${MAKEDOM}" --make-domains "${WORK}/GUEST" RESULT_VARIABLE made)
if(NOT made EQUAL 0)
    message(FATAL_ERROR "could not write the test domains")
endif()
file(WRITE "${WORK}/in.txt" "RECOVER-DOMAIN ONEFAULT\nEXIT\n")
execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
string(REPLACE "\r" "" out "${out}")
string(REGEX MATCH "-- ONEFAULT placed[^\n]*\n(.*)-- program exited" whole "${out}")
if(NOT whole)
    message(FATAL_ERROR "ONEFAULT did not run to its end:\n${out}\n${err}")
endif()
set(run "${CMAKE_MATCH_1}")
if(NOT run MATCHES "(^|\n)\\[STOP\\] protection violation[^\n]*\n")
    message(FATAL_ERROR "the [STOP] text is not a line of its own:\n[${run}]")
endif()
string(REGEX REPLACE "(^|\n)\\[STOP\\] [^\n]*\n" "\\1" kept "${run}")
if(NOT kept STREQUAL "1\n")
    message(FATAL_ERROR "the program output with the [STOP] line taken out is not \"1\" and one line end:\n[${kept}]\nwhole:\n[${run}]")
endif()
file(REMOVE_RECURSE "${WORK}")
