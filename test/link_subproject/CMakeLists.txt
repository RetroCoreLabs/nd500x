# A parent project that uses nd500x the way sintranx does: its own `mon` target (ndmonlib),
# nd500x added below it with the debugger off, and an executable that calls
# nd500_run_machine_start and nd500_run_program, linked against nd500_run alone. Built by the
# ctest link_subproject (test/CMakeLists.txt). Until 2026-12-01 this did not link: the DOM
# loader (nd500_ndlib) called nd500_debugger_register_domain in the debugger library.
cmake_minimum_required(VERSION 3.16)
project(nd500x_link_subproject C)

if(NOT ND500X_DIR)
    message(FATAL_ERROR "ND500X_DIR: the nd500x checkout")
endif()
if(NOT NDMONLIB_DIR)
    set(NDMONLIB_DIR ${ND500X_DIR}/external/ndmonlib)
endif()

set(NDMONLIB_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${NDMONLIB_DIR} ndmonlib EXCLUDE_FROM_ALL)
set(DEBUGGER_ENABLED OFF CACHE BOOL "" FORCE)
set(ND500X_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${ND500X_DIR} nd500x EXCLUDE_FROM_ALL)

add_executable(link_subproject main.c)
target_link_libraries(link_subproject PRIVATE nd500_run)
