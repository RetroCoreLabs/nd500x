# run_mon_thread_list: every ndmonlib function the nd500x libraries call must be in the --wrap
# list of test_run_mon_thread (test/CMakeLists.txt, RUN_MON_THREAD_WRAPS); otherwise that test
# could not see a call made on the wrong thread. cJSON (built into the same library) holds no
# SINTRAN state and is left out.
string(REPLACE "," ";" _libs "${LIBS}")
string(REPLACE "," ";" _wraps "${WRAPS}")
execute_process(COMMAND ${NM} -g --defined-only ${MON_LIB} OUTPUT_VARIABLE _defs)
string(REGEX MATCHALL "[0-9a-fA-F]+ T [A-Za-z_0-9]+" _deflines "${_defs}")
set(_mon "")
foreach(_l IN LISTS _deflines)
    string(REGEX REPLACE ".* T " "" _n "${_l}")
    list(APPEND _mon ${_n})
endforeach()
set(_missing "")
foreach(_lib IN LISTS _libs)
    execute_process(COMMAND ${NM} -u ${_lib} OUTPUT_VARIABLE _und)
    string(REGEX MATCHALL "U [A-Za-z_0-9]+" _ulines "${_und}")
    foreach(_l IN LISTS _ulines)
        string(REGEX REPLACE "^U " "" _n "${_l}")
        # the CPU's part of a dump and its bytes: these touch the dump only, no SINTRAN state
        # (ndmonlib mon_dump.h), and are made on the thread that ran the CPU; the reader
        # (mon_dump_file_*) touches only the bytes it is given
        if(_n MATCHES "^cJSON_|^mon_dump_(new|free|say|set|register|frame|last_address|binary|not_made|memory|page|assemble|file_open|file_next|file_find)$")
            continue()
        endif()
        list(FIND _mon ${_n} _in_mon)
        list(FIND _wraps ${_n} _in_wraps)
        if(_in_mon GREATER -1 AND _in_wraps EQUAL -1)
            list(APPEND _missing ${_n})
        endif()
    endforeach()
endforeach()
if(_missing)
    list(REMOVE_DUPLICATES _missing)
    message(FATAL_ERROR "ndmonlib functions called by the nd500x libraries and not wrapped in test_run_mon_thread: ${_missing}")
endif()
message(STATUS "every ndmonlib function the nd500x libraries call is wrapped")
