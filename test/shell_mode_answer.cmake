# In a MODE file the questions of LIST-FILES and COPY-FILE are answered by the file's next lines,
# not from the keyboard. Standard input has only MODE and EXIT lines: before the fix the first EXIT
# was taken as the answer.
#   cmake -DND500X=<nd500x> -DWORK=<dir> -P shell_mode_answer.cmake
if(NOT DEFINED ND500X OR NOT DEFINED WORK)
    message(FATAL_ERROR "ND500X and WORK must be defined")
endif()
string(ASCII 13 CR)
foreach(eol "\n" "${CR}\n")
    file(REMOVE_RECURSE "${WORK}")
    file(MAKE_DIRECTORY "${WORK}/SYSTEM" "${WORK}/GUEST" "${WORK}/SCRATCH")
    file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = GUEST\n")
    file(WRITE "${WORK}/GUEST/ABCDEF.DATA" "HELLO")
    file(WRITE "${WORK}/USERS.JSON" [[{"users": [
 {"name": "SYSTEM", "directory_index": 0, "user_index": 0},
 {"name": "GUEST", "directory_index": 0, "user_index": 9}]}]])
    # the file name on the line, the output file on the next (empty: the terminal); then a command
    file(WRITE "${WORK}/GUEST/M1.MODE" "LIST-FILES ABC${eol}${eol}LIST-USERS ,TERMINAL${eol}")
    file(WRITE "${WORK}/in.txt" "MODE M1\nEXIT\n")
    execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                    WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                    OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    if(NOT out MATCHES "ABCDEF:DATA")
        message(FATAL_ERROR "the empty line of the MODE file did not answer OUTPUT FILE:\n${out}\n${err}")
    endif()
    if(NOT out MATCHES "@LIST-USERS ,TERMINAL")
        message(FATAL_ERROR "the command after the answer did not run:\n${out}\n${err}")
    endif()
    # the file ends before the answer: the command is not carried out, EXIT is the keyboard's
    file(WRITE "${WORK}/GUEST/M2.MODE" "LIST-FILES ABC${eol}")
    file(WRITE "${WORK}/in.txt" "MODE M2\nEXIT\n")
    execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                    WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                    OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    if(out MATCHES "ABCDEF:DATA")
        message(FATAL_ERROR "a MODE file that ended answered the question:\n${out}\n${err}")
    endif()
    if(NOT out MATCHES "@EXIT")
        message(FATAL_ERROR "the keyboard's EXIT was taken as the answer:\n${out}\n${err}")
    endif()
endforeach()
file(REMOVE_RECURSE "${WORK}")
