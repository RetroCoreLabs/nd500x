# The bytes after a command line stay for the program that line starts. The ND Linker reads
# every byte waiting on standard input (it asks how many wait); the shell takes them back and
# runs the next line. The rest must go back to the next program: before, the second
# LINKER-B01 found the input ended, its first read gave 316B (TERMINAL LINE IS NOT CONNECTED)
# and it printed its prompt for ever.
#   cmake -DND500X=<nd500x> -DSYSTEM=<SYSTEM folder with LINKER-B01.DOM> -DUSERS=<USERS.JSON> -DWORK=<dir> -P shell_typeahead_linker.cmake
if(NOT DEFINED ND500X OR NOT DEFINED SYSTEM OR NOT DEFINED USERS OR NOT DEFINED WORK)
    message(FATAL_ERROR "ND500X, SYSTEM, USERS and WORK must be defined")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/GUEST" "${WORK}/SCRATCH")
file(CREATE_LINK "${SYSTEM}" "${WORK}/SYSTEM" SYMBOLIC)
file(COPY "${USERS}" DESTINATION "${WORK}")
file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = GUEST\n")
file(WRITE "${WORK}/in.txt" "LINKER-B01\nEXIT\nLINKER-B01\nEXIT\n")
execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                WORKING_DIRECTORY "${WORK}"
                INPUT_FILE "${WORK}/in.txt"
                OUTPUT_VARIABLE out ERROR_VARIABLE err
                TIMEOUT 60)
file(REMOVE "${WORK}/SYSTEM")
file(REMOVE_RECURSE "${WORK}")
string(REGEX MATCHALL "program exited \\(107060 instructions\\)" ends "${out}")
list(LENGTH ends n)
if(NOT n EQUAL 2)
    string(SUBSTRING "${out}" 0 3000 head)
    message(FATAL_ERROR "want both LINKER-B01 runs to end at EXIT (107060 instructions each), got ${n}:\n${head}")
endif()