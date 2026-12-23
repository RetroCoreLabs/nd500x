/*
 * nd500_mon_glue.h - the ND-500 CPU's monitor calls answered by ndmonlib (library nd500_mon).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * The glue between the CPU's registers and memory and ndmonlib's MonContext: the memory
 * callbacks, the dispatch, and the wait, halt and break handling. The CPU library (nd500_cpu)
 * holds none of it; whoever creates the CPU gives it this handler (docs/RUN-PROGRAM-LIBRARY.md).
 */
#ifndef ND500_MON_GLUE_H
#define ND500_MON_GLUE_H

#include <stdint.h>
#include "cpu_protos.h"
#include "nd500_mon_sintran.h"
#include <ndmon/mon_wait.h>

#ifdef __cplusplus
extern "C" {
#endif

struct MonSession;

/* The context of nd500_mon_glue_call. */
typedef struct Nd500MonGlue {
    struct MonSession* session;  /* the session the calls are made for; NULL: the console session */
    int  collect_stop;           /* 1: the stop notices go into stop_text, not to stdout */
    char stop_text[8192];        /* the stop notices of the call that stopped the program */
    int  program_ended;          /* the last halt was the program's own end (MON 0B, or 317B starting another) */
    int  user_break;             /* the last halt was ESCAPE in a call that waited (1B, 310B, 503B, 104B):
                                  * MonContext.user_break, a user break, not a stop (sintranx PLAN H20) */
    MonWaitState wait;           /* a call's own wait (ndmonlib mon_wait.h); nd500_run_execute makes it */
    uint64_t cpu_reported;       /* the CPU's instruction count at the last monitor call (mon_cpu_executed) */
} Nd500MonGlue;

/* The monitor-call handler (Nd500MonHandler). context is an Nd500MonGlue*, or NULL for the
 * console session with the notices on stdout. A host that queues the call for another thread
 * (sintranx) calls this on that thread while the CPU's thread waits. */
int nd500_mon_glue_call(void* context, Nd500Cpu* cpu, const Nd500MonCall* call,
                        uint32_t* out_resolved);

/* The services table backed by ndmonlib (file table, trace console, log, names). */
const Nd500MonServices* nd500_mon_glue_services(void);

/* Give the process the services (when not given yet: also the first file-table set-up) and
 * the CPU the handler with glue as its context (NULL: the console session). */
void nd500_mon_install(Nd500Cpu* cpu, Nd500MonGlue* glue);

/* A stop reason in lines of at most 80 characters, each "[STOP] " and part of it, broken at a space;
 * line is called once per line (no new line in s). */
void nd500_stop_wrap(const char* text, void (*line)(void* arg, const char* s), void* arg);
/* The same lines, each with a new line, added to the end of out (a NUL-ended text of size bytes). */
void nd500_stop_text_append(char* out, size_t size, const char* reason);

#ifdef __cplusplus
}
#endif

#endif /* ND500_MON_GLUE_H */
