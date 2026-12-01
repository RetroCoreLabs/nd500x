/*
 * test_run_mon_thread.c - nd500_run with every ndmonlib call on a thread of the host's own.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * A host such as sintranx keeps the SINTRAN state (ndmonlib) on one thread and runs the CPU on
 * another. nd500_run supports that with Nd500RunRequest.mon_enter (the library's own ndmonlib
 * calls) and mon_handler (the CPU's monitor calls), docs/RUN-PROGRAM-LIBRARY.md. This test
 * runs a small domain that way: a second thread (the "MON thread") takes every ndmonlib call,
 * the test's own thread runs place, execute and release.
 *
 * The proof: every ndmonlib function the nd500x libraries call (the list below, checked
 * against the libraries by the ctest run_mon_thread_list) is wrapped with the linker's --wrap;
 * the wrapper counts a call made on the CPU thread while a run is going on.
 *
 * The domain is an old-format one (DESCRIPTION-FILE:DESC + MAIN:PSEG), made in a folder under
 * /tmp, the same way test_old_domain.c makes one. Its code is what nd500-as gives for
 *     call 0xf8000000,$0          MON 0B LEAVE
 * or  call 0xf8000065,$0          MON 145B, which ndmonlib does not have
 * (c3 = CALL, the 4-byte address in segment 31, the 1-byte argument count).
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>

#include "nd500_run.h"
#include "nd500_mon_glue.h"
#include "../src/ndlib/ndlib.h"
#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_log.h>
#include <ndmon/mon_terminal_state.h>
#include <ndmon/mon_file_table.h>
#include <ndmon/mon_session.h>

static int failures = 0;
static void check(int ok, const char* what) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---- The thread check ------------------------------------------------------------------ */

static pthread_t       g_cpu_thread;
static volatile int    g_watching = 0;      /* 1 while a run is on the CPU thread */
static volatile int    g_cpu_calls = 0;     /* ndmonlib calls made on the CPU thread meanwhile */
static char            g_first_bad[64];
static volatile int    g_mon_calls = 0;     /* ndmonlib calls made on any other thread meanwhile */

static void seen(const char* fn) {
    if (!g_watching) return;
    if (pthread_equal(pthread_self(), g_cpu_thread)) {
        if (g_cpu_calls++ == 0) snprintf(g_first_bad, sizeof g_first_bad, "%s", fn);
    } else {
        g_mon_calls++;
    }
}

/* Every ndmonlib function the nd500x libraries (nd500_run, nd500_mon, nd500_cpu,
 * nd500_machine, nd500_ndlib) call. The ctest run_mon_thread_list fails when nm finds one
 * that is not here. Kept in step with the --wrap list in test/CMakeLists.txt. */
/* The __wrap_ functions are found by the linker (--wrap) only; no header declares them. */
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#define WRAP_VOID0(fn) void __real_##fn(void); void __wrap_##fn(void) { seen(#fn); __real_##fn(); }

int  __real_mon_config_get_auto_scratch_64(void);
int  __wrap_mon_config_get_auto_scratch_64(void) { seen("mon_config_get_auto_scratch_64"); return __real_mon_config_get_auto_scratch_64(); }
void __real_mon_config_set_domain(const MonDomainInfo* i);
void __wrap_mon_config_set_domain(const MonDomainInfo* i) { seen("mon_config_set_domain"); __real_mon_config_set_domain(i); }
int __real_mon_console_poll_user_break(void);
int __wrap_mon_console_poll_user_break(void) { seen("mon_console_poll_user_break"); return __real_mon_console_poll_user_break(); }
int __real_mon_console_wait_for_input(void);
int __wrap_mon_console_wait_for_input(void) { seen("mon_console_wait_for_input"); return __real_mon_console_wait_for_input(); }
MonResult __real_mon_dispatch(MonContext* c);
MonResult __wrap_mon_dispatch(MonContext* c) { seen("mon_dispatch"); return __real_mon_dispatch(c); }
OpenFileEntry* __real_mon_file_table_get(int n);
OpenFileEntry* __wrap_mon_file_table_get(int n) { seen("mon_file_table_get"); return __real_mon_file_table_get(n); }
ConsoleIO* __real_mon_file_table_get_console(void);
ConsoleIO* __wrap_mon_file_table_get_console(void) { seen("mon_file_table_get_console"); return __real_mon_file_table_get_console(); }
WRAP_VOID0(mon_file_table_init)
WRAP_VOID0(mon_file_table_reset)
void __real_mon_file_table_set_console(ConsoleIO* c);
void __wrap_mon_file_table_set_console(ConsoleIO* c) { seen("mon_file_table_set_console"); __real_mon_file_table_set_console(c); }
const char* __real_mon_get_long_name(uint32_t n);
const char* __wrap_mon_get_long_name(uint32_t n) { seen("mon_get_long_name"); return __real_mon_get_long_name(n); }
const char* __real_mon_get_name(uint32_t n);
const char* __wrap_mon_get_name(uint32_t n) { seen("mon_get_name"); return __real_mon_get_name(n); }
const char* __real_mon_get_octal(uint32_t n);
const char* __wrap_mon_get_octal(uint32_t n) { seen("mon_get_octal"); return __real_mon_get_octal(n); }
bool __real_mon_is_escape_break(uint32_t dev, uint8_t c);
bool __wrap_mon_is_escape_break(uint32_t dev, uint8_t c) { seen("mon_is_escape_break"); return __real_mon_is_escape_break(dev, c); }
void __real_mon_logv(MonLogLevel l, const char* fmt, va_list ap);
void __wrap_mon_logv(MonLogLevel l, const char* fmt, va_list ap) { seen("mon_logv"); __real_mon_logv(l, fmt, ap); }
int  __real_mon_open_scratch_file(const char* n, const char* t);
int  __wrap_mon_open_scratch_file(const char* n, const char* t) { seen("mon_open_scratch_file"); return __real_mon_open_scratch_file(n, t); }
void __real_mon_program_load(MonCpuKind k, const char* n, uint32_t s);
void __wrap_mon_program_load(MonCpuKind k, const char* n, uint32_t s) { seen("mon_program_load"); __real_mon_program_load(k, n, s); }
MonSession* __real_mon_session_serve(MonSession* s);
MonSession* __wrap_mon_session_serve(MonSession* s) { seen("mon_session_serve"); return __real_mon_session_serve(s); }
void __real_mon_set_command_buffer(const char* s);
void __wrap_mon_set_command_buffer(const char* s) { seen("mon_set_command_buffer"); __real_mon_set_command_buffer(s); }

/* ---- The host's MON thread: runs one job at a time, as sintranx's kernel thread does ---- */

typedef struct MonThread {
    pthread_mutex_t lock;
    pthread_cond_t  cond;
    int (*fn)(void* arg);
    void* arg;
    int   result;
    int   busy;      /* a job is posted and not done */
    int   quit;
} MonThread;

static void* mon_thread_main(void* p) {
    MonThread* t = (MonThread*)p;
    pthread_mutex_lock(&t->lock);
    for (;;) {
        while (!t->busy && !t->quit) pthread_cond_wait(&t->cond, &t->lock);
        if (t->quit) break;
        int (*fn)(void*) = t->fn;
        void* arg = t->arg;
        pthread_mutex_unlock(&t->lock);
        int r = fn(arg);
        pthread_mutex_lock(&t->lock);
        t->result = r;
        t->busy = 0;
        pthread_cond_broadcast(&t->cond);
    }
    pthread_mutex_unlock(&t->lock);
    return NULL;
}

/* Nd500RunRequest.mon_enter: run fn(arg) on the MON thread and wait for it. */
static int host_mon_enter(void* host, int (*fn)(void* arg), void* arg) {
    MonThread* t = (MonThread*)host;
    pthread_mutex_lock(&t->lock);
    t->fn = fn;
    t->arg = arg;
    t->busy = 1;
    pthread_cond_broadcast(&t->cond);
    while (t->busy) pthread_cond_wait(&t->cond, &t->lock);
    int r = t->result;
    pthread_mutex_unlock(&t->lock);
    return r;
}

/* The CPU's monitor calls, handed to the MON thread the same way. */
typedef struct HostHandler {
    MonThread*    thread;
    Nd500MonGlue* glue;
} HostHandler;

typedef struct GlueCall {
    Nd500MonGlue*        glue;
    Nd500Cpu*            cpu;
    const Nd500MonCall*  call;
    uint32_t*            out_resolved;
} GlueCall;

static int glue_call_job(void* arg) {
    GlueCall* g = (GlueCall*)arg;
    return nd500_mon_glue_call(g->glue, g->cpu, g->call, g->out_resolved);
}

static int host_mon_handler(void* context, Nd500Cpu* cpu, const Nd500MonCall* call,
                            uint32_t* out_resolved) {
    HostHandler* h = (HostHandler*)context;
    GlueCall g = { h->glue, cpu, call, out_resolved };
    return host_mon_enter(h->thread, glue_call_job, &g);
}

/* ---- The domain ------------------------------------------------------------------------ */

static uint8_t desc[0x5000];
static void put16(uint32_t at, uint16_t v) { desc[at] = (uint8_t)(v >> 8); desc[at + 1] = (uint8_t)v; }
static void put32(uint32_t at, uint32_t v) { put16(at, (uint16_t)(v >> 16)); put16(at + 2, (uint16_t)v); }
static void name_at(uint32_t at, const char* n) { memcpy(&desc[at], n, strlen(n)); desc[at + strlen(n)] = '\''; }

static void write_file(const char* dir, const char* n, const uint8_t* bytes, size_t size) {
    char p[700];
    snprintf(p, sizeof p, "%s/%s", dir, n);
    FILE* f = fopen(p, "wb");
    fwrite(bytes, 1, size, f);
    fclose(f);
}

/* DESCRIPTION-FILE:DESC with domains LEAVE and UNKNOWN, each one program segment 1 whose
 * code is in <name>.PSEG, as test_old_domain.c lays them out. */
static void make_domains(const char* dir, char* descp, size_t n) {
    memset(desc, 0, sizeof desc);
    const uint32_t E[2] = { 0x4000, 0x40C0 };
    const char* names[2] = { "LEAVE", "UNKNOWN" };
    for (int i = 0; i < 2; i++) {
        uint32_t at = E[i];
        name_at(at + 4, names[i]);
        put16(at + 58, 0xD804);
        put16(at + 86, (uint16_t)((1 << 11) | (1 << 6)));
        put32(at + 92, 6u - 1u);   /* PSEG bytes */
        put32(at + 100, 4u - 1u);  /* DSEG bytes */
        uint32_t pos = 56u * (uint32_t)i + 256u * ((uint32_t)i / 32u + 1u);
        put32(pos + 0, at);
        name_at(pos + 4, names[i]);
        put16(pos + 28, 1u << 14);
        put32(pos + 30, 0x08000000u);
        put32(pos + 48, 0x02);
        put32(pos + 52, 0x02);
    }
    snprintf(descp, n, "%s/DESCRIPTION-FILE.DESC", dir);
    FILE* f = fopen(descp, "wb");
    fwrite(desc, 1, sizeof desc, f);
    fclose(f);
    static const uint8_t leave[6]   = { 0xC3, 0xF8, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t unknown[6] = { 0xC3, 0xF8, 0x00, 0x00, 0x65, 0x00 };
    static const uint8_t data[4]    = { 0, 0, 0, 0 };
    write_file(dir, "LEAVE.PSEG", leave, sizeof leave);
    write_file(dir, "LEAVE.DSEG", data, sizeof data);
    write_file(dir, "UNKNOWN.PSEG", unknown, sizeof unknown);
    write_file(dir, "UNKNOWN.DSEG", data, sizeof data);
}

/* ---- One run --------------------------------------------------------------------------- */

static Nd500Machine g_machine;
static Nd500Cpu     g_cpu;
static MonThread    g_thread;

typedef enum HostMode { DIRECT, ON_MON_THREAD, ON_MON_THREAD_NO_GLUE, HANDLER_ONLY } HostMode;

static int read_program_job(void* arg) {
    MonProgram* out = (MonProgram*)arg;
    *out = *mon_program();
    return 0;
}

static Nd500RunEnd run_one(const char* descp, const char* name, HostMode mode, Nd500RunResult* res,
                           MonProgram* program) {
    char why[400];
    if (ndlib_load_old_domain(descp, name, why, sizeof why) != 0) {
        printf("  could not stage %s: %s\n", name, why);
        return ND500_RUN_PLACE_FAILED;
    }
    MonDomainInfo info;
    nd500_run_domain_info("U", name, 1, &info);

    Nd500MonGlue glue;
    memset(&glue, 0, sizeof glue);
    glue.collect_stop = 1;
    HostHandler handler = { &g_thread, &glue };

    Nd500RunRequest req;
    memset(&req, 0, sizeof req);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "";
    req.domain = &info;
    req.max_steps = 100000;
    if (mode != DIRECT) {
        req.mon_enter = (mode == HANDLER_ONLY) ? NULL : host_mon_enter;
        req.mon_host = &g_thread;
        req.mon_handler = host_mon_handler;
        req.mon_context = &handler;
        req.mon_glue = (mode == ON_MON_THREAD_NO_GLUE) ? NULL : &glue;
    }

    g_cpu_calls = 0;
    g_mon_calls = 0;
    g_first_bad[0] = '\0';
    g_cpu_thread = pthread_self();
    g_watching = (mode != DIRECT);
    Nd500Placed placed;
    Nd500RunEnd end = ND500_RUN_PLACE_FAILED;
    if (nd500_run_place(&req, &placed) == 0) {
        end = nd500_run_execute(&req, res);
        g_watching = 0;
        if (mode != DIRECT) (void)host_mon_enter(&g_thread, read_program_job, program);
        else                (void)read_program_job(program);
        g_watching = (mode != DIRECT);
        nd500_run_release(&req, &placed);
    }
    g_watching = 0;
    ndlib_close_dom();
    return end;
}

int main(void) {
    char root[] = "/tmp/nd500x-runmon-XXXXXX";
    if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }
    char dir[600], descp[700];
    snprintf(dir, sizeof dir, "%s/U", root);
    mkdir(dir, 0755);
    make_domains(dir, descp, sizeof descp);

    /* SINTRAN state in the temporary folder, so the scratch file lands there. mon_init opens
     * the scratch file before the root is set, under the working folder: work in the
     * temporary folder so nothing is left behind. */
    char cwd[600];
    if (!getcwd(cwd, sizeof cwd) || chdir(root) != 0) { perror("chdir"); return 1; }
    mon_init();
    mon_config_set_sintran_root(root);
    Nd500MonGlue start_glue;
    memset(&start_glue, 0, sizeof start_glue);
    nd500_run_machine_start(&g_machine, &g_cpu, &start_glue, 0);

    pthread_mutex_init(&g_thread.lock, NULL);
    pthread_cond_init(&g_thread.cond, NULL);
    pthread_t mon_tid;
    pthread_create(&mon_tid, NULL, mon_thread_main, &g_thread);

    static const struct { HostMode mode; const char* label; } modes[] = {
        { DIRECT,        "no host handler (ndmonlib called on the caller's thread)" },
        { ON_MON_THREAD, "host handler and mon_enter on a second thread" },
    };
    for (int i = 0; i < 2; i++) {
        Nd500RunResult res;
        MonProgram prog;
        char what[300];
        printf("-- %s\n", modes[i].label);

        memset(&prog, 0, sizeof prog);
        Nd500RunEnd end = run_one(descp, "LEAVE", modes[i].mode, &res, &prog);
        snprintf(what, sizeof what, "MON 0B LEAVE gives ND500_RUN_ENDED (got %d, text \"%.200s\")",
                 (int)end, res.text);
        check(end == ND500_RUN_ENDED, what);
        check(prog.loaded && prog.cpu == MON_CPU_ND500 && strcmp(prog.name, "LEAVE") == 0,
              "MonProgram is filled: loaded, ND-500, named after the domain");
        check(prog.domain.known && strcmp(prog.domain.name, "LEAVE") == 0,
              "MonProgram.domain is the domain placed");
        if (modes[i].mode != DIRECT) {
            snprintf(what, sizeof what, "no ndmonlib call on the CPU thread (%d, first %s)",
                     g_cpu_calls, g_first_bad[0] ? g_first_bad : "-");
            check(g_cpu_calls == 0, what);
            check(g_mon_calls > 0, "the ndmonlib calls were made, on the MON thread");
        }

        end = run_one(descp, "UNKNOWN", modes[i].mode, &res, &prog);
        snprintf(what, sizeof what, "MON 145B (not in ndmonlib) gives ND500_RUN_MON_STOP (got %d)",
                 (int)end);
        check(end == ND500_RUN_MON_STOP, what);
        if (modes[i].mode != DIRECT) {
            snprintf(what, sizeof what, "no ndmonlib call on the CPU thread (%d, first %s)",
                     g_cpu_calls, g_first_bad[0] ? g_first_bad : "-");
            check(g_cpu_calls == 0, what);
        }
    }

    /* A host handler without its glue: the end of a MON halt is not known, and says so. */
    {
        Nd500RunResult res;
        MonProgram prog;
        printf("-- host handler without Nd500RunRequest.mon_glue\n");
        Nd500RunEnd end = run_one(descp, "LEAVE", ON_MON_THREAD_NO_GLUE, &res, &prog);
        check(end == ND500_RUN_MON_STOP && strstr(res.text, "mon_glue") != NULL,
              "MON 0B LEAVE gives ND500_RUN_MON_STOP with a text naming mon_glue");
    }

    /* The check can fail: with the handler on the MON thread but no mon_enter, the library's
     * own calls are made on the CPU thread, and the wrappers see them. */
    {
        Nd500RunResult res;
        MonProgram prog;
        printf("-- host handler, no mon_enter (the check must see the library's own calls)\n");
        Nd500RunEnd end = run_one(descp, "LEAVE", HANDLER_ONLY, &res, &prog);
        check(end == ND500_RUN_ENDED, "MON 0B LEAVE gives ND500_RUN_ENDED");
        check(g_cpu_calls > 0, "ndmonlib calls on the CPU thread are seen when mon_enter is NULL");
    }

    pthread_mutex_lock(&g_thread.lock);
    g_thread.quit = 1;
    pthread_cond_broadcast(&g_thread.cond);
    pthread_mutex_unlock(&g_thread.lock);
    pthread_join(mon_tid, NULL);
    nd500_run_machine_stop(&g_machine, &g_cpu);

    if (chdir(cwd) != 0) perror("chdir");
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0) fprintf(stderr, "could not remove %s\n", root);
    printf("%s\n", failures ? "FAILURES PRESENT" : "All run-on-MON-thread tests passed");
    return failures ? 1 : 0;
}
