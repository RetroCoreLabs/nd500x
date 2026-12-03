# The bytes a program's ESCAPE poll read from standard input and no program took are the
# start of the next command line; the shell must run AND echo the whole line.
# Before the fix the line ran but showed as "@ILES" (CPU-STAT then FILES) or "@XIT".
#   cmake -DND500X=<nd500x> -DDOM=<CPU-STAT.DOM> -DUSERS=<USERS.JSON> -DWORK=<dir> -P shell_typeahead.cmake
# USERS: the USERS.JSON of the root CPU-STAT comes from (143B needs the user index).
# CPU-STAT does no input call and runs long enough (34534 instructions) for the poll
# (every 0x4000 steps) to read the F of FILES while it runs.
if(NOT DEFINED ND500X OR NOT DEFINED DOM OR NOT DEFINED USERS OR NOT DEFINED WORK)
    message(FATAL_ERROR "ND500X, DOM, USERS and WORK must be defined")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/SYSTEM" "${WORK}/GUEST" "${WORK}/SCRATCH")
file(COPY "${DOM}" DESTINATION "${WORK}/SYSTEM")
file(COPY "${USERS}" DESTINATION "${WORK}")
# CPU-STAT calls 114B, which needs the ND-500 instructions a second (no default in nd500x)
file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = GUEST\ncpu-instructions-per-second = 1000000\n")
file(WRITE "${WORK}/in.txt" "CPU-STAT\nFILES\nEXIT\n")
execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                WORKING_DIRECTORY "${WORK}"
                INPUT_FILE "${WORK}/in.txt"
                OUTPUT_VARIABLE out ERROR_VARIABLE err
                TIMEOUT 60)
string(FIND "${out}" "program exited (34534 instructions)" ran)
if(ran EQUAL -1)
    message(FATAL_ERROR "CPU-STAT did not run as expected:\n${out}\n${err}")
endif()
string(FIND "${out}" "@FILES" whole)
if(whole EQUAL -1)
    message(FATAL_ERROR "the command after CPU-STAT was not echoed whole (want @FILES):\n${out}")
endif()
file(REMOVE_RECURSE "${WORK}")