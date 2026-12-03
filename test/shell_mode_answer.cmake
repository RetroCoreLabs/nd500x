# In a MODE job a question of HELP or MODE is answered by the job's next line, not from the keyboard
# (SINTRAN III on lane 2: HELP DATCL printed OUTPUT FILE: and took the next line; nd-lang
# docs/measurements/sintran-command-lines-2026-12-02.md section 3). Standard input has only MODE and
# EXIT lines: before the fix the first EXIT was taken as the answer. The lines have their @ and end
# in CR, or CR LF (the LF is left out), as SINTRAN III takes them.
#   cmake -DND500X=<nd500x> -DWORK=<dir> -P shell_mode_answer.cmake
if(NOT DEFINED ND500X OR NOT DEFINED WORK)
    message(FATAL_ERROR "ND500X and WORK must be defined")
endif()
string(ASCII 13 CR)
foreach(eol "${CR}" "${CR}\n")
    file(REMOVE_RECURSE "${WORK}")
    file(MAKE_DIRECTORY "${WORK}/SYSTEM" "${WORK}/GUEST" "${WORK}/SCRATCH")
    file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = GUEST\n")
    file(WRITE "${WORK}/GUEST/ABCDEF.DATA" "HELLO")
    file(WRITE "${WORK}/USERS.JSON" [[{"users": [
 {"name": "SYSTEM", "directory_index": 0, "user_index": 0},
 {"name": "GUEST", "directory_index": 0, "user_index": 9}]}]])
    # the command on the line, the output file on the next; then a command
    file(WRITE "${WORK}/GUEST/M1.MODE" "@HELP DATCL${eol}TERMINAL${eol}@LIST-USERS ,TERMINAL${eol}")
    file(WRITE "${WORK}/in.txt" "MODE M1,TERMINAL\nEXIT\n")
    execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                    WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                    OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    if(NOT out MATCHES "OUTPUT FILE: TERMINAL" OR NOT out MATCHES "          DATCL")
        message(FATAL_ERROR "the next line of the MODE file did not answer OUTPUT FILE:\n${out}\n${err}")
    endif()
    if(NOT out MATCHES "@LIST-USERS ,TERMINAL")
        message(FATAL_ERROR "the command after the answer did not run:\n${out}\n${err}")
    endif()
    # the file ends before the answer: the command is not carried out (said by name), EXIT is the keyboard's
    file(WRITE "${WORK}/GUEST/M2.MODE" "@HELP DATCL${eol}")
    file(WRITE "${WORK}/in.txt" "MODE M2,TERMINAL\nEXIT\n")
    execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                    WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                    OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    if(out MATCHES "          DATCL" OR NOT out MATCHES "not carried out")
        message(FATAL_ERROR "a MODE file that ended answered the question:\n${out}\n${err}")
    endif()
    if(NOT out MATCHES "@EXIT")
        message(FATAL_ERROR "the keyboard's EXIT was taken as the answer:\n${out}\n${err}")
    endif()
    # a line without @ aborts the job; the output goes to the file, the job's lines echoed there
    file(WRITE "${WORK}/GUEST/M3.MODE" "@CC X${eol}@LIST-USERS ,TERMINAL${eol}LIST-USERS${eol}@CC NOT RUN${eol}")
    file(WRITE "${WORK}/in.txt" "MODE M3,\"OUT3\"\nEXIT\n")
    execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                    WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                    OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    file(READ "${WORK}/GUEST/OUT3.SYMB" job)
    if(NOT job MATCHES "@LIST-USERS ,TERMINAL" OR NOT job MATCHES "USER 9 : PACK-ONE:GUEST"
       OR NOT job MATCHES "ILLEGAL COMMAND" OR NOT job MATCHES "BATCH JOB ABORTED" OR job MATCHES "NOT RUN")
        message(FATAL_ERROR "the job in OUT3:SYMB is not as SINTRAN III writes it:\n${job}\n${out}\n${err}")
    endif()
    if(out MATCHES "USER 9")
        message(FATAL_ERROR "the job's output went to the terminal, not the file:\n${out}")
    endif()
endforeach()
file(REMOVE_RECURSE "${WORK}")
