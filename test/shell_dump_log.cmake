# A program that a fault ends leaves a dump; the shell names the dump in the log (standard error,
# the house logger), never in the program's output on standard output: the real SINTRAN III
# prints no such line, and tools that compare a program's output with the real one take the
# lines between "-- NAME placed" and "-- program exited" from standard output.
#   cmake -DND500X=<nd500x> -DMAKEDOM=<test_run_dump> -DWORK=<dir> -P shell_dump_log.cmake
file(REMOVE_RECURSE "${WORK}" "${WORK}-DUMPS")
file(MAKE_DIRECTORY "${WORK}/GUEST" "${WORK}/SCRATCH")
file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = GUEST\n")
file(WRITE "${WORK}/USERS.JSON" [[{"users": [
 {"name": "GUEST", "directory_index": 0, "user_index": 9}]}]])
execute_process(COMMAND "${MAKEDOM}" --make-domains "${WORK}/GUEST" RESULT_VARIABLE made)
if(NOT made EQUAL 0)
    message(FATAL_ERROR "could not write the test domains")
endif()
file(WRITE "${WORK}/in.txt" "RECOVER-DOMAIN FAULT\nEXIT\n")
execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
if(NOT out MATCHES "-- program exited")
    message(FATAL_ERROR "FAULT did not run to its end:\n${out}\n${err}")
endif()
if(out MATCHES "-- dump " OR out MATCHES "-- no dump")
    message(FATAL_ERROR "the dump is named in the program output (standard output):\n${out}")
endif()
if(NOT err MATCHES "dump FAULT-001:DUMP")
    message(FATAL_ERROR "the dump is not named in the log (standard error):\n${out}\n${err}")
endif()
# the dump folder beside the SINTRAN root, outside the user's area (ndmonlib docs/dump-files.md)
if(NOT EXISTS "${WORK}-DUMPS/GUEST/FAULT-001.DUMP" OR EXISTS "${WORK}/GUEST/FAULT-001.DUMP")
    file(GLOB left "${WORK}-DUMPS/GUEST/*" "${WORK}/GUEST/*")
    message(FATAL_ERROR "no dump file written: ${left}")
endif()
file(REMOVE_RECURSE "${WORK}" "${WORK}-DUMPS")
