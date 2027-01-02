cmake_minimum_required(VERSION 3.16)

add_executable(disasm_tests
    disasm_tests.c
)
target_link_libraries(disasm_tests PRIVATE nd500_machine nd500_cpu nd500_ndlib)

add_executable(test_mmu_translation
    test_mmu_translation.c
)
target_link_libraries(test_mmu_translation PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_mmu_separate_id
    test_mmu_separate_id.c
)
target_link_libraries(test_mmu_separate_id PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_source_mapping
    test_source_mapping.c
)
target_link_libraries(test_source_mapping PRIVATE nd500_ndlib nd500_machine)

# Tape record layer. Links only nd500_cpu: nd500_tape.c is deliberately free of
# machine/CPU dependencies so the format logic can be tested on its own.
add_executable(test_tape
    test_tape.c
)
target_link_libraries(test_tape PRIVATE nd500_cpu)

# XMSG ring discipline. Links only nd500_cpu because nd500_xring.c is free of
# CPU and machine dependencies on purpose - the rules are checkable against a
# plain byte array, and every way of getting them wrong is invisible inside a
# booting guest.
add_executable(test_xring
    test_xring.c
)
target_link_libraries(test_xring PRIVATE nd500_cpu)

# The XMSG SERVER - what gets answered, and how. Split from the ring tests
# because nd500_xmsg_service_mem() takes the same bare byte accessor and has no
# CPU in it either: the hang it guards against (a response whose func does not
# match its command) is completely silent inside a running guest.
add_executable(test_xmsg
    test_xmsg.c
)
target_link_libraries(test_xmsg PRIVATE nd500_cpu)

# The RETH wire format nd500x speaks to a RetroCore ethernet relay. Every
# constant in it is a claim about somebody else's code, and a wrong one gives a
# link that connects, says hello and then silently carries nothing.
add_executable(test_ethhub
    test_ethhub.c
)
target_link_libraries(test_ethhub PRIVATE nd500_cpu)

add_executable(test_riom
    test_riom.c
)
target_link_libraries(test_riom PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_lget_instruction
    test_lget_instruction.c
)
target_link_libraries(test_lget_instruction PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# DAP adapter unit tests (only when libdap is part of the build)
if(TARGET dap_objects)
    add_executable(test_dap_adapter
        test_dap_adapter.c
    )
    target_link_libraries(test_dap_adapter PRIVATE
        nd500_debugger nd500_machine nd500_cpu nd500_ndlib mon)
    target_include_directories(test_dap_adapter PRIVATE
        ${ND500X_ROOT}/external/libdap/libdap/include)

    # The radix the debugger monitor prints numbers in (regs, set, m, m!, status)
    add_executable(test_monitor_radix
        test_monitor_radix.c
    )
    target_link_libraries(test_monitor_radix PRIVATE
        nd500_debugger nd500_machine nd500_cpu nd500_ndlib mon)
    target_include_directories(test_monitor_radix PRIVATE
        ${ND500X_ROOT}/external/libdap/libdap/include)
endif()

# Instruction validation tests (requires cJSON)
# Find cJSON independently to ensure it's available in this scope
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(CJSON_TEST QUIET libcjson)
endif()

if(CJSON_TEST_FOUND)
    add_executable(test_conformance
        test_conformance.c
        conformance_corpus.c
    )
    target_link_libraries(test_conformance PRIVATE
        nd500_machine
        nd500_cpu
        nd500_debugger
        nd500_ndlib
        ${CJSON_TEST_LIBRARIES}
    )
    target_include_directories(test_conformance PRIVATE
        ${CJSON_TEST_INCLUDE_DIRS}
    )

    # Copy test data file to binary output directory (where test executable lives)
    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/nd500-conformance.json
        ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/nd500-conformance.json
        COPYONLY
    )

    message(STATUS "Building test_conformance with cJSON support")

    # Status bits an instruction may not leave on, over the same corpus file.
    add_executable(test_status_replaced
        test_status_replaced.c
        conformance_corpus.c
    )
    target_link_libraries(test_status_replaced PRIVATE
        nd500_machine
        nd500_cpu
        nd500_debugger
        nd500_ndlib
        ${CJSON_TEST_LIBRARIES}
    )
    target_include_directories(test_status_replaced PRIVATE
        ${CJSON_TEST_INCLUDE_DIRS}
    )

    # Coverage ratchet over the same corpus file (see the header of
    # test_corpus_coverage.c for what it measures and how to move a baseline).
    add_executable(test_corpus_coverage
        test_corpus_coverage.c
        conformance_corpus.c
    )
    target_link_libraries(test_corpus_coverage PRIVATE
        nd500_machine
        nd500_cpu
        nd500_debugger
        nd500_ndlib
        ${CJSON_TEST_LIBRARIES}
    )
    target_include_directories(test_corpus_coverage PRIVATE
        ${CJSON_TEST_INCLUDE_DIRS}
    )
else()
    message(STATUS "Skipping test_conformance (cJSON not found)")
endif()

# Float arithmetic tests (helper functions only - NOT actual instruction tests)
# NOTE: Actual float instruction tests should be added to the C# test generator
# and included in nd500-conformance.json, not as standalone C tests
add_executable(test_float_arithmetic
    test_float_arithmetic.c
)
target_link_libraries(test_float_arithmetic PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)
target_link_libraries(test_float_arithmetic PRIVATE m)  # Link math library

# Exact float add/sub/mul/div (src/cpu/float_exact.c) against vectors from an
# independent rational-arithmetic reference, tools/gen_float_exact_vectors.py
add_executable(test_float_exact
    test_float_exact.c
)
target_link_libraries(test_float_exact PRIVATE nd500_cpu)

# D FCONR and F AXI: the double-to-single convert with rounding (ND-05.009.4 7.2.7)
add_executable(test_fconr_axi
    test_fconr_axi.c
)
target_link_libraries(test_fconr_axi PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# The chapter 12 mathematical functions against the host library, as a ballpark only
add_executable(test_float_math_ballpark
    test_float_math_ballpark.c
)
target_link_libraries(test_float_math_ballpark PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib m)

# OTE instruction tests
add_executable(test_ote_instructions
    test_ote_instructions.c
)
target_link_libraries(test_ote_instructions PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# STO (Stack Overflow) status-bit tests for heap/stack instructions (GETB et al.)
add_executable(test_stack_overflow
    test_stack_overflow.c
)
target_link_libraries(test_stack_overflow PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# ENTF prints its debug line only when the trace is on
add_executable(test_entf_quiet
    test_entf_quiet.c
)
target_link_libraries(test_entf_quiet PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Unsigned displacement tests
# Verifies LOCAL, RECORD, PREINDEXED displacements are treated as unsigned
# per ND-05.009.4 Section 8.4
add_executable(test_unsigned_displacement
    test_unsigned_displacement.c
)
target_link_libraries(test_unsigned_displacement PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# DOM integration test
# Loads a DOM file, runs execution for up to N steps or until MON 0B exit
add_executable(test_dom_integration
    test_dom_integration.c
)
target_link_libraries(test_dom_integration PRIVATE nd500_mon nd500_machine nd500_cpu nd500_ndlib nd500_debugger mon)

# Physical allocator + concurrent-domain residency test
# Checks page ownership/arena scoping, and that loading a second DOM leaves the
# first one's resident image intact (what makes nested DOM runs possible).
add_executable(test_phys_alloc
    test_phys_alloc.c
)
target_link_libraries(test_phys_alloc PRIVATE nd500_machine nd500_cpu nd500_ndlib nd500_debugger mon)

# BIT addressing tests
# Tests BI-prefixed instructions and bit addressing mode
# Verifies fix for bug where bit index was treated as byte offset
add_executable(test_bit_addressing
    test_bit_addressing.c
)
target_link_libraries(test_bit_addressing PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# t1 t2CONV: the destination is addressed at type t2 (ND-05.009.4 15.2);
# F operands are post-indexed in 4-byte elements
add_executable(test_conv_operand_types
    test_conv_operand_types.c
)
target_link_libraries(test_conv_operand_types PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# MON call unit tests
# Tests SINTRAN III Monitor Call implementations
add_executable(test_mon_calls
    test_mon_calls.c
)
target_link_libraries(test_mon_calls PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib mon)

# BMOVE overlap tests
# Table 13 integer rows: a constant wider than the operand type is IOS (ND-05.009.4)
add_executable(test_table13_integer
    test_table13_integer.c
)
target_link_libraries(test_table13_integer PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# The instructions that differ between the ND-500 and the ND-5000 (Nd500Cpu.generation)
add_executable(test_generation
    test_generation.c
)
target_link_libraries(test_generation PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_trap_frame_status
    test_trap_frame_status.c
)
target_link_libraries(test_trap_frame_status PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# F (32-bit) elements in SMOVE, SMOVN and BMOVE (ND-05.009.4)
add_executable(test_string_float
    test_string_float.c
)
target_link_libraries(test_string_float PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# SMOVE with overlapping strings (ND-05.009.4 pages 244 and 246)
add_executable(test_smove_overlap
    test_smove_overlap.c
)
target_link_libraries(test_smove_overlap PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# SMOVN with overlapping and unequal strings (ND-05.009.4 14.7, page 244)
add_executable(test_smovn_overlap
    test_smovn_overlap.c
)
target_link_libraries(test_smovn_overlap PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# The 1987 words PLANC-500 G writes that are not built (nd-lang BUGS.md P33)
add_executable(test_not_built_words
    test_not_built_words.c
)
target_link_libraries(test_not_built_words PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# 14.1 addressing outside strings in the string move instructions (ND-05.009.4)
add_executable(test_string_outside
    test_string_outside.c
)
target_link_libraries(test_string_outside PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# 14.1 addressing outside strings in the string compare, skip, scan and match instructions
add_executable(test_string_examine_outside
    test_string_examine_outside.c
)
target_link_libraries(test_string_examine_outside PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# 10.35 / 15.3 rounding to a whole number by the 7.2.7 rule
add_executable(test_round_integer
    test_round_integer.c
)
target_link_libraries(test_round_integer PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Operand values an instruction can not use, and results that do not fit
add_executable(test_operand_values
    test_operand_values.c
)
target_link_libraries(test_operand_values PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Results and data status bits at the ends of the range (loops, bit fields, conversions)
add_executable(test_instruction_results
    test_instruction_results.c
)
target_link_libraries(test_instruction_results PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Endings of string instructions: outside, pad, parity mode, overlap (ND-05.009.4 chapter 14)
add_executable(test_string_endings
    test_string_endings.c
)
target_link_libraries(test_string_endings PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Returns with PREVB or RETA zero, STU, RETB and K, L after ENTT (ND-05.009.4 13.13)
add_executable(test_subroutine_returns
    test_subroutine_returns.c
)
target_link_libraries(test_subroutine_returns PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# 12.3 POLY, 10.33 REM, 10.19 INCR, 10.37 ENTIER on the last D mantissa bits
add_executable(test_exact_double_steps
    test_exact_double_steps.c
)
target_link_libraries(test_exact_double_steps PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# 10.19 F and D INCR: O and FO stay clear (6.5.1, Appendix I, 7.2.7)
add_executable(test_float_incr_status
    test_float_incr_status.c
)
target_link_libraries(test_float_incr_status PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_poly_degree_constant
    test_poly_degree_constant.c
)
target_link_libraries(test_poly_degree_constant PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# chapter 12 math functions: the true value rounded once by 7.2.7
add_executable(test_float_math_true_value
    test_float_math_true_value.c
)
target_link_libraries(test_float_math_true_value PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# 15.2 status bits of W HCONV: S from bit 15 of the halfword result
add_executable(test_hconv_sign
    test_hconv_sign.c
)
target_link_libraries(test_hconv_sign PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Tests BMOVE instruction with overlapping memory regions
# Verifies fix for bug where forward copy corrupted overlapping destination > source
add_executable(test_bmove_overlap
    test_bmove_overlap.c
)
target_link_libraries(test_bmove_overlap PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# F SWAP / D SWAP use the float registers (ND-05.009.4 8.13)
add_executable(test_float_swap
    test_float_swap.c
)
target_link_libraries(test_float_swap PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib m)

# ALT prefix tests
# Tests ALT prefix (0xC8) domain switching for data access
# Verifies CAD is used instead of CED when ALT prefix is present
add_executable(test_alt_prefix
    test_alt_prefix.c
)
target_link_libraries(test_alt_prefix PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)


# Page-straddling memory access tests
# A 16/32-bit access crossing a 2KB (NBPG) page boundary must be split and each
# page translated on its own. Before the fix the tail bytes were written at
# paddr+1..N-1, i.e. into the frame that physically FOLLOWS the first one.
add_executable(test_page_straddle
    test_page_straddle.c
)
target_link_libraries(test_page_straddle PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Double register (Dn = An:En) tests
# An is the HIGH half and En the low half; they used to be packed the other way
# round, which made D NEG flip a mantissa bit instead of the sign bit.
add_executable(test_double_register
    test_double_register.c
)
target_link_libraries(test_double_register PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)
target_link_libraries(test_double_register PRIVATE m)  # Link math library

# ENTS pending-CALL interlock must survive a trap dispatch + handler + RETT.
# Guards the fix where the CALL/ENT* sequence state is saved into the trap
# context on dispatch and restored by RETT (was a naked field the kernel
# handler's own CALL/ENT* pairs trampled -> false ISE on the resumed ENTS).
add_executable(test_ents_pending_call_trap
    test_ents_pending_call_trap.c
)
target_link_libraries(test_ents_pending_call_trap PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# PGU / WIP page tables. Both used to read back a hardwired zero, which is the
# aggressive answer for NDIX's pageout clock hand (sys/vm_page.c:547) and for
# dirty() (machine/pte.h:93), not the safe one.
# 422B and 412B with segment 0: the segment each gets, as SINTRAN III gave them (nd-lang probes
# G42A to G42C): 422B from 0 on, 412B from 1 on.
add_executable(test_segment_autoassign
    test_segment_autoassign.c
)
target_link_libraries(test_segment_autoassign PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib mon)
add_executable(test_segment_writeback
    test_segment_writeback.c
)
target_link_libraries(test_segment_writeback PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib mon)

add_executable(test_old_domain
    test_old_domain.c
)
target_link_libraries(test_old_domain PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib mon)

# nd500_run with every ndmonlib call on a second thread (Nd500RunRequest.mon_enter and
# mon_handler, docs/RUN-PROGRAM-LIBRARY.md). Each ndmonlib function the nd500x libraries call
# is wrapped (--wrap) so the test sees which thread calls it; run_mon_thread_list checks with
# nm that this list still names every one. Not in the WASM build: it has no threads there.
if(NOT BUILD_WASM)
set(RUN_MON_THREAD_WRAPS
    mon_config_get_auto_scratch_64 mon_config_set_domain mon_console_poll_user_break
    mon_dump_begin mon_dump_write_piece mon_dump_end
    mon_console_wait_begin mon_session mon_tin_count mon_tin_pop_raw mon_feed_typed_line mon_dispatch mon_file_table_get mon_file_table_get_console
    mon_file_table_init mon_file_table_reset mon_file_table_set_console mon_get_long_name
    mon_get_name mon_get_octal mon_host_open mon_hf_open_read_stream mon_is_escape_break mon_logv mon_ensure_scratch_file
    mon_cpu_executed mon_program_input_taken mon_program_load mon_request_halt_at mon_session_serve mon_set_command_buffer)
add_executable(test_run_mon_thread test_run_mon_thread.c)
find_package(Threads REQUIRED)
target_link_libraries(test_run_mon_thread PRIVATE nd500_run Threads::Threads)
foreach(_w IN LISTS RUN_MON_THREAD_WRAPS)
    target_link_options(test_run_mon_thread PRIVATE "LINKER:--wrap=${_w}")
endforeach()
string(REPLACE ";" "," _run_mon_wraps_csv "${RUN_MON_THREAD_WRAPS}")
add_test(NAME run_mon_thread COMMAND test_run_mon_thread)
add_test(NAME run_mon_thread_list
         COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DMON_LIB=$<TARGET_FILE:mon>
                 "-DLIBS=$<TARGET_FILE:nd500_run>,$<TARGET_FILE:nd500_mon>,$<TARGET_FILE:nd500_cpu>,$<TARGET_FILE:nd500_machine>,$<TARGET_FILE:nd500_ndlib>"
                 "-DWRAPS=${_run_mon_wraps_csv}"
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/run_mon_thread_list.cmake)

# What nd500_run says when a program stops on a trap, and a domain with a free segment.
add_executable(test_run_stops test_run_stops.c)
target_link_libraries(test_run_stops PRIVATE nd500_run)
add_test(NAME run_stops COMMAND test_run_stops)

# A program that faults without end is ended; those that trap and go on are not.
# The dump of an ended program: which ends write one, and any state of the machine.
add_executable(test_run_dump test_run_dump.c)
target_link_libraries(test_run_dump PRIVATE nd500_run)
add_test(NAME run_dump COMMAND test_run_dump)

# Several programs at the same time, each on a machine and a thread of its own.
add_executable(test_run_many test_run_many.c)
target_link_libraries(test_run_many PRIVATE nd500_run Threads::Threads)
foreach(_c first files stage stage_dom grow caches traps same_second escape escape_call held wait_104 session_end two starts)
    add_test(NAME run_many_${_c} COMMAND test_run_many ${_c})
endforeach()
if(TARGET dap_objects)
    # A debugger on the dump of an ended program: the answers are those at the stop.
    add_executable(test_dap_dump test_dap_dump.c)
    target_link_libraries(test_dap_dump PRIVATE nd500_run nd500_debugger)
    add_test(NAME dap_dump COMMAND test_dap_dump)
    # and a debugger on one of them
    target_link_libraries(test_run_many PRIVATE nd500_debugger)
    foreach(_c dap_pause dap_attach)
        add_test(NAME run_many_${_c} COMMAND test_run_many ${_c})
    endforeach()
endif()

# Not a test: what tools/speed-compare.sh runs.
add_executable(speed_run speed_run.c)
target_link_libraries(speed_run PRIVATE nd500_run)

add_executable(test_fault_loop test_fault_loop.c)
target_link_libraries(test_fault_loop PRIVATE nd500_run)
add_test(NAME fault_loop COMMAND test_fault_loop)
endif()

add_executable(test_page_bits
    test_page_bits.c
)
target_link_libraries(test_page_bits PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# THA:= writes the domain information table (ND-05.009.4 16.27).
add_executable(test_tha_dit
    test_tha_dit.c
)
target_link_libraries(test_tha_dit PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# RPGU/RWIP operand width. The page-number operand must be read at full width;
# a byte read yields 0 for every page below 0x1000000 on a big-endian guest.
add_executable(test_rphs_wphs
    test_rphs_wphs.c
)
target_link_libraries(test_rphs_wphs PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# WEXT, REXT, CLINIT and CLREAD ('87 extensions), through nd500_cpu_step().
add_executable(test_wext_clock
    test_wext_clock.c
)
target_link_libraries(test_wext_clock PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# PLCCN and ENTIER ('87 extensions), the settled parts, through nd500_cpu_step().
add_executable(test_plccn_entier
    test_plccn_entier.c
)
target_link_libraries(test_plccn_entier PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_rpgu_operand
    test_rpgu_operand.c
)
target_link_libraries(test_rpgu_operand PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Instruction abort guard. An operand access that faulted must leave the
# instruction committing nothing - no result, no flags, no second trap.
add_executable(test_abort_guard
    test_abort_guard.c
)
target_link_libraries(test_abort_guard PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Local trap enable gate. With a trap sink attached, a non-ignorable trap is
# dispatched to the program's own handler only when OTE or MTE enables it;
# otherwise it is reported to the host. Without a sink nothing changes.
add_executable(test_local_trap_gate
    test_local_trap_gate.c
)
target_link_libraries(test_local_trap_gate PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_rett_status
    test_rett_status.c
)
target_link_libraries(test_rett_status PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

add_executable(test_mother_domain
    test_mother_domain.c
)
target_link_libraries(test_mother_domain PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# A call into another domain, its return, and the traps that stop it.
add_executable(test_domain_call
    test_domain_call.c
)
target_link_libraries(test_domain_call PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# A page fault on ENTT's own trap frame must be reported as a data WRITE in the
# frame's physical segment, not with the previous fault's segment and class.
add_executable(test_entt_frame_fault
    test_entt_frame_fault.c
)
target_link_libraries(test_entt_frame_fault PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# The fault record SINTRAN receives: one page fault per instruction, protect
# violations naming their own segment and access class, and the zero-capability
# and opcode-zero cases - each only where an ND-100 is attached.
add_executable(test_fault_record
    test_fault_record.c
)
target_link_libraries(test_fault_record PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# A listing (disassembler, debugger, DAP) decodes through the trap-free MMU
# peek: an IND(b.x) operand whose pointer cannot be read raises no trap and the
# listing goes on decoding the bytes after it.
# "mmu identity" and "mmu map"
add_executable(test_mmu_map_command
    test_mmu_map_command.c
)
target_link_libraries(test_mmu_map_command PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib nd500_disasm)

# The example kernel of the web debugger, loaded and set up as the page does it
add_executable(test_web_example
    test_web_example.c
)
target_link_libraries(test_web_example PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib nd500_disasm)

add_executable(test_listing_decode
    test_listing_decode.c
)
target_link_libraries(test_listing_decode PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib nd500_disasm)

# A string instruction (SMOVE, SFILL, SMATCH, SCOTR) that page-faults on an
# element leaves I1, I2 and the flags alone, so its restart does the whole job.
add_executable(test_string_abort
    test_string_abort.c
)
target_link_libraries(test_string_abort PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# The ND-5000 octobus station: kicks, the idle gate, master clear and CPURES,
# the model report, the patched control-store cells.
add_executable(test_ndbus_station test_ndbus_station.c)
target_link_libraries(test_ndbus_station PRIVATE nd500_ndbus)

# SOLO/TUTTI and the two process-switch traps they make possible: DT (timeout)
# and DE (non-ignorable trap taken inside the region).
add_executable(test_solo_traps
    test_solo_traps.c
)
target_link_libraries(test_solo_traps PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Which trap does each instruction actually raise? The 19 wrong trap numbers
# fixed in ee3ec62 and 694bac2 all survived because nothing asserted the exact
# bit - conformance checks results only.
add_executable(test_trap_conformance
    test_trap_conformance.c
)
target_link_libraries(test_trap_conformance PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# Which two addresses does the handler get? Real programs with a real handler, one for
# every trap that can reach one.
add_executable(test_trap_addresses
    test_trap_addresses.c
)
target_link_libraries(test_trap_addresses PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# DESC(<operand>)(Rn): element, count of the index register, K, bit 25 and its trap.
add_executable(test_descriptor_operands
    test_descriptor_operands.c
)
target_link_libraries(test_descriptor_operands PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)

# The ALT prefix with two domains: which access goes to which.
add_executable(test_alternative_domain
    test_alternative_domain.c
)
target_link_libraries(test_alternative_domain PRIVATE nd500_machine nd500_cpu nd500_debugger nd500_ndlib)


# Interactive-terminal smoke test: runs the real nd500x --debug binary on a
# pty (readline and termios behave differently on a pipe, so only a pty can
# catch "exits immediately on a real terminal" / "leaves the tty broken").
# The harness itself links nothing from the emulator - it forks and execs
# the nd500x binary, whose path ctest passes as the argument.
# Only where the native nd500x binary exists (not in the WASM build, which
# builds nd500wasm instead) and on POSIX hosts: the harness uses pty, fork and
# select, which Windows does not have.
if(TARGET nd500x AND NOT WIN32)
    set(ND500X_PTY_SMOKE ON)
    add_executable(test_pty_smoke
        test_pty_smoke.c
    )
else()
    set(ND500X_PTY_SMOKE OFF)
endif()

# ---------------------------------------------------------------------------
# diag_* investigation harnesses
#
# These are one-off harnesses written during an investigation, not asserting
# tests - they print what the machine did and a human reads it. They are NOT
# registered with CTest and are NOT part of the default build.
#
# They ARE build targets, which they were not before. Every one used to be
# hand-linked from the shell, `make` never rebuilt any of them, and a harness
# left over from an earlier session produced at least four investigations that
# chased a defect the current code did not have (the zero-target DOM and the
# 2026-07-26 "general regression" both traced back to a binary older than the
# source it was supposedly testing). Building them from the same tree as
# everything else removes that failure by construction.
#
# EXCLUDE_FROM_ALL keeps `make` untouched: build them with `make diag`, or one
# at a time with `make diag_linkdrive`. GLOB is deliberate here - the whole
# point is that adding test/diag_foo.c must not require remembering to edit
# this file. CONFIGURE_DEPENDS re-globs when the set of files changes.
#
# Every harness gets the same link line rather than a per-file one. All 57
# include machine_protos.h and cpu_protos.h, 56 call into mon, and 8 use the
# disassembler; the union costs nothing at link time and means a new harness
# builds without touching this block.
#
# nd500_debugger appears twice. Until 2026-12-01 nd500_ndlib and nd500_debugger
# called into each other (the DOM loader registered each domain with a function
# in debugger/commands.c), and a single mention left that call undefined. The
# loaded-domain table is now in nd500_ndlib (src/ndlib/ndlib_domains.c), so
# ndlib no longer calls the debugger; the second mention is no longer needed
# for that and is left as it was.
file(GLOB ND500_DIAG_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/diag_*.c)

add_custom_target(diag COMMENT "Building the diag_* investigation harnesses")

foreach(_diag_src IN LISTS ND500_DIAG_SOURCES)
    get_filename_component(_diag_name ${_diag_src} NAME_WE)
    add_executable(${_diag_name} EXCLUDE_FROM_ALL ${_diag_src})
    target_link_libraries(${_diag_name} PRIVATE
        nd500_mon nd500_machine nd500_cpu nd500_debugger nd500_disasm nd500_ndlib mon
        nd500_debugger)
    add_dependencies(diag ${_diag_name})
endforeach()

list(LENGTH ND500_DIAG_SOURCES _diag_count)
message(STATUS "diag harnesses: ${_diag_count} targets (build with 'make diag')")


# ---------------------------------------------------------------------------
# CTest registration
# enable_testing() is called in the top-level CMakeLists.txt.
# disasm_tests is not registered: it requires an object file argument.
# test_mmu_translation and test_lget_instruction always exit 0, so they are
# gated on their printed output instead of the exit code.


# ---------------------------------------------------------------------------
# The settings catalog. Two tests, because there are two ways it can rot:
#   settings_catalog   - the documented defaults and, above all, the DIRECTION
#                        of the four inverted flags (ND500X_NOTLB and friends
#                        name what they switch OFF).
#   settings_no_getenv - a raw getenv creeping back into the libraries, which
#                        is how knobs used to escape the catalog entirely.
# ---------------------------------------------------------------------------
add_executable(test_settings_catalog test_settings_catalog.c)
target_link_libraries(test_settings_catalog PRIVATE nd500_cpu)

# ---------------------------------------------------------------------------
# MFbus (ndbus) unit tests - test-plan layers 1, 3 and 4.
#
# Links nd500_ndbus AND NOTHING ELSE. No nd500_cpu, no nd500_machine, no
# nd500_ndlib: the point of the vtable rule in src/ndbus/ndbus_types.h is that
# the shared pool, the lock cycle, the doorbell and the octobus fabric are all
# testable with mock CPUs and no emulator present. If this executable ever needs
# an emulator target to link, the rule has been broken - fix the include, do not
# add the target here.
# ---------------------------------------------------------------------------
add_executable(test_ndbus test_ndbus.c)
target_link_libraries(test_ndbus PRIVATE nd500_ndbus)

# ---------------------------------------------------------------------------
# Per-CPU translation cache and the cross-CPU shootdown (phase 3.1 / 3.2).
#
# nd500_tlb.c is linked in DIRECTLY rather than via nd500_cpu: what is under
# test is the registry, the shared bitmap and the flush flag, and dragging the
# whole CPU in would mean a failure here could come from anywhere. The settings
# catalog comes along because nd500_tlb_init_once() reads the ND500X_NOTLB knob.
# ---------------------------------------------------------------------------
add_executable(test_tlb_shootdown
    test_tlb_shootdown.c
    ${CMAKE_SOURCE_DIR}/src/cpu/nd500_tlb.c
    ${CMAKE_SOURCE_DIR}/src/cpu/nd500_settings.c
)
target_include_directories(test_tlb_shootdown PRIVATE ${CMAKE_SOURCE_DIR}/src/cpu)

add_test(NAME tlb_shootdown COMMAND test_tlb_shootdown)
set_tests_properties(tlb_shootdown PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")

add_test(NAME ndbus COMMAND test_ndbus)
set_tests_properties(ndbus PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")

add_test(NAME xring COMMAND test_xring)
add_test(NAME xmsg COMMAND test_xmsg)
add_test(NAME ethhub COMMAND test_ethhub)
add_test(NAME mmu_translation COMMAND test_mmu_translation)
set_tests_properties(mmu_translation PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")

add_test(NAME mmu_separate_id COMMAND test_mmu_separate_id)
add_test(NAME source_mapping COMMAND test_source_mapping)

add_test(NAME lget_instruction COMMAND test_lget_instruction)
set_tests_properties(lget_instruction PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")

add_test(NAME float_arithmetic COMMAND test_float_arithmetic)
add_test(NAME float_exact COMMAND test_float_exact)
add_test(NAME fconr_axi COMMAND test_fconr_axi)
add_test(NAME float_math_ballpark COMMAND test_float_math_ballpark)
add_test(NAME ote_instructions COMMAND test_ote_instructions)
add_test(NAME stack_overflow COMMAND test_stack_overflow)
add_test(NAME entf_quiet COMMAND test_entf_quiet)
add_test(NAME unsigned_displacement COMMAND test_unsigned_displacement)
add_test(NAME bit_addressing COMMAND test_bit_addressing)
add_test(NAME conv_operand_types COMMAND test_conv_operand_types)
add_test(NAME tape COMMAND test_tape)
add_test(NAME riom COMMAND test_riom)
add_test(NAME mon_calls COMMAND test_mon_calls)
add_test(NAME bmove_overlap COMMAND test_bmove_overlap)
add_test(NAME string_float COMMAND test_string_float)
add_test(NAME smove_overlap COMMAND test_smove_overlap)
add_test(NAME smovn_overlap COMMAND test_smovn_overlap)
add_test(NAME not_built_words COMMAND test_not_built_words)
add_test(NAME string_outside COMMAND test_string_outside)
add_test(NAME string_examine_outside COMMAND test_string_examine_outside)
add_test(NAME hconv_sign COMMAND test_hconv_sign)
add_test(NAME round_integer COMMAND test_round_integer)
add_test(NAME subroutine_returns COMMAND test_subroutine_returns)
add_test(NAME string_endings COMMAND test_string_endings)
add_test(NAME instruction_results COMMAND test_instruction_results)
add_test(NAME operand_values COMMAND test_operand_values)
add_test(NAME exact_double_steps COMMAND test_exact_double_steps)
add_test(NAME float_incr_status COMMAND test_float_incr_status)
add_test(NAME poly_degree_constant COMMAND test_poly_degree_constant)
add_test(NAME float_math_true_value COMMAND test_float_math_true_value)
add_test(NAME table13_integer COMMAND test_table13_integer)
add_test(NAME generation COMMAND test_generation)
add_test(NAME trap_frame_status COMMAND test_trap_frame_status)
add_test(NAME float_swap COMMAND test_float_swap)
add_test(NAME alt_prefix COMMAND test_alt_prefix)
add_test(NAME page_straddle COMMAND test_page_straddle)
add_test(NAME double_register COMMAND test_double_register)
add_test(NAME ents_pending_call_trap COMMAND test_ents_pending_call_trap)
add_test(NAME page_bits COMMAND test_page_bits)
add_test(NAME segment_autoassign COMMAND test_segment_autoassign)
add_test(NAME segment_writeback COMMAND test_segment_writeback)
add_test(NAME old_domain COMMAND test_old_domain)
add_test(NAME rpgu_operand COMMAND test_rpgu_operand)
add_test(NAME rphs_wphs COMMAND test_rphs_wphs)
add_test(NAME tha_dit COMMAND test_tha_dit)
add_test(NAME wext_clock COMMAND test_wext_clock)
add_test(NAME plccn_entier COMMAND test_plccn_entier)
add_test(NAME abort_guard COMMAND test_abort_guard)
add_test(NAME local_trap_gate COMMAND test_local_trap_gate)
add_test(NAME rett_status COMMAND test_rett_status)
add_test(NAME mother_domain COMMAND test_mother_domain)
add_test(NAME domain_call COMMAND test_domain_call)
add_test(NAME entt_frame_fault COMMAND test_entt_frame_fault)
add_test(NAME fault_record COMMAND test_fault_record)
add_test(NAME listing_decode COMMAND test_listing_decode)
add_test(NAME mmu_map_command COMMAND test_mmu_map_command)
add_test(NAME web_example COMMAND test_web_example
    ${CMAKE_SOURCE_DIR}/src/frontend/nd500wasm/web/demo/kernel
    ${CMAKE_SOURCE_DIR}/examples/05-c-kernel/kernel.init)
add_test(NAME string_abort COMMAND test_string_abort)
add_test(NAME ndbus_station COMMAND test_ndbus_station)
set_tests_properties(ndbus_station PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")
add_test(NAME solo_traps COMMAND test_solo_traps)
add_test(NAME trap_conformance COMMAND test_trap_conformance)
add_test(NAME trap_addresses COMMAND test_trap_addresses)
add_test(NAME descriptor_operands COMMAND test_descriptor_operands)
add_test(NAME alternative_domain COMMAND test_alternative_domain)

if(TARGET dap_objects)
    add_test(NAME dap_adapter COMMAND test_dap_adapter)
    add_test(NAME monitor_radix COMMAND test_monitor_radix)
endif()

if(ND500X_PTY_SMOKE)
    add_test(NAME pty_smoke COMMAND test_pty_smoke $<TARGET_FILE:nd500x>)
    set_tests_properties(pty_smoke PROPERTIES TIMEOUT 60)
endif()

if(CJSON_TEST_FOUND)
    # Runner locates nd500-conformance.json in its own executable directory
    add_test(NAME conformance COMMAND test_conformance --continue)
    set_tests_properties(conformance PROPERTIES TIMEOUT 600)
    add_test(NAME corpus_coverage COMMAND test_corpus_coverage)
    add_test(NAME status_replaced COMMAND test_status_replaced)
endif()

# DOM integration smoke test: load and run a real 1990 SINTRAN-linked binary
# (the NC compiler domain). Skipped when the external file is not present so
# fresh checkouts and CI do not fail.
# The data tree is large and lives outside this repo, so it is located through
# ND500_TESTDATA (the same variable the diag_* harnesses use via testdata.h)
# rather than a hardcoded drive letter that only resolves on one machine.
# Unset simply leaves the path non-existent, and the EXISTS check below skips
# the test exactly as it does for a missing file.
if(DEFINED ENV{ND500_TESTDATA})
    set(_nd500_testdata "$ENV{ND500_TESTDATA}")
else()
    set(_nd500_testdata "ND500_TESTDATA-NOTSET")
endif()
set(NC_COMPILER_DOM "${_nd500_testdata}/FraTor/nc/nc-a06.dom"
    CACHE FILEPATH "Path to NC compiler DOM binary for the integration smoke test")
if(EXISTS ${NC_COMPILER_DOM})
    add_test(NAME dom_nc_compiler COMMAND test_dom_integration ${NC_COMPILER_DOM} 100000)
    set_tests_properties(dom_nc_compiler PROPERTIES TIMEOUT 120)
    message(STATUS "DOM smoke test enabled: ${NC_COMPILER_DOM}")
else()
    message(STATUS "DOM smoke test skipped: ${NC_COMPILER_DOM} not found")
endif()

# NC end-to-end compile tests: run the real NC compiler under emulation and
# assert it reaches code generation (a PROGRESS gate on instruction count).
#
# History: these once byte-compared the output against emulator-produced
# baselines, but that was a false positive - NC was only PREPROCESSING (the
# "no rewrite" bug, root-caused to the GETB heap allocator) and the "object"
# files were just macro-expanded source text. With that fixed NC genuinely
# compiles, runs well past the old ~1.11M-instruction preprocessing ceiling,
# and currently stops on a separate downstream bug (a corrupted pointer near
# instruction 1.5M). Until that is fixed and a real NRF baseline exists, we
# assert PROGRESS (>= 1,200,000 instructions = got past "no rewrite") rather
# than final output. Cross-emulator agreement with the C# RetroCore emulator
# remains the eventual ground truth.
#
# The sandbox is reset by a CTest fixture before each ctest invocation, and
# both compile tests share it, so they are serialized via RESOURCE_LOCK.
if(EXISTS ${NC_COMPILER_DOM})
    set(NC_SANDBOX ${CMAKE_BINARY_DIR}/nc_sandbox)

    add_test(NAME nc_sandbox_setup
        COMMAND ${CMAKE_COMMAND}
            -DSANDBOX=${NC_SANDBOX}
            -DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/nc_fixtures
            -P ${CMAKE_CURRENT_SOURCE_DIR}/nc_sandbox_setup.cmake)
    set_tests_properties(nc_sandbox_setup PROPERTIES
        FIXTURES_SETUP nc_sandbox)

    add_test(NAME dom_nc_compile_a
        COMMAND test_dom_integration ${NC_COMPILER_DOM} 5000000
            --input "COMPILE A,A,A\\r"
            --min-instructions 1200000
        WORKING_DIRECTORY ${NC_SANDBOX})
    add_test(NAME dom_nc_compile_b
        COMMAND test_dom_integration ${NC_COMPILER_DOM} 5000000
            --input "COMPILE B,B,B\\r"
            --min-instructions 1200000
        WORKING_DIRECTORY ${NC_SANDBOX})
    set_tests_properties(dom_nc_compile_a dom_nc_compile_b PROPERTIES
        FIXTURES_REQUIRED nc_sandbox
        RESOURCE_LOCK nc_sandbox
        TIMEOUT 300)
    message(STATUS "NC compile tests enabled (sandbox: ${NC_SANDBOX})")
endif()

add_test(NAME settings_catalog COMMAND test_settings_catalog)

add_test(NAME settings_no_getenv
         COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${ND500X_ROOT}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/no_getenv_gate.cmake)

# A literal written in octal while the comment on the same line documents the
# same digits as decimal. Three tests, not one: the gate must PASS on the real
# tree, PASS on the known-good shapes, and FAIL on the known-bad line. Without
# that last one the gate could degrade into "return clean and pass everything"
# and nobody would notice.
add_test(NAME radix_no_contradiction
         COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${ND500X_ROOT}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/radix_gate.cmake)

add_test(NAME radix_gate_passes_good
         COMMAND ${CMAKE_COMMAND}
                 -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/radix/good
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/radix_gate.cmake)

add_test(NAME radix_gate_catches_bad
         COMMAND ${CMAKE_COMMAND}
                 -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/radix/bad
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/radix_gate.cmake)
set_tests_properties(radix_gate_catches_bad PROPERTIES WILL_FAIL TRUE)

# House C standard, Tier A: every executable in this directory (the test_*
# runners and the diag_* harnesses) links the same warning target as src/.
# Done here, once, instead of at each of the 34 add_executable() calls, so a
# new test cannot be added without it.
get_property(_test_dir_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_t IN LISTS _test_dir_targets)
    get_target_property(_t_type ${_t} TYPE)
    if(_t_type STREQUAL "EXECUTABLE")
        target_link_libraries(${_t} PRIVATE nd500x_warnings)
    endif()
endforeach()

# The shell echoes the typed-ahead start of a command line (shell_typeahead.cmake). Needs the
# real CPU-STAT:DOM (SINTRAN III VSX/500 L system program, not in this repository) and the
# USERS.JSON of its root: from ND500X_CPU_STAT_DOM, else the SYSTEM folder of ~/ND500USERS;
# skipped when not there. It runs the nd500x shell, so it is also skipped when there is no
# nd500x program to run: the WASM build makes nd500wasm instead (top CMakeLists.txt).
set(ND500X_CPU_STAT_DOM "$ENV{HOME}/ND500USERS/SYSTEM/CPU-STAT.DOM"
    CACHE FILEPATH "CPU-STAT:DOM for the shell type-ahead test")
get_filename_component(_cpustat_dir "${ND500X_CPU_STAT_DOM}" DIRECTORY)
get_filename_component(_cpustat_root "${_cpustat_dir}" DIRECTORY)
if(TARGET nd500x AND EXISTS ${ND500X_CPU_STAT_DOM} AND EXISTS ${_cpustat_root}/USERS.JSON)
    add_test(NAME shell_typeahead
             COMMAND ${CMAKE_COMMAND} -DND500X=$<TARGET_FILE:nd500x>
                     -DDOM=${ND500X_CPU_STAT_DOM}
                     -DUSERS=${_cpustat_root}/USERS.JSON
                     -DWORK=${CMAKE_BINARY_DIR}/shell_typeahead
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/shell_typeahead.cmake)
    set_tests_properties(shell_typeahead PROPERTIES TIMEOUT 90)
endif()

# The same root's SYSTEM folder with the real LINKER-B01:DOM (ND Linker B01, not in this
# repository): the bytes after a command line reach the program it starts, also after a
# program that read every byte waiting. Skipped when the linker is not there.
if(TARGET nd500x AND EXISTS ${_cpustat_dir}/LINKER-B01.DOM AND EXISTS ${_cpustat_root}/USERS.JSON)
    add_test(NAME shell_typeahead_linker
             COMMAND ${CMAKE_COMMAND} -DND500X=$<TARGET_FILE:nd500x>
                     -DSYSTEM=${_cpustat_dir}
                     -DUSERS=${_cpustat_root}/USERS.JSON
                     -DWORK=${CMAKE_BINARY_DIR}/shell_typeahead_linker
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/shell_typeahead_linker.cmake)
    set_tests_properties(shell_typeahead_linker PROPERTIES TIMEOUT 90)
endif()
# A command's questions in a MODE file, and the place a command prints at over telnet.
if(TARGET nd500x AND UNIX)
    add_test(NAME shell_mode_answer
             COMMAND ${CMAKE_COMMAND} -DND500X=$<TARGET_FILE:nd500x>
                     -DWORK=${CMAKE_BINARY_DIR}/shell_mode_answer
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/shell_mode_answer.cmake)
    add_test(NAME shell_commands
             COMMAND ${CMAKE_COMMAND} -DND500X=$<TARGET_FILE:nd500x>
                     -DWORK=${CMAKE_BINARY_DIR}/shell_commands
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/shell_commands.cmake)
    add_test(NAME shell_dump
             COMMAND ${CMAKE_COMMAND} -DND500X=$<TARGET_FILE:nd500x>
                     -DWORK=${CMAKE_BINARY_DIR}/shell_dump
                     -DDUMP=${CMAKE_SOURCE_DIR}/external/ndmonlib/test/golden/ND500.DUMP
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/shell_dump.cmake)
    # A dump is named in the log, never in the program's output (shell_dump_log.cmake)
    add_test(NAME shell_dump_log
             COMMAND ${CMAKE_COMMAND} -DND500X=$<TARGET_FILE:nd500x>
                     -DMAKEDOM=$<TARGET_FILE:test_run_dump>
                     -DWORK=${CMAKE_BINARY_DIR}/shell_dump_log
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/shell_dump_log.cmake)
    # A fault while the output stands mid-line: [STOP] is a line of its own (shell_stop_line.cmake)
    add_test(NAME shell_stop_line
             COMMAND ${CMAKE_COMMAND} -DND500X=$<TARGET_FILE:nd500x>
                     -DMAKEDOM=$<TARGET_FILE:test_run_dump>
                     -DWORK=${CMAKE_BINARY_DIR}/shell_stop_line
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/shell_stop_line.cmake)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        if(NOT WIN32)
            add_test(NAME shell_hangup
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/shell_hangup.py
                             $<TARGET_FILE:nd500x>)
            set_tests_properties(shell_hangup PROPERTIES TIMEOUT 90)
            add_test(NAME shell_capitals
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/shell_capitals.py
                             $<TARGET_FILE:nd500x> ${CMAKE_BINARY_DIR}/shell_capitals)
            set_tests_properties(shell_capitals PROPERTIES TIMEOUT 90)
            add_test(NAME shell_time_used
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/shell_time_used.py
                             $<TARGET_FILE:nd500x> ${CMAKE_BINARY_DIR}/shell_time_used)
            set_tests_properties(shell_time_used PROPERTIES TIMEOUT 90)
        endif()
        if(TARGET test_dap_dump)
            add_test(NAME dump_dap
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dump_dap.py
                             $<TARGET_FILE:nd500x> $<TARGET_FILE:test_dap_dump>)
            set_tests_properties(dump_dap PROPERTIES TIMEOUT 120)
        endif()
        # the password check is the slow part: 10 to 20 s in a ThreadSanitizer build
        set(_login_limit 20)
        if(CMAKE_C_FLAGS MATCHES "-fsanitize=thread")
            set(_login_limit 120)
        endif()
        add_test(NAME shell_login
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/shell_login.py
                         $<TARGET_FILE:nd500x> ${_login_limit})
        set_tests_properties(shell_login PROPERTIES TIMEOUT 300)
        add_test(NAME shell_telnet_output
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/shell_telnet_output.py
                         $<TARGET_FILE:nd500x> ${CMAKE_BINARY_DIR}/shell_telnet_output)
        set_tests_properties(shell_telnet_output PROPERTIES TIMEOUT 90)
    endif()
endif()

# nd500_run linked from a parent project, the debugger off, with no link group (sintranx's
# use): configures and builds test/link_subproject in a build folder of its own, then runs it.
# A full build of nd500x and ndmonlib, so it takes a while.
if(NOT WIN32 AND NOT BUILD_WASM AND EXISTS ${ND500X_ROOT}/external/ndmonlib/CMakeLists.txt)
    set(_lsp_bin ${CMAKE_CURRENT_BINARY_DIR}/link_subproject)
    add_test(NAME link_subproject
        COMMAND sh -c "${CMAKE_COMMAND} -S ${CMAKE_CURRENT_SOURCE_DIR}/link_subproject -B ${_lsp_bin} -DND500X_DIR=${ND500X_ROOT} > ${_lsp_bin}.log 2>&1 && ${CMAKE_COMMAND} --build ${_lsp_bin} --target link_subproject -j4 >> ${_lsp_bin}.log 2>&1 && ${_lsp_bin}/link_subproject || { tail -40 ${_lsp_bin}.log; exit 1; }")
    set_tests_properties(link_subproject PROPERTIES
        PASS_REGULAR_EXPRESSION "link_subproject: linked and started"
        TIMEOUT 900)
endif()
