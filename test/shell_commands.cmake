# The SINTRAN III commands of the shell are ndmonlib's (mon_command_line.h), with the questions and
# texts measured on lane 2 (nd-lang docs/measurements/sintran-command-lines-2026-12-02.md).
#   cmake -DND500X=<nd500x> -DWORK=<dir> -P shell_commands.cmake
if(NOT DEFINED ND500X OR NOT DEFINED WORK)
    message(FATAL_ERROR "ND500X and WORK must be defined")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/SYSTEM" "${WORK}/LANE2" "${WORK}/SCRATCH")
file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = LANE2\n")
file(WRITE "${WORK}/USERS.JSON" [[{"users": [
 {"name": "SYSTEM", "directory_index": 0, "user_index": 0, "ndfs": {"pages_reserved": 100, "pages_used": 0}},
 {"name": "LANE2", "directory_index": 0, "user_index": 9, "ndfs": {"pages_reserved": 100, "pages_used": 0}}]}]])

# One run of the shell with `lines` typed; `out` has no CR.
function(shell lines)
    file(WRITE "${WORK}/in.txt" "${lines}EXIT\n")
    execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                    WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                    OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60 RESULT_VARIABLE rc)
    string(ASCII 13 CR)
    string(REPLACE "${CR}" "" out "${out}")
    set(out "${out}" PARENT_SCOPE)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "exit status ${rc}\n${out}\n${err}")
    endif()
endfunction()

set(bad 0)
function(expect what text)
    string(FIND "${out}" "${text}" at)
    if(at EQUAL -1)
        message("FAIL: ${what}: no \"${text}\" in\n${out}")
        set(bad 1 PARENT_SCOPE)
    else()
        message("PASS: ${what}")
    endif()
endfunction()

shell("CREATE-FILE A:DATA,0\nCREATE-FILE B:DATA\n0\nCREATE-FILE C:DATA\nX\n")
expect("CREATE-FILE asks for the pages and prints nothing" "@CREATE-FILE A:DATA,0\n@CREATE-FILE B:DATA\nNUMBER OF PAGES: ")
expect("a page count that is no number" "\nNOT DECIMAL NUMBER\n")
shell("RENAME-FILE A:DATA,D:DATA\nLIST-FILES ,TERMINAL\n")
expect("RENAME-FILE, LIST-FILES" "@RENAME-FILE A:DATA,D:DATA\n@LIST-FILES ,TERMINAL
FILE 0 : (PACK-ONE:LANE2)D:DATA;1\nFILE 1 : (PACK-ONE:LANE2)B:DATA;1\n")
shell("LIST-USERS ,TERMINAL\nCREATE-USER ZZ\n")
expect("LIST-USERS" "@LIST-USERS ,TERMINAL
USER 0 : PACK-ONE:SYSTEM\nUSER 9 : PACK-ONE:LANE2\n")
expect("CREATE-USER by another than SYSTEM" "YOU ARE NOT AUTHORIZED TO DO THIS")
# INIT-ACCOUNTING is a SYSTEM command: for LANE2 (class 0) SINTRAN III answers PROTECTED COMMAND
# after the lookup and before anything else (lane 2, ndmonlib BUGS M61). LIST-DEFAULT-SUBSYSTEM is a
# command the shell does not carry out. LIST-RT-DESCRIPTION of a name no RT program has answers
# ILLEGAL PARAMETER (lane 2, nd-lang docs/measurements/rt-commands-lane2-2026-12-06.md section 1).
shell("RECOVER FOO\nINIT-ACCOUNTING\nLIST-DEFAULT-SUBSYSTEM\nLIST-RT-DESCRIPTION XYZ\n")
expect("RECOVER: the hint" "or with RECOVER-DOMAIN")
expect("a SYSTEM command as a class-0 user: PROTECTED COMMAND" "@INIT-ACCOUNTING\n\nPROTECTED COMMAND\n")
expect("a SINTRAN III command the shell has not stops by name" "LIST-DEFAULT-SUBSYSTEM: not carried out")
expect("LIST-RT-DESCRIPTION of an unknown name" "@LIST-RT-DESCRIPTION XYZ\n\nILLEGAL PARAMETER\n")
shell("SET-TERMINAL-TYPE,,53\nGET-TERMINAL-TYPE ,\n")
expect("GET-TERMINAL-TYPE" "\nTERMINAL TYPE:      53\n")
shell("HELP CREATE-F,TERMINAL\n")
expect("HELP: SINTRAN III's list" "          CREATE-FRIEND\n          CREATE-FILE\n")
expect("HELP: the shell's own commands" "nd500x's own commands:\n  LOGIN <user>")
shell("CC RECOVER\nLI-FI B,TERMINAL\n")
expect("CC" "@CC RECOVER\n\n@LI-FI")
expect("a short form" "(PACK-ONE:LANE2)B:DATA;1")
file(REMOVE_RECURSE "${WORK}")
if(bad)
    message(FATAL_ERROR "shell_commands failed")
endif()
