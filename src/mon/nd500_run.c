/*
 * nd500_run.c - run one ND-500 program (:DOM) to its end, as a library call (nd500_run.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Moved out of the nd500x shell (src/frontend/nd500x/nd500x_shell.c, run_staged and the
 * staging helpers) on 2026-12-01 so that sintranx can run a program on a console of its own
 * (docs/RUN-PROGRAM-LIBRARY.md). The steps and their order are the shell's; what the shell
 * printed is now given back in Nd500RunResult and printed by the shell.
 */

#include "nd500_run.h"
#include <time.h>
#include "nd500_dump.h"
#include "nd500_mon_glue.h"
#include "nd500_mmu.h"
#include "nd500_domain.h"
#include "../machine/machine_protos.h"
#include "../ndlib/ndlib.h"
#include "nd500_dom.h"

#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_file_table.h>
#include <ndmon/mon_session.h>
#include <ndmon/mon_terminal_state.h>
#include <mon_terminal_input.h>

#include <stdio.h>
#include <string.h>
#include <strings.h>
#ifdef _WIN32
#include <io.h>
#ifndef F_OK
#define F_OK 0
#endif
#else
#include <unistd.h>
#endif
#include <ctype.h>

static void upper(char* s) {
    for (; *s; s++) *s = (char)toupper((unsigned char)*s);
}

void nd500_run_domain_info_of(Nd500StagedDom* staged, const char* owner, const char* name,
                              int old_format, MonDomainInfo* info) {
    memset(info, 0, sizeof *info);
    snprintf(info->owner, sizeof info->owner, "%s", owner);
    snprintf(info->name, sizeof info->name, "%s", name);
    upper(info->owner);
    upper(info->name);
    info->old_format = old_format;
    /* An old-format domain: 421B names its segment, not the domain (lane 2, nd-lang
     * docs/measurements/moncall-421b-old-format-2026-12-01.md). */
    if (old_format)
        (void)ndlib_staged_old_segment(staged, info->segment_name, sizeof info->segment_name,
                                       info->segment_owner, sizeof info->segment_owner);
    for (int s = 0; s < 32; s++) {
        int used = 0;
        if (ndlib_staged_segment_info(staged, s, NULL, NULL, NULL, NULL, NULL, &used) == 0 && used)
            info->segment_mask |= 1u << s;
    }
    info->known = 1;
}

void nd500_run_domain_info(const char* owner, const char* name, int old_format, MonDomainInfo* info) {
    nd500_run_domain_info_of(ndlib_staged_default(), owner, name, old_format, info);
}

/* The last folder separator of a host path, or NULL. On Windows '\' is a separator as well as
 * '/': ndmonlib's path translation writes '\' between the parts there (ndmonlib mon_path.c
 * PATH_SEP), so a domain path from sintranx reads like "D:/a/_temp/tmp/sx1\SYSTEM\ONE.DOM".
 * Splitting that on '/' alone took "tmp" as the owner (sintranx CI run 51856848379, windows:
 * "owner TMP old_format 0, want SYSTEM 0"). Elsewhere '\' is an ordinary file name character,
 * the same rule as sintranx sx_path_base (sintranx BUGS S101). */
static char* last_sep(char* path) {
    char* last = NULL;
    for (char* p = path; *p != '\0'; p++) {
#ifdef _WIN32
        if (*p == '/' || *p == '\\') last = p;
#else
        if (*p == '/') last = p;
#endif
    }
    return last;
}

/* <root>/<USER>/<NAME>.DOM -> owner USER, name NAME */
static void domain_info_from_path(Nd500StagedDom* staged, const char* path, MonDomainInfo* info) {
    char tmp[1024], owner[64], fname[128];
    snprintf(tmp, sizeof tmp, "%s", path);
    char* slash = last_sep(tmp);
    if (!slash) { memset(info, 0, sizeof *info); return; }
    *slash = '\0';
    snprintf(fname, sizeof fname, "%s", slash + 1);
    char* dot = strrchr(fname, '.');
    if (dot) *dot = '\0';
    char* up = last_sep(tmp);
    const char* user = up ? up + 1 : tmp;
    /* A folder name that does not fit is not a SINTRAN user name: no owner, as for a
     * path with no folder at all, rather than a cut-off name. */
    if (strlen(user) >= sizeof owner) { memset(info, 0, sizeof *info); return; }
    memcpy(owner, user, strlen(user) + 1);
    nd500_run_domain_info_of(staged, owner, fname, 0, info);
}

/* A domain that links a free segment (a :SEG file of its own) is not run without it. SINTRAN III
 * VSX/500 L on nd100x (lane 2, 2026-12-02) refused BM-FILERE-B02, whose BM-FILERE-XX-B02:SEG is
 * not on the pack, with "BM-FILERE-XX-B02:SEG" (the quotes included) and FREE SEGMENT NOT FOUND;
 * nd500x ran it without the segment. The file is looked for in the folder of the user in the
 * name, or the domain's own folder and then SYSTEM's, never the folder of the user who started it
 * (lane 2, nd-lang docs/measurements/core-round33-2026-12-14.md). A segment that is there is placed into
 * the domain (ndlib_staged_place_free_segment). 0 all placed or nothing linked, -2 with why[] set. */
/* The file part of a host path: the texts a user sees name the file, never the host folder that
 * holds it (sintranx BUGS S76). */
static const char* file_part(const char* path) {
    const char* slash = last_sep((char*)path);
    return slash ? slash + 1 : path;
}

static int check_linked_segments(Nd500StagedDom* staged, const char* path, const char* run_by, char* why,
                                 size_t whyn) {
    for (int s = 0; s < 32; s++) {
        char name[128];
        const int r = ndlib_staged_linked_segment(staged, s, name, sizeof name);
        if (r == 0) continue;
        if (r < 0) {
            snprintf(why, whyn, "%s: segment %d links a free segment whose name cannot be read", file_part(path), s);
            return -2;
        }
        char dir[1024], user[64] = "", file[128];
        snprintf(dir, sizeof dir, "%s", path);
        char* slash = last_sep(dir);
        if (slash) *slash = '\0';
        else       snprintf(dir, sizeof dir, ".");
        const char* base = name;
        const char* close = (name[0] == '(') ? strchr(name, ')') : NULL;
        if (close) {
            snprintf(user, sizeof user, "%.*s", (int)(close - name - 1), name + 1);
            base = close + 1;
        }
        snprintf(file, sizeof file, "%s", base);
        char* colon = strchr(file, ':');
        if (colon) *colon = '.';
        char own[1300], other[1300];
        snprintf(own, sizeof own, "%s/%s", dir, file);
        snprintf(other, sizeof other, "%s/../%s/%s", dir, user[0] ? user : "SYSTEM", file);
        const char* found = (!user[0] && access(own, F_OK) == 0) ? own : (access(other, F_OK) == 0 ? other : NULL);
        if (found) {
            if (ndlib_staged_place_free_segment(staged, s, found, name, why, whyn) != 0) return -2;
            continue;
        }
        /* Lane 2 (nd-lang docs/measurements/core-round33-2026-12-14.md): ND (SYSTEM)BM-FILERE-B02 typed by
         * LANE2 gives "(SYSTEM)BM-FILERE-XX-B02:SEG"; a LANE2 copy of the same domain gives the name bare.
         * So a name with no user gets the domain's user in front when that is not the one who started it. */
        const char* owner = strrchr(dir, '/');
        owner = owner ? owner + 1 : dir;
        if (!close && run_by && run_by[0] && strcasecmp(owner, run_by) != 0)
            snprintf(why, whyn, "\"(%s)%s\"\nFREE SEGMENT NOT FOUND", owner, name);
        else
            snprintf(why, whyn, "\"%s\"\nFREE SEGMENT NOT FOUND", name);
        return -2;
    }
    return 0;
}

int nd500_run_stage_dom(const char* path, MonDomainInfo* info, char* why, size_t whyn) {
    return nd500_run_stage_dom_to(ndlib_staged_default(), path, info, why, whyn);
}

int nd500_run_stage_dom_to(Nd500StagedDom* staged, const char* path, MonDomainInfo* info, char* why,
                           size_t whyn) {
    return nd500_run_stage_dom_as(staged, path, NULL, info, why, whyn);
}

int nd500_run_stage_dom_as(Nd500StagedDom* staged, const char* path, const char* user,
                           MonDomainInfo* info, char* why, size_t whyn) {
    if (ndlib_staged_load_header(staged, path) != 0) { snprintf(why, whyn, "DOM load failed: %s", file_part(path)); return -2; }
    if (ndlib_staged_load_segments(staged) != 0) { snprintf(why, whyn, "DOM segment load failed: %s", file_part(path)); return -2; }
    if (check_linked_segments(staged, path, user, why, whyn) != 0) return -2;
    domain_info_from_path(staged, path, info);
    return 1;
}

int nd500_run_place(const Nd500RunRequest* req, Nd500Placed* placed) {
    memset(placed, 0, sizeof *placed);
    placed->domain = -1;

    /* Snapshot the physical-page allocator AND the MMU tables (PST +
     * capabilities). Every program run consumes fresh watermark pages
     * (bounded-DATA reserve + page tables + MON segments, ~1 MB+) that were
     * never reclaimed when the program exited - after ~11 runs in one session
     * the 16 MB machine was exhausted and every further load failed with
     * "DOM configuration failed". Restoring the allocator alone is not
     * enough: the dead run's PST entries still reference its pages, so
     * find_highest_used_pfn re-seeds the watermark ABOVE them and the leak
     * ratchets on. A run leaves nothing live behind (files are written back
     * at MON 0B LEAVE), so roll BOTH back when the program exits. */
    placed->seg_backup = nd500_segment_alloc_state_save(req->machine);
    placed->mmu_backup = nd500_mmu_state_save(req->cpu);

    /* Placing the domain rewrites the CPU registers, the PST and the
     * capabilities; a DAP read landing in the middle of that sees neither the
     * old program nor the new one. Hold the CPU lock across the load too. */
    nd500_cpu_lock(req->machine);
    Nd500TrapState* trap_before = nd500_trap_bind(&req->cpu->trap);
    int rc = ndlib_staged_load_to_machine(req->staged ? req->staged : ndlib_staged_default(),
                                          req->machine, req->cpu, -1, req->load_log, NULL,
                                          &placed->start, &placed->domain);
    (void)nd500_trap_bind(trap_before);
    if (rc != 0) {
        nd500_mmu_state_restore(req->cpu, placed->mmu_backup);
        nd500_segment_alloc_state_restore(placed->seg_backup);
        nd500_cpu_unlock(req->machine);
        placed->seg_backup = NULL;
        placed->mmu_backup = NULL;
        return -1;
    }
    nd500_cpu_unlock(req->machine);
    return 0;
}

/* A program suspended on a DEVICE-0 read (MON 1B INBT, logical device 0 = the
 * SINTRAN command buffer) once its command line is used up: SINTRAN refills a background
 * program's command buffer with the next line typed at the terminal. That step is ndmonlib's
 * mon_feed_typed_line (moved there from this file on 2026-12-04 so that sintranx's .snx
 * programs use the same copy; the comment there says why it is not done inside INBT). It takes
 * what has come and never waits; the waits between the steps are made by the run loop on the
 * CPU's own thread (run_wait_input), and the line so far is kept in the step's arguments.
 * Answers: MON_FEED_LINE a line was fed, MON_FEED_ENDED nothing can ever arrive,
 * MON_FEED_ESCAPE an ESCAPE user break (the caller aborts the program back to '@'),
 * MON_FEED_MORE the line has no RETURN yet. */

/* ---- The library's own ndmonlib calls, each one made through mon_enter -----------------
 * Every ndmonlib call this file makes is in one of the steps below, and each step is
 * run as req->mon_enter(req->mon_host, step, &args): a host that keeps the SINTRAN state on
 * one thread of its own (sintranx) runs it there. Each step serves the run's session for
 * its own calls and puts back the session served before, so nothing is left served between
 * steps. The CPU's monitor calls are not here: they go to the CPU's mon_handler. */

/* The host's stop flag, which any thread may set. */
static int stop_asked(const Nd500RunRequest* req) {
    return req->stop_flag && __atomic_load_n(req->stop_flag, __ATOMIC_ACQUIRE);
}

typedef struct RunMonArgs {
    const Nd500RunRequest* req;
    MonInputWait wait;    /* run_mon_wait_begin: what the program's thread waits for */
    MonTypedLine line;    /* run_mon_feed: the device-0 line so far */
    int          got;     /* run_mon_feed: what the wait gave */
    MonDump*       dump;        /* run_mon_dump_*: */
    MonDumpResult* dump_result;
} RunMonArgs;

static int run_mon(const Nd500RunRequest* req, int (*fn)(void* arg), RunMonArgs* a) {
    a->req = req;
    return req->mon_enter ? req->mon_enter(req->mon_host, fn, a) : fn(a);
}

/* Before the first instruction: the program is noted as loaded (MonProgram), its
 * arguments, its domain, its terminal and the scratch file. */
static int run_mon_begin(void* arg) {
    const Nd500RunRequest* req = ((RunMonArgs*)arg)->req;
    MonSession* served_before = mon_session_serve(req->session);

    /* Hand the typed arguments to the program the SINTRAN way. First, since the program record
     * keeps a copy of them. */
    mon_set_command_buffer(req->args ? req->args : "");

    /* The program record of the session, as nd100x's loader fills it (nd100_run.c,
     * nd100x_ndmon_program_loaded). ND-500 has no start word there (mon_session.h); the
     * domain is set just after, by mon_config_set_domain, which mon_program_load keeps. */
    const char* name = req->program_name ? req->program_name
                     : (req->domain && req->domain->name[0]) ? req->domain->name : NULL;
    mon_program_load(MON_CPU_ND500, name, 0);

    mon_config_set_domain(req->domain);
    if (req->console) mon_file_table_set_console(req->console);
    /* A host that runs these steps on a thread of its own must not have that thread wait for a
     * key inside a monitor call (503B, 511B): the run loop waits. */
    mon_session()->reads_wait_outside = (req->mon_enter != NULL);

    /* Re-establish the always-open scratch (file 100 = SCRATCH64) before EACH
     * program. A program's MON 0B LEAVE runs close_all_for_exit -> file-table
     * reset, which closes EVERY open file including the scratch and never
     * reopens it. It is opened once at MON init, so only the FIRST program had
     * it; a SECOND program in the same session (a 2nd compile, or the linker
     * after NC) then failed at startup with SINTRAN error 132B (no file opened
     * with this number). Reopen it here if it is gone. It is the terminal's own
     * scratch file (SCRATCHnn), kept with its pages between the programs of a
     * log-in as SINTRAN III keeps it (ndmonlib mon_open_terminal_scratch_file). */
    (void)mon_ensure_scratch_file();
    (void)mon_session_serve(served_before);
    return 0;
}

/* Every 16K instructions: was ESCAPE pressed on the run's terminal? 1 yes. */
static int run_mon_poll_break(void* arg) {
    const Nd500RunRequest* req = ((RunMonArgs*)arg)->req;
    MonSession* served_before = mon_session_serve(req->session);
    int brk = mon_console_poll_user_break() ? 1 : 0;
    (void)mon_session_serve(served_before);
    return brk;
}

/* The program waits for input (STOP_WAIT_INPUT): note what to wait for. Never waits. */
static int run_mon_wait_begin(void* arg) {
    RunMonArgs* a = (RunMonArgs*)arg;
    MonSession* served_before = mon_session_serve(a->req->session);
    mon_console_wait_begin(&a->wait);
    (void)mon_session_serve(served_before);
    return 0;
}

/* Device 0, after a wait: take what has come of the line (mon_feed_typed_line). When the line is
 * not whole, also note what to wait for next. */
static int run_mon_feed(void* arg) {
    RunMonArgs* a = (RunMonArgs*)arg;
    MonSession* served_before = mon_session_serve(a->req->session);
    int r = mon_feed_typed_line(&a->line, a->got);
    if (r == MON_FEED_MORE) mon_console_wait_begin(&a->wait);
    (void)mon_session_serve(served_before);
    return r;
}

/* Resume decision for a STOP_WAIT_INPUT suspend, on the CPU's thread: device 0 refills the
 * command buffer from the console; for any other device the retried read takes the byte itself.
 * The wait is made here, outside mon_enter, so the host's SINTRAN thread serves other programs
 * meanwhile; the host ends it by setting stop_flag and making the console's wait return.
 * 1 resume, 0 input ended, -1 ESCAPE or the stop flag. */
static int run_wait_input(const Nd500RunRequest* req, RunMonArgs* a, uint32_t device) {
    memset(&a->line, 0, sizeof a->line);
    (void)run_mon(req, run_mon_wait_begin, a);
    for (;;) {
        a->got = mon_console_wait_block(&a->wait);
        if (stop_asked(req)) return -1;
        if (device != 0) return a->got ? 1 : 0;
        const int r = run_mon(req, run_mon_feed, a);
        if (r == MON_FEED_LINE) nd500_fault_loop_progress(req->cpu);   /* terminal input */
        if (r != MON_FEED_MORE) return r;
    }
}

/* A call's own wait (ndmonlib mon_wait.h), on the CPU's thread. The stop flag is looked at before
 * it too: a host that set it moves the wait's counter as well, so one set later is not lost.
 * 1 make the call again, -1 the run is aborted. */
static int run_call_wait(const Nd500RunRequest* req, MonWaitState* w) {
    if (stop_asked(req)) return -1;
    const MonWaitResult r = mon_wait_make(w);
    if (stop_asked(req) || (r != MON_WAIT_WOKEN && r != MON_WAIT_TIMEOUT)) return -1;
    return 1;
}

/* After the run: no domain is active in the session any more. */
static int run_mon_release(void* arg) {
    const Nd500RunRequest* req = ((RunMonArgs*)arg)->req;
    MonSession* served_before = mon_session_serve(req->session);
    mon_config_set_domain(NULL);
    mon_session()->reads_wait_outside = false;
    (void)mon_session_serve(served_before);
    return 0;
}

static int is_debugger_stop(int reason) {
    return reason == STOP_FAULTS_WITHOUT_END ||   /* only a debugger goes on after it */
           reason == STOP_BREAKPOINT ||
           reason == STOP_STEP ||
           reason == STOP_WATCHPOINT_READ ||
           reason == STOP_WATCHPOINT_WRITE ||
           reason == STOP_WATCHPOINT_REGISTER;
}

int nd500_run_park(Nd500Machine* m, volatile int* stop_flag) {
    for (;;) {
        /* run_flag and stop_reason are the debugger's too, under the CPU lock */
        nd500_cpu_lock(m);
        const int resume = m->run_flag;
        const int stop = !resume && stop_flag && __atomic_load_n(stop_flag, __ATOMIC_ACQUIRE);
        if (resume) m->stop_reason = STOP_NONE;
        if (stop) m->stop_reason = STOP_USER_REQUESTED;
        nd500_cpu_unlock(m);
        if (resume) return 1;
        if (stop) return 0;
        const struct timespec ts = {0, 10000000}; /* 10 ms */
        nanosleep(&ts, NULL);
    }
}

/* The name of a fatal trap by its number (cpu_protos.h TRAP_*), as the ND-500 manual has it. */
static const char* fatal_trap_name(unsigned number) {
    switch (number) {
        case 30: return "disable process switch timeout";
        case 31: return "disable process switch error";
        case 32: return "index scaling error";
        case 33: return "illegal instruction code";
        case 34: return "illegal operand specifier";
        case 35: return "instruction sequence error";
        case 36: return "protect violation";
        case 37: return "trap handler missing";
        case 38: return "page fault";
        case 39: return "power failure";
        case 40: return "processor fault";
        case 41: return "hardware fault";
        default: return "trap";
    }
}

/* The stop notice of a program that faulted without end: how many, and the last ones, oldest
 * first; addresses as segment and octal address, as SINTRAN III prints them. */
static void faults_text(const Nd500FaultLoop* f, char* out, size_t size) {
    char reason[160];
    snprintf(reason, sizeof reason, "faults without end: %u traps in a row and no progress; the last %u:",
             (unsigned)f->count, (unsigned)(f->total < ND500_FAULT_LOOP_KEPT ? f->total : ND500_FAULT_LOOP_KEPT));
    if (size == 0u) return;
    out[0] = '\0';
    nd500_stop_text_append(out, size, reason);
    size_t n = strlen(out);
    const uint64_t first = f->total > ND500_FAULT_LOOP_KEPT ? f->total - ND500_FAULT_LOOP_KEPT : 0;
    for (uint64_t i = first; i < f->total && n < size; i++) {
        const unsigned at = (unsigned)(i % ND500_FAULT_LOOP_KEPT);
        const uint32_t p = f->last[at].pc, d = f->last[at].data;
        n += (size_t)snprintf(out + n, size - n,
                              "  %oB %s: at program address %u %oB, data address %u %oB\n",
                              (unsigned)f->last[at].trap, fatal_trap_name(f->last[at].trap),
                              (unsigned)(p >> 27), (unsigned)(p & 0x07FFFFFFu), (unsigned)(d >> 27),
                              (unsigned)(d & 0x07FFFFFFu));
    }
}

/* ---- The dump (nd500_dump.h) ------------------------------------------------------------ */

static int run_mon_dump_begin(void* arg) {
    RunMonArgs* a = (RunMonArgs*)arg;
    return mon_dump_begin(a->dump, a->req->session, a->dump_result);
}

static int run_mon_dump_piece(void* arg) {
    RunMonArgs* a = (RunMonArgs*)arg;
    return mon_dump_write_piece(a->dump, a->dump_result);
}

static int run_mon_dump_end(void* arg) {
    RunMonArgs* a = (RunMonArgs*)arg;
    mon_dump_end(a->dump, a->dump_result);
    return 0;
}

static int end_makes_dump(const Nd500RunRequest* req, Nd500RunEnd end) {
    switch (end) {
        case ND500_RUN_FAULT:
            return !is_debugger_stop(req->machine->stop_reason);
        case ND500_RUN_MON_STOP:
            /* a host handler without its glue: the program's own end cannot be told from a stop */
            return req->machine->stop_reason != STOP_MON_HALT || !req->mon_handler || req->mon_glue;
        case ND500_RUN_FAULTS:
        case ND500_RUN_STEP_LIMIT:
            return 1;
        case ND500_RUN_ABORTED:
            return req->stop_flag &&
                   __atomic_load_n(req->stop_flag, __ATOMIC_ACQUIRE) == ND500_RUN_STOP_DUMP;
        default:
            return 0;
    }
}

/* The CPU's part and the bytes on this thread; the session's part and the writing, a piece at a
 * time, where the host runs the ndmonlib calls. Nothing here changes how the run ended. */
static void run_dump(const Nd500RunRequest* req, RunMonArgs* a, Nd500RunResult* res) {
    a->dump_result = &res->dump;
    a->dump = mon_dump_new(MON_DUMP_KIND_ND500);
    if (!a->dump) {
        snprintf(res->dump.why, sizeof res->dump.why, "no memory for it");
        return;
    }
    nd500_cpu_lock(req->machine);
    nd500_dump_cpu(a->dump, req->cpu, res);
    nd500_cpu_unlock(req->machine);
    int r = run_mon(req, run_mon_dump_begin, a);
    if (r == 0) r = mon_dump_assemble(a->dump, &res->dump);
    if (r == 0) {
        do r = run_mon(req, run_mon_dump_piece, a);
        while (r == 1);
    }
    (void)run_mon(req, run_mon_dump_end, a);
    mon_dump_free(a->dump);
    a->dump = NULL;
}

Nd500RunEnd nd500_run_execute(const Nd500RunRequest* req, Nd500RunResult* res) {
    Nd500Machine* m = req->machine;
    Nd500Cpu* cpu = req->cpu;
    memset(res, 0, sizeof *res);
    RunMonArgs mon_args;
    memset(&mon_args, 0, sizeof mon_args);

    /* The CPU's handler for the run: the caller's, or the glue for this session. */
    Nd500MonHandler handler_before = cpu->mon_handler;
    void* context_before = cpu->mon_context;
    Nd500MonGlue glue;
    memset(&glue, 0, sizeof glue);
    glue.session = req->session;
    glue.collect_stop = 1;
    if (req->mon_handler) nd500_cpu_set_mon_handler(cpu, req->mon_handler, req->mon_context);
    else                  nd500_cpu_set_mon_handler(cpu, nd500_mon_glue_call, &glue);
    /* The glue the end of the run is read from: the host's with a host handler. */
    Nd500MonGlue* end_glue = req->mon_handler ? req->mon_glue : &glue;
    if (end_glue) {
        memset(&end_glue->wait, 0, sizeof end_glue->wait);
        end_glue->wait.makes_waits = 1;
        end_glue->user_break = 0;
        end_glue->wait.stop = req->stop_flag;
    }

    (void)run_mon(req, run_mon_begin, &mon_args);

    m->run_flag = 1;
    m->pause_asked = 0;
    m->stop_reason = STOP_NONE;
    /* Every program starts its own count; a program run from inside another's monitor call
     * leaves the other's as it was. */
    const Nd500FaultLoop fault_loop_before = cpu->fault_loop;
    nd500_fault_loop_start(cpu, req->fault_limit < 0    ? 0u
                                : req->fault_limit == 0 ? (uint32_t)ND500_RUN_FAULT_LIMIT
                                                        : (uint32_t)req->fault_limit);
    uint64_t steps = 0;
    Nd500RunEnd end = ND500_RUN_FAULT;
    int decided = 0;
    Nd500RunAbort abort_kind = ND500_RUN_ABORT_NONE;   /* which kind, when end is ABORTED */
    /* The traps of this run are this CPU's own, whatever else runs in the process. */
    Nd500TrapState* trap_before = nd500_trap_bind(&cpu->trap);
    const int trap_bound_before = cpu->trap_bound;
    cpu->trap_bound = 1;
    /* This loop is what advances the CPU. Hold the CPU lock while stepping so a
     * DAP register/memory read on the server thread cannot observe a
     * half-updated Nd500Cpu, hand it over every 4K instructions so such a read
     * actually gets in, and drop it entirely while blocked waiting for input
     * (which can be indefinite). A monitor-call handler runs inside the step
     * with the lock held, so it may block and nothing else touches the CPU. */
    /* Claim the CPU so a DAP continue resumes THIS loop instead of starting a
     * second one in nd500_dbg_run. Cleared when the program exits. */
    const int driver_before = nd500_cpu_has_external_driver(m);   /* a run inside a run */
    nd500_cpu_set_external_driver(m, 1);
    nd500_cpu_lock(m);
    while (m->run_flag || m->pause_asked) {
        if (m->pause_asked) {   /* a debugger's pause: wait here, or end as it was asked to */
            m->pause_asked = 0;
            m->run_flag = 0;
            int go_on = 0;
            if (req->debugger_stop) {
                int held = nd500_cpu_lock_suspend(m);
                go_on = req->debugger_stop(req->host);
                nd500_cpu_lock_resume(m, held);
            }
            if (go_on) continue;
            m->stop_reason = STOP_USER_REQUESTED;
            end = ND500_RUN_ABORTED; decided = 1; abort_kind = ND500_RUN_ABORT_DEBUGGER;
            break;
        }
        if (req->max_steps && steps >= req->max_steps) { end = ND500_RUN_STEP_LIMIT; decided = 1; break; }
        int ok = nd500_cpu_step(cpu);
        steps++;
        if ((steps & 0xFFF) == 0) {
            nd500_cpu_lock_yield(m);
            if (stop_asked(req)) {
                m->run_flag = 0;
                m->stop_reason = STOP_USER_REQUESTED;
                end = ND500_RUN_ABORTED; decided = 1; abort_kind = ND500_RUN_ABORT_STOP_FLAG;
                break;
            }
        }
        /* Asynchronous ESCAPE user-break: a compute-bound program never issues a
         * terminal read, so the INBT/DVINST escape check can't fire. Poll the
         * console every so often; if the user pressed ESCAPE and escape is
         * enabled on the terminal, abort like real SINTRAN's driver-level
         * user-break. Poll interval keeps overhead negligible. */
        if ((steps & 0x3FFF) == 0 && run_mon(req, run_mon_poll_break, &mon_args)) {
            m->run_flag = 0;
            m->stop_reason = STOP_USER_REQUESTED;
            end = ND500_RUN_ABORTED; decided = 1; abort_kind = ND500_RUN_ABORT_ESCAPE;
            break;
        }
        /* Interactive terminal read with no input: the MON call suspended the
         * process (STOP_WAIT_INPUT) - block for the user's line, then resume and
         * retry the read. This MUST be checked regardless of cpu_step's return:
         * a suspended step returns "ok" while clearing run_flag, so checking it
         * only on the failure branch would let the program fall out and exit. */
        if (m->stop_reason == STOP_WAIT_INPUT) {
            int held = nd500_cpu_lock_suspend(m);
            const int call_wait = end_glue && end_glue->wait.pending;
            int resume = call_wait ? run_call_wait(req, &end_glue->wait)
                                   : run_wait_input(req, &mon_args, m->stop_data);
            nd500_cpu_lock_resume(m, held);
            if (resume > 0) {
                m->stop_reason = STOP_NONE;
                m->run_flag = 1;
                continue;
            }
            if (resume < 0) {
                m->stop_reason = STOP_USER_REQUESTED;
                end = ND500_RUN_ABORTED;
                /* -1 from the input wait without the flag is MON_FEED_ESCAPE */
                abort_kind = stop_asked(req) ? ND500_RUN_ABORT_STOP_FLAG
                             : call_wait     ? ND500_RUN_ABORT_CALL_WAIT
                                             : ND500_RUN_ABORT_ESCAPE_INPUT;
            } else {
                end = ND500_RUN_INPUT_ENDED;   /* no more input can ever arrive (EOF) */
            }
            decided = 1;
            break;
        }
        if (m->stop_reason == STOP_MON_HALT) break;
        if (is_debugger_stop(m->stop_reason)) {
            const StopReason was = m->stop_reason;
            if (req->debugger_stop) {
                int held = nd500_cpu_lock_suspend(m);
                int go_on = req->debugger_stop(req->host);
                nd500_cpu_lock_resume(m, held);
                if (go_on) {
                    if (was == STOP_FAULTS_WITHOUT_END) {
                        /* Make the trapping instruction again, its trap to the program. */
                        nd500_trap_clear();
                        cpu->PC = m->stop_addr;
                        nd500_fault_loop_progress(cpu);
                    }
                    continue;
                }
            }
            if (m->stop_reason == STOP_USER_REQUESTED) {
                end = ND500_RUN_ABORTED; decided = 1; abort_kind = ND500_RUN_ABORT_DEBUGGER;
            }
            break;
        }
        if (!ok) break;
    }
    nd500_cpu_unlock(m);
    if (end_glue) end_glue->wait.makes_waits = 0;
    nd500_cpu_set_external_driver(m, driver_before);

    if (!decided) {
        if (m->stop_reason == STOP_MON_HALT && end_glue && end_glue->user_break) {
            /* ESCAPE ended the program in a call that waited (ndmonlib MonContext.user_break):
             * SINTRAN's user break in a monitor call, not a stop. P is the call's return address
             * (the glue's out_resolved), the one SINTRAN prints (sintranx PLAN H20). */
            end = ND500_RUN_ABORTED;
            abort_kind = ND500_RUN_ABORT_ESCAPE_CALL;
        } else if (m->stop_reason == STOP_MON_HALT)
            end = (end_glue && end_glue->program_ended) ? ND500_RUN_ENDED : ND500_RUN_MON_STOP;
        else if (m->stop_reason == STOP_MON_UNIMPLEMENTED)
            end = ND500_RUN_MON_STOP;
        else if (m->stop_reason == STOP_FAULTS_WITHOUT_END)
            end = ND500_RUN_FAULTS;
        else
            end = ND500_RUN_FAULT;
    }
    res->end = end;
    res->stop_reason = (int)m->stop_reason;
    res->steps = steps;
    res->abort = (end == ND500_RUN_ABORTED) ? abort_kind : ND500_RUN_ABORT_NONE;
    res->p = cpu->PC;
    res->p_segment = cpu->PC >> 27;
    res->p_address = cpu->PC & 0x07FFFFFFu;
    if (end_glue)
        snprintf(res->text, sizeof res->text, "%s", end_glue->stop_text);
    else if (m->stop_reason == STOP_MON_HALT)
        snprintf(res->text, sizeof res->text,
                 "nd500_run: a monitor call halted the program, and the host handler's glue was "
                 "not given (Nd500RunRequest.mon_glue): whether it was the program's own end is "
                 "not known\n");
    /* A stop that is not a monitor call's: say which and where (the machine's stop
     * fields, which every stop in cpu.c fills); addresses as segment and octal address, the
     * way SINTRAN III prints them ("At program address: 1 226350B"). */
    if (end == ND500_RUN_FAULT && res->text[0] == '\0') {
        const uint32_t p = m->stop_addr, d = m->stop_data;
        char reason[200];
        snprintf(reason, sizeof reason,
                 "%s: at program address %u %oB, data address %u %oB, not handled by the program",
                 nd500_stop_reason_str(m->stop_reason), (unsigned)(p >> 27), (unsigned)(p & 0x07FFFFFFu),
                 (unsigned)(d >> 27), (unsigned)(d & 0x07FFFFFFu));
        nd500_stop_text_append(res->text, sizeof res->text, reason);
    }

    if (end == ND500_RUN_FAULTS) faults_text(&cpu->fault_loop, res->text, sizeof res->text);

    if (end_makes_dump(req, end)) run_dump(req, &mon_args, res);

    cpu->fault_loop = fault_loop_before;
    cpu->trap_bound = trap_bound_before;
    (void)nd500_trap_bind(trap_before);
    nd500_cpu_set_mon_handler(cpu, handler_before, context_before);
    return end;
}

void nd500_run_release(const Nd500RunRequest* req, Nd500Placed* placed) {
    /* Release the run's resources so a long session does not exhaust the
     * machine: restore the MMU tables (drops the dead run's PST entries and
     * capabilities - domain numbers are reused now, so stale entries must
     * not leak into the next occupant), reclaim its watermark pages, and
     * free the domain number. */
    nd500_cpu_lock(req->machine);
    if (placed->mmu_backup) nd500_mmu_state_restore(req->cpu, placed->mmu_backup);
    if (placed->seg_backup) nd500_segment_alloc_state_restore(placed->seg_backup);
    if (placed->domain > 0) {
        nd500_domain_free(req->cpu, (uint8_t)placed->domain);
    }
    nd500_cpu_unlock(req->machine);
    placed->mmu_backup = NULL;
    placed->seg_backup = NULL;
    placed->domain = -1;
    RunMonArgs mon_args;
    memset(&mon_args, 0, sizeof mon_args);
    (void)run_mon(req, run_mon_release, &mon_args);
}

Nd500RunEnd nd500_run_program(const Nd500RunRequest* req, const char* path, Nd500RunResult* res,
                              char* why, size_t whyn) {
    memset(res, 0, sizeof *res);
    res->end = ND500_RUN_PLACE_FAILED;
    Nd500RunRequest r = *req;
    Nd500StagedDom* own = NULL;
    if (!r.staged) {
        own = ndlib_staged_new();
        if (!own) {
          snprintf(why, whyn, "no memory for the domain: %s", file_part(path));
          return res->end;
        }
        r.staged = own;
    }
    MonDomainInfo info;
    Nd500Placed placed;
    if (nd500_run_stage_dom_as(r.staged, path, r.session ? r.session->user : NULL, &info, why, whyn) == 1) {
        if (!r.domain) r.domain = &info;
        if (!r.program_name) r.program_name = path;
        if (nd500_run_place(&r, &placed) != 0) {
          /* The file is named, as in "DOM load failed: <file>": the host prints
           * this text as it is (sintranx BUGS S76). */
          snprintf(why, whyn, "DOM configuration failed: %s", file_part(path));
        } else {
            (void)nd500_run_execute(&r, res);
            nd500_run_release(&r, &placed);
        }
    }
    ndlib_staged_free(own);
    return res->end;
}

/* ---- The machine and CPU a program runs on ----------------------------------------------- */

void nd500_run_machine_start(Nd500Machine* machine, Nd500Cpu* cpu, Nd500MonGlue* glue,
                             uint32_t mem_size) {
    /* Physical memory; virtual addresses are mapped to it by the MMU. */
    nd500_machine_init(machine, mem_size ? mem_size : ND500_RUN_MACHINE_MEMORY);
    nd500_cpu_init(cpu, machine);
    /* The CPU's monitor calls go to ndmonlib for the glue's session (src/mon);
     * the install gives the process-wide services when they are not given yet. */
    nd500_mon_install(cpu, glue);
    /* The reset clears this CPU's trap store, not the process-wide one: two starts on two threads wrote
     * that one at the same time (ThreadSanitizer, test run_many_starts), and cleared a trap of another CPU. */
    Nd500TrapState* trap_before = nd500_trap_bind(&cpu->trap);
    nd500_cpu_reset(cpu);
    (void)nd500_trap_bind(trap_before);
}

void nd500_run_machine_stop(Nd500Machine* machine, Nd500Cpu* cpu) {
    nd500_cpu_free(cpu);
    nd500_machine_free(machine);
}
