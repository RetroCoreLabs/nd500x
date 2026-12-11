# SHELL-DUMPS lists the user's dumps and SHELL-DUMP prints the report of one, with a name typed whole
# (SHELL-DUMP is also the beginning of SHELL-DUMPS: before the fix it was AMBIGUOUS COMMAND).
#   cmake -DND500X=<nd500x> -DWORK=<dir> -DDUMP=<ndmonlib's golden dump> -P shell_dump.cmake
file(REMOVE_RECURSE "${WORK}" "${WORK}-DUMPS")
file(MAKE_DIRECTORY "${WORK}/GUEST" "${WORK}/SCRATCH")
file(WRITE "${WORK}/nd500x.ini" "sintran-root = ${WORK}\nuser = GUEST\n")
file(WRITE "${WORK}/USERS.JSON" [[{"users": [
 {"name": "GUEST", "directory_index": 0, "user_index": 9}]}]])
# the dumps lie beside the SINTRAN root, outside the user's area (ndmonlib docs/dump-files.md)
configure_file("${DUMP}" "${WORK}-DUMPS/GUEST/LED-NEW-001.DUMP" COPYONLY)
file(WRITE "${WORK}/in.txt" "SHELL-DUMPS\nSHELL-DUMP LED-NEW-001\nSHELL-DUMP NOT-THERE\nEXIT\n")
execute_process(COMMAND "${ND500X}" --monitor --config "${WORK}/nd500x.ini"
                WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/in.txt"
                OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
foreach(want "LED-NEW-001:DUMP  [0-9]+ bytes  LED-NEW-LONG-NAME.DOM" "Program        LED-NEW-LONG-NAME.DOM"
             "protect violation" "NO SUCH FILE NAME")
    if(NOT out MATCHES "${want}")
        message(FATAL_ERROR "not there: ${want}\n${out}\n${err}")
    endif()
endforeach()
if(out MATCHES "AMBIGUOUS")
    message(FATAL_ERROR "${out}")
endif()
file(REMOVE_RECURSE "${WORK}" "${WORK}-DUMPS")
