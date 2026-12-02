cmake_minimum_required(VERSION 3.16)

# nd500_mon: the CPU's monitor calls answered by ndmonlib (the glue). It was
# src/cpu/nd500_mon_sintran.c inside nd500_cpu until 2026-12-01; now nd500_cpu
# holds no ndmonlib code and whoever creates a CPU gives it this handler
# (docs/RUN-PROGRAM-LIBRARY.md). Built only with ND500X_WITH_NDMON.
add_library(nd500_mon nd500_mon_glue.c)
target_link_libraries(nd500_mon PRIVATE nd500x_warnings)   # house C standard, Tier A
target_include_directories(nd500_mon PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(nd500_mon PUBLIC nd500_cpu nd500_machine mon)

# nd500_run: run one :DOM to its end on a given console and session, as a
# library call - for sintranx and for the nd500x shell (nd500_run.h).
add_library(nd500_run nd500_run.c nd500_dump.c nd500_dump_load.c)
# the commit a dump names (VERS block); taken when CMake is run
execute_process(COMMAND git -C ${CMAKE_CURRENT_LIST_DIR} describe --always --dirty
                OUTPUT_VARIABLE _nd500x_commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(_nd500x_commit)
    set_source_files_properties(nd500_dump.c PROPERTIES COMPILE_DEFINITIONS ND500X_COMMIT="${_nd500x_commit}")
endif()
target_link_libraries(nd500_run PRIVATE nd500x_warnings)
target_include_directories(nd500_run PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(nd500_run PUBLIC nd500_disasm nd500_mon nd500_ndlib nd500_machine nd500_cpu mon)

add_library(nd500::mon ALIAS nd500_mon)
add_library(nd500::run ALIAS nd500_run)
