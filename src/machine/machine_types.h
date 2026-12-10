/*
 * machine_types.h - machine state types and stop reasons
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#ifndef MACHINE_TYPES_H
#define MACHINE_TYPES_H
#include <stdint.h>

struct Nd500Cpu; /* forward */
struct BreakpointManager; /* forward */

/* Why execution stopped */
typedef enum {
    STOP_NONE = 0,
    STOP_USER_REQUESTED,
    STOP_BREAKPOINT,
    STOP_WATCHPOINT_READ,
    STOP_WATCHPOINT_WRITE,
    STOP_WATCHPOINT_REGISTER,
    STOP_TRAP_PAGE_FAULT,
    STOP_TRAP_PROTECTION_VIOLATION,
    STOP_TRAP_ILLEGAL_INSTRUCTION,
    STOP_TRAP_ILLEGAL_OPERAND,
    STOP_TRAP_DIVIDE_BY_ZERO,
    STOP_TRAP_FLOATING_OVERFLOW,
    STOP_TRAP_FLOATING_UNDERFLOW,
    STOP_TRAP_INVALID_OPERATION,
    STOP_TRAP_STACK_OVERFLOW,
    STOP_TRAP_STACK_UNDERFLOW,
    STOP_TRAP_INTEGER_OVERFLOW,
    STOP_TRAP_OTHER,
    STOP_INVALID_INSTRUCTION_00,
    STOP_MON_HALT,
    STOP_MON_UNIMPLEMENTED,
    STOP_WAIT_INPUT,   /* Blocking terminal/INBT read found no input (SINTRAN process-suspend) */
    STOP_STEP,         /* A debugger step (source line) ended: Nd500Machine.step_hook said stop */
    STOP_FAULTS_WITHOUT_END, /* The program took fault after fault with no progress (Nd500FaultLoop) */
    STOP_INSTRUCTION_NOT_BUILT, /* An opcode the manual lists, whose operation is not known well enough to run (nd500_not_built.c) */
} StopReason;

typedef struct Nd500Machine {
    uint8_t* memory;
    uint32_t memory_size;
    /* False when `memory` was handed in from outside - the shared MFbus pool
     * that every ND-5000 runs out of. nd500_machine_free() must then NOT free
     * it: the pool outlives any one CPU, and several CPUs point at the same
     * bytes. See nd500_machine_init_shared(). */
    int owns_memory;
    /* What the CPUs on this memory share (nd500_tlb.h): the map of pages that hold translation
     * structures and the list of caches. Made here, or the shared pool's. */
    struct Nd500MemoryShare* share;
    int owns_share;
    volatile int run_flag;
    StopReason stop_reason;
    uint32_t stop_addr;      /* PC or data address where stop occurred */
    uint32_t stop_data;      /* Additional context (e.g. MON number) */
    struct Nd500Cpu* cpu; /* linked CPU for debug APIs */
    struct BreakpointManager* bp_mgr; /* Breakpoint/watchpoint manager */
    int mmu_enabled; /* MMU address translation enabled */
    /* Resume-from-breakpoint: skip the breakpoint check once at this PC
     * so step/continue can leave a breakpoint the CPU is parked on
     * (set by nd500_dbg_run/nd500_dbg_step, consumed by nd500_cpu_step) */
    uint32_t bp_resume_pc;
    volatile int bp_resume_skip;
    /* A debugger's step over a source line (the DAP adapter, dap_adapter.c line_step_hook):
     * called before every instruction while set; non-zero ends the step there with
     * STOP_STEP. NULL: no step going on. */
    int (*step_hook)(struct Nd500Machine* m, uint32_t pc);
    /* Physical page allocator bookkeeping (nd500_phys_alloc.c). Opaque here so
     * the machine layer does not depend on the allocator; built lazily on first
     * use and released by nd500_phys_alloc_reset(). */
    void* phys_alloc;
    /* PGU / WIP page bitmaps (nd500_page_bits.c). Opaque here for the same
     * reason as phys_alloc; built lazily on first use and released by
     * nd500_page_bits_reset(). */
    void* page_bits;
    /* The CPU lock (machine.c, nd500_cpu_lock): opaque, made with the machine. */
    void* cpu_lock;
    /* A run loop outside machine.c drives this machine's CPU (nd500_cpu_set_external_driver). */
    int external_driver;
    /* Demand-grown segments (nd500_segment_alloc.c): opaque, built at first use, released by
     * nd500_segment_alloc_reset(). */
    void* growable;
    /* A debugger asked the run loop that drives the CPU (external_driver) to stop where it is
     * (nd500_dbg_pause). Read and written with the CPU lock held. */
    int pause_asked;
} Nd500Machine;

/* Get human-readable stop reason string */
const char* nd500_stop_reason_str(StopReason reason);



#endif /* MACHINE_TYPES_H */
