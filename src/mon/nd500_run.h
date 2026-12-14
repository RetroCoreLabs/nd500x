/*
 * nd500_run.h - run one ND-500 program (:DOM) to its end, as a library call (library nd500_run).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Made for sintranx (its src/docs/emulator-run-program-request.md) and used by the nd500x
 * shell itself, so both run a program the same way (docs/RUN-PROGRAM-LIBRARY.md).
 *
 * Nothing here prints or reads the host's standard input or output: the program's terminal
 * bytes go through the ConsoleIO given, and every notice the shell used to print around a run
 * comes back in Nd500RunResult for the caller to print or show.
 *
 * The steps, in order: stage (read the :DOM into the loader), place (put it in the machine),
 * execute (run it to its end), release (give its memory back). nd500_run_program does all four.
 */
#ifndef ND500_RUN_H
#define ND500_RUN_H

#include <stddef.h>
#include <stdint.h>
#include "cpu_protos.h"
#include "../ndlib/ndlib.h"         /* Nd500StagedDom */
#include "nd500_mon_glue.h"
#include <ndmon/mon_config.h>      /* MonDomainInfo */
#include <ndmon/mon_file_table.h>  /* ConsoleIO */
#include <ndmon/mon_dump.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How a run ended. */
typedef enum Nd500RunEnd {
    ND500_RUN_ENDED = 0,      /* the program's own end: MON 0B, or 317B starting another */
    ND500_RUN_MON_STOP,       /* a monitor call stopped it by name (Nd500RunResult.text says which) */
    ND500_RUN_FAULT,          /* the CPU stopped it: a trap with no handler, an illegal instruction */
    ND500_RUN_ABORTED,        /* ESCAPE from the console, or the caller's stop flag */
    ND500_RUN_STEP_LIMIT,     /* max_steps instructions ran */
    ND500_RUN_INPUT_ENDED,    /* it waits for input and none can come any more */
    ND500_RUN_PLACE_FAILED,   /* the staged domain could not be placed */
    ND500_RUN_FAULTS          /* it faulted without end: fatal trap after fatal trap with no
                               * progress (Nd500RunRequest.fault_limit); text has the last 8 */
} Nd500RunEnd;

typedef struct Nd500RunRequest {
    Nd500Machine* machine;
    Nd500Cpu*     cpu;
    const char*   args;               /* the command line after the program name (MON 12B) */
    Nd500StagedDom* staged;           /* the domain to place (NULL: the one default object) */
    const MonDomainInfo* domain;      /* what 421B names, from the staging (NULL: none known) */
    struct MonSession* session;       /* the session it runs in (NULL: the console session) */
    ConsoleIO*    console;            /* its terminal (NULL: the console the session has now) */
    uint64_t      max_steps;          /* 0: no limit */
    volatile int* stop_flag;          /* set non-zero from any thread: the run ends (ABORTED).
                                       * ND500_RUN_STOP_DUMP: and a dump is written (a program
                                       * that hangs and is ended by somebody else).
                                       * A program that waits for input is woken by its console:
                                       * set the flag, then make the console's wait return. */
    /* A breakpoint or watchpoint stop, or a pause (a debugger is attached): return 1 to go on, 0
     * to end the run. NULL: the run ends there (a pause: as ABORTED). Called without the CPU
     * lock. nd500_run_park is what a host does here. */
    int  (*debugger_stop)(void* host);
    void* host;
    /* The CPU's monitor-call handler for the run. NULL: the nd500_mon glue with `session`,
     * collecting its stop notices into the result. The handler the CPU had is put back. */
    Nd500MonHandler mon_handler;
    void*           mon_context;
    /* The glue mon_handler hands the calls to (its stop notice and whether the program ended
     * on its own are read from it at the end of the run). Must be given with mon_handler:
     * without it the end of a MON halt is not known, and the run says so (ND500_RUN_MON_STOP
     * with that text). Not used when mon_handler is NULL (the library's own glue is read). */
    Nd500MonGlue*   mon_glue;
    /* Every ndmonlib call the library makes itself (not the CPU's monitor calls, which go to
     * mon_handler) is made as mon_enter(mon_host, fn, arg): the host runs fn(arg) on the
     * thread that owns the SINTRAN state and returns what fn returned. fn never waits for input:
     * the wait (the console's wait_for_input) is made on the thread that runs the program, between
     * two steps. NULL: fn(arg) is called on the caller's thread. docs/RUN-PROGRAM-LIBRARY.md. */
    int (*mon_enter)(void* mon_host, int (*fn)(void* arg), void* arg);
    void* mon_host;
    /* The name the program is noted under in ndmonlib (MonProgram.name, mon_program_load).
     * NULL: domain->name, or none. */
    const char* program_name;
    /* Fatal traps in a row without progress after which the program is ended
     * (ND500_RUN_FAULTS). 0: ND500_RUN_FAULT_LIMIT; -1: never. Not counted when the CPU has a
     * trap sink. With a debugger attached the run stops there as at a breakpoint
     * (debugger_stop) and a continue starts the count again at the trapping instruction. */
    int fault_limit;
    /* The loader's own diagnostics (ndlib_dom_load_to_machine), NULL: none. */
    void (*load_log)(void* ctx, const char* fmt, ...);
} Nd500RunRequest;

/* Fatal traps in a row without progress that end a program (Nd500FaultLoop, cpu_protos.h). No
 * well-behaved program measured came near: the longest run was 2 (nd-lang docs/measurements/
 * fault-loops-2026-12-02.md). */
#define ND500_RUN_FAULT_LIMIT 1000

#define ND500_RUN_STOP_DUMP 2   /* a value of *stop_flag */

/* What ended an ND500_RUN_ABORTED run (Nd500RunResult.abort). The host prints a different text
 * for each: SINTRAN prints ` *** N500 USER BREAK AT:  <segment> <address>B ***` for an ESCAPE
 * (sintranx PLAN H20, measured on lane 2), and nothing of the kind for a stop from the host. */
typedef enum Nd500RunAbort {
    ND500_RUN_ABORT_NONE = 0,      /* the run did not end as ABORTED */
    ND500_RUN_ABORT_ESCAPE,        /* ESCAPE while the program ran (the console poll) */
    ND500_RUN_ABORT_ESCAPE_INPUT,  /* ESCAPE while it waited for a line from the terminal */
    ND500_RUN_ABORT_STOP_FLAG,     /* the caller's stop_flag */
    ND500_RUN_ABORT_DEBUGGER,      /* a debugger's pause or stop that debugger_stop ended */
    ND500_RUN_ABORT_ESCAPE_CALL,   /* ESCAPE while it waited in a monitor call that ndmonlib ends
                                    * as a user break (MonContext.user_break: 1B, 310B, 503B, 104B);
                                    * p is the call's return address, which SINTRAN prints in
                                    * ` *** N500 USER BREAK WHEN EXECUTING MONITOR CALL AT: ...`
                                    * (sintranx PLAN H20, lane 2 IN01) */
    ND500_RUN_ABORT_CALL_WAIT      /* a monitor call's own wait ended neither woken nor timed out,
                                    * with no stop flag set */
} Nd500RunAbort;

/* What place gives and release takes back. */
typedef struct Nd500Placed {
    void*    seg_backup;
    void*    mmu_backup;
    int      domain;    /* the domain number it was placed in */
    uint32_t start;     /* P at the start */
} Nd500Placed;

typedef struct Nd500RunResult {
    Nd500RunEnd end;
    int         stop_reason;   /* the machine's StopReason at the end */
    uint64_t    steps;         /* instructions run */
    char        text[8192];    /* the stop notice of a monitor call, as the shell printed it, or of
                                * a fault the program did not handle (ND500_RUN_FAULT) */
    /* The dump (ndmonlib docs/dump-files.md): name is set when one was written, why when one
     * should have been and was not; both empty when the ending makes none. */
    MonDumpResult dump;
    /* Which kind of abort it was; ND500_RUN_ABORT_NONE for every other end. */
    Nd500RunAbort abort;
    /* The program counter when the run stopped (every end), the place a user break names:
     * p_segment = P >> 27 and p_address = P & 07777777777B, the split this file's fault text
     * also uses. For an ESCAPE while running it is where the loop was caught. */
    uint32_t    p;
    uint32_t    p_segment;
    uint32_t    p_address;
} Nd500RunResult;

/* Stage the :DOM at host path `path` (<root>/<USER>/<NAME>.DOM) and fill *info.
 * 1 staged; -2 with why[] set. */
int nd500_run_stage_dom(const char* path, MonDomainInfo* info, char* why, size_t whyn);

/* The same into `staged`, an object of the caller's (ndlib_staged_new). */
int nd500_run_stage_dom_to(Nd500StagedDom* staged, const char* path, MonDomainInfo* info, char* why,
                           size_t whyn);

/* The same for a program started by `user` (the logged-in user; NULL or empty: not known). A free
 * segment the domain names without a user is looked for in the domain's folder, then SYSTEM's; when
 * it is not there and the domain is another user's, the refusal names it with the domain's user in
 * front (lane 2, nd-lang docs/measurements/core-round33-2026-12-14.md). */
int nd500_run_stage_dom_as(Nd500StagedDom* staged, const char* path, const char* user,
                           MonDomainInfo* info, char* why, size_t whyn);

/* Fill *info for a staged domain: the user whose directory held it, its name, old format or
 * not (then 421B names its segment), the segments it uses. */
void nd500_run_domain_info(const char* owner, const char* name, int old_format, MonDomainInfo* info);
void nd500_run_domain_info_of(Nd500StagedDom* staged, const char* owner, const char* name,
                              int old_format, MonDomainInfo* info);

/* Place the staged domain. 0 placed; -1 not (the machine is as it was). */
int nd500_run_place(const Nd500RunRequest* req, Nd500Placed* placed);

/* Run the placed program to its end. Returns res->end. */
Nd500RunEnd nd500_run_execute(const Nd500RunRequest* req, Nd500RunResult* res);

/* Give back what place took: the MMU tables, the pages, the domain number. */
void nd500_run_release(const Nd500RunRequest* req, Nd500Placed* placed);

/* All four steps for the :DOM at `path`, staged into req->staged or, when that is NULL, an object
 * of the run's own. why[] says why a staging failed. */
Nd500RunEnd nd500_run_program(const Nd500RunRequest* req, const char* path, Nd500RunResult* res,
                              char* why, size_t whyn);

/* ---- The machine and CPU a program runs on ----------------------------------------------- */

/* The memory `nd500x --shell` gives the machine: 16 MB of physical memory. */
#define ND500_RUN_MACHINE_MEMORY (16u * 1024u * 1024u)

/* Set up `machine` and `cpu` as `nd500x --shell` does: the monitor-call services, nd500_machine_init with
 * `mem_size` bytes (0: ND500_RUN_MACHINE_MEMORY), nd500_cpu_init, the glue as the CPU's MON
 * handler for `glue` (NULL: the console session), nd500_cpu_reset. Everything is in the two
 * structs the caller owns; the services are one table per process and the same for every
 * machine. ndmonlib's own mon_init() is not called: it resets the SINTRAN state of the whole
 * process, which is the caller's to do once; the SINTRAN file tables are not touched, so other
 * machines' sessions keep their files. Segment 31 (the MON calls) is set up per program
 * by the :DOM loader (ndlib_dom_loader.c) when nd500_run_place places a domain. */
void nd500_run_machine_start(Nd500Machine* machine, Nd500Cpu* cpu, Nd500MonGlue* glue,
                             uint32_t mem_size);

/* For debugger_stop: wait until a debugger's continue (1), or until *stop_flag is set (0, the run
 * ends as ABORTED). stop_flag may be NULL. Holds no lock while it waits. */
int nd500_run_park(Nd500Machine* machine, volatile int* stop_flag);

/* Give back what nd500_run_machine_start took: the CPU's tables, then the machine's memory. */
void nd500_run_machine_stop(Nd500Machine* machine, Nd500Cpu* cpu);

#ifdef __cplusplus
}
#endif

#endif /* ND500_RUN_H */
