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
# The terminal type is set first. With none set, 16B answers 0 as on SINTRAN after a boot
# (ndmonlib M24, measured on lane 2), and LINKER-B01 then asks "What is your terminal type?"
# and reads the typed-ahead lines as answers. ",93" = own terminal, type 93.
file(WRITE "${WORK}/in.txt" "SET-TERMINAL-TYPE ,93\nLINKER-B01\nEXIT\nLINKER-B01\nEXIT\n")
execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                WORKING_DIRECTORY "${WORK}"
                INPUT_FILE "${WORK}/in.txt"
                OUTPUT_VARIABLE out ERROR_VARIABLE err
                TIMEOUT 60)
file(REMOVE "${WORK}/SYSTEM")
file(REMOVE_RECURSE "${WORK}")
# What is checked is what the typed-ahead bytes do, not an instruction count: the linker
# prints the date and time on its banner, so its count moves with the host clock (measured
# with ND500X_PIN_CLOCK: 107060 on 2 December 1996 12:00, 107046 on 3 December 00:00,
# 107075 on 15 January 1990 12:00).
# Each LINKER-B01 must read its EXIT from the typed-ahead input (the linker echoes the
# command after its NDL(ADV): prompt) and end normally; neither may see the input ended.
# The linker's screen escapes hold ';', CMake's list separator: replace it before matching.
string(REPLACE ";" "," out "${out}")
# The linker echoes the command it read after a cursor move (ESC [ 6 ; 11 H) and ends the
# line; execute_process gives that line end as LF alone. "HEXIT\n" is that echo.
string(REGEX MATCHALL "HEXIT\n" exits "${out}")
list(LENGTH exits nexit)
string(REGEX MATCHALL "-- program exited \\([0-9]+ instructions\\) --" ends "${out}")
list(LENGTH ends nend)
string(FIND "${out}" "NOT CONNECTED" notconn)
if(NOT nexit EQUAL 2 OR NOT nend EQUAL 2 OR NOT notconn EQUAL -1)
    string(SUBSTRING "${out}" 0 3000 head)
    message(FATAL_ERROR "want both LINKER-B01 runs to read EXIT and end, got ${nexit} EXIT read, ${nend} ends, NOT CONNECTED at ${notconn}:\n${head}")
endif()