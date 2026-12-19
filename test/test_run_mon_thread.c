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
 *     call 0xf800007d,$1,...      MON 175B, which the host registers (a call with a wait of its own)
 * or  call 0xf8000065,$0          MON 145B, which ndmonlib does not have
 * (c3 = CALL, the 4-byte address in segment 31, the 1-byte argument count).
 */
#include <errno.h>
#include <pthread.h>
#include <time.h>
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
#include <ndmon/mon_path.h>
#include <ndmon/mon_terminal_state.h>
#include <ndmon/mon_file_table.h>
#include <ndmon/mon_session.h>
#include <ndmon/mon_wait.h>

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
int  __real_mon_dump_begin(MonDump* d, MonSession* s, MonDumpResult* r);
int  __wrap_mon_dump_begin(MonDump* d, MonSession* s, MonDumpResult* r) { seen("mon_dump_begin"); return __real_mon_dump_begin(d, s, r); }
int  __real_mon_dump_write_piece(MonDump* d, MonDumpResult* r);
int  __wrap_mon_dump_write_piece(MonDump* d, MonDumpResult* r) { seen("mon_dump_write_piece"); return __real_mon_dump_write_piece(d, r); }
void __real_mon_dump_end(MonDump* d, MonDumpResult* r);
void __wrap_mon_dump_end(MonDump* d, MonDumpResult* r) { seen("mon_dump_end"); __real_mon_dump_end(d, r); }
int __real_mon_console_poll_user_break(void);
int __wrap_mon_console_poll_user_break(void) { seen("mon_console_poll_user_break"); return __real_mon_console_poll_user_break(); }
/* ndmonlib b72d92b: mon_request_halt is a macro that passes the caller file and line to the
 * function mon_request_halt_at (include/ndmon/mon.h), so the linker sees mon_request_halt_at. */
void __real_mon_request_halt_at(MonContext* c, const char* why, const char* file, int line);
void __wrap_mon_request_halt_at(MonContext* c, const char* why, const char* file, int line) { seen("mon_request_halt_at"); __real_mon_request_halt_at(c, why, file, line); }
void __real_mon_console_wait_begin(MonInputWait* w);
void __wrap_mon_console_wait_begin(MonInputWait* w) { seen("mon_console_wait_begin"); __real_mon_console_wait_begin(w); }
MonSession* __real_mon_session(void);
MonSession* __wrap_mon_session(void) { seen("mon_session"); return __real_mon_session(); }
size_t __real_mon_tin_count(void);
size_t __wrap_mon_tin_count(void) { seen("mon_tin_count"); return __real_mon_tin_count(); }
int __real_mon_tin_pop_raw(void);
int __wrap_mon_tin_pop_raw(void) { seen("mon_tin_pop_raw"); return __real_mon_tin_pop_raw(); }
int __real_mon_feed_typed_line(MonTypedLine* l, int got);
int __wrap_mon_feed_typed_line(MonTypedLine* l, int got) { seen("mon_feed_typed_line"); return __real_mon_feed_typed_line(l, got); }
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
FILE* __real_mon_host_open(const char* path, const char* mode);
FILE* __wrap_mon_host_open(const char* path, const char* mode) { seen("mon_host_open"); return __real_mon_host_open(path, mode); }
FILE* __real_mon_hf_open_read_stream(const char* path, const char** why);
FILE* __wrap_mon_hf_open_read_stream(const char* path, const char** why) { seen("mon_hf_open_read_stream"); return __real_mon_hf_open_read_stream(path, why); }
bool __real_mon_is_escape_break(uint32_t dev, uint8_t c);
bool __wrap_mon_is_escape_break(uint32_t dev, uint8_t c) { seen("mon_is_escape_break"); return __real_mon_is_escape_break(dev, c); }
void __real_mon_logv(MonLogLevel l, const char* fmt, va_list ap);
void __wrap_mon_logv(MonLogLevel l, const char* fmt, va_list ap) { seen("mon_logv"); __real_mon_logv(l, fmt, ap); }
int  __real_mon_ensure_scratch_file(void);
int  __wrap_mon_ensure_scratch_file(void) { seen("mon_ensure_scratch_file"); return __real_mon_ensure_scratch_file(); }
void __real_mon_cpu_executed(MonCpuKind cpu, uint64_t instructions);
void __wrap_mon_cpu_executed(MonCpuKind cpu, uint64_t instructions) { seen("mon_cpu_executed"); __real_mon_cpu_executed(cpu, instructions); }
uint32_t __real_mon_program_input_taken(const MonSession* s);
uint32_t __wrap_mon_program_input_taken(const MonSession* s) { seen("mon_program_input_taken"); return __real_mon_program_input_taken(s); }
void __real_mon_program_load(MonCpuKind k, const char* n, uint32_t s);
void __wrap_mon_program_load(MonCpuKind k, const char* n, uint32_t s) { seen("mon_program_load"); __real_mon_program_load(k, n, s); }
MonSession* __real_mon_session_serve(MonSession* s);
MonSession* __wrap_mon_session_serve(MonSession* s) { seen("mon_session_serve"); return __real_mon_session_serve(s); }
void __real_mon_set_command_buffer(const char* s);
void __wrap_mon_set_command_buffer(const char* s) { seen("mon_set_command_buffer"); __real_mon_set_command_buffer(s); }

/* ---- The host's MON thread: runs one job at a time, as sintranx's kernel thread does ---- */

typedef struct MonThread {
    pthread_mutex_t post;    /* held by the caller of one job: two callers take turns */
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
    pthread_mutex_lock(&t->post);
    pthread_mutex_lock(&t->lock);
    t->fn = fn;
    t->arg = arg;
    t->busy = 1;
    pthread_cond_broadcast(&t->cond);
    while (t->busy) pthread_cond_wait(&t->cond, &t->lock);
    int r = t->result;
    pthread_mutex_unlock(&t->lock);
    pthread_mutex_unlock(&t->post);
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

/* MON 1B InByte: two arguments, the device's word and the word the byte goes to, each an
 * absolute address (operand code c4), here in data segment 1 at 0 and 4. */
#define CALL_1B 0xC3, 0xF8, 0x00, 0x00, 0x01, 0x02, 0xC4, 0x08, 0x00, 0x00, 0x00, 0xC4, 0x08, 0x00, 0x00, 0x04
#define CALL_175B 0xC3, 0xF8, 0x00, 0x00, 0x7D, 0x01, 0xC4, 0x08, 0x00, 0x00, 0x04
#define CALL_0B 0xC3, 0xF8, 0x00, 0x00, 0x00, 0x00

typedef struct TestDomain {
    const char* name;
    uint8_t     code[64];
    uint32_t    code_size;
    uint8_t     data[8];
} TestDomain;

/* LEAVE: MON 0B. UNKNOWN: MON 145B. READ1: 1B from device 1 (the terminal), 0B. READ0: 1B twice
 * from device 0 (the first gets the empty command line's CR, the second waits for a typed line). */
static const TestDomain domains[] = {
    { "LEAVE",   { CALL_0B }, 6, { 0 } },
    { "UNKNOWN", { 0xC3, 0xF8, 0x00, 0x00, 0x65, 0x00 }, 6, { 0 } },
    { "READ1",   { CALL_1B, CALL_0B }, 22, { 0, 0, 0, 1 } },
    { "READ0",   { CALL_1B, CALL_1B, CALL_0B }, 38, { 0, 0, 0, 0 } },
    { "OWN1",    { CALL_175B, CALL_0B }, 17, { 0 } },
    { "OWN2",    { CALL_175B, CALL_175B, CALL_0B }, 28, { 0 } },
};
#define DOMAINS ((int)(sizeof domains / sizeof domains[0]))

/* DESCRIPTION-FILE:DESC with the domains above, each one program segment 1 whose
 * code is in <name>.PSEG, as test_old_domain.c lays them out. */
static void make_domains(const char* dir, char* descp, size_t n) {
    memset(desc, 0, sizeof desc);
    for (int i = 0; i < DOMAINS; i++) {
        uint32_t at = 0x4000u + 0xC0u * (uint32_t)i;
        name_at(at + 4, domains[i].name);
        put16(at + 58, 0xD804);
        put16(at + 86, (uint16_t)((1 << 11) | (1 << 6)));
        put32(at + 92, domains[i].code_size - 1u);               /* PSEG bytes */
        put32(at + 100, (uint32_t)sizeof domains[i].data - 1u);  /* DSEG bytes */
        uint32_t pos = 56u * (uint32_t)i + 256u * ((uint32_t)i / 32u + 1u);
        put32(pos + 0, at);
        name_at(pos + 4, domains[i].name);
        put16(pos + 28, 1u << 14);
        put32(pos + 30, 0x08000000u);
        put32(pos + 48, 0x02);
        put32(pos + 52, 0x02);
        char f[64];
        snprintf(f, sizeof f, "%s.PSEG", domains[i].name);
        write_file(dir, f, domains[i].code, domains[i].code_size);
        snprintf(f, sizeof f, "%s.DSEG", domains[i].name);
        write_file(dir, f, domains[i].data, sizeof domains[i].data);
    }
    snprintf(descp, n, "%s/DESCRIPTION-FILE.DESC", dir);
    FILE* f = fopen(descp, "wb");
    fwrite(desc, 1, sizeof desc, f);
    fclose(f);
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

/* The session, its terminal and the stop flag of the next run (NULL: none). */
static MonSession*   g_run_session;
static ConsoleIO*    g_run_console;
static volatile int* g_run_stop;

static char          g_glue_text[300];   /* the stop text of the last run's own glue */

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
    glue.session = g_run_session;
    HostHandler handler = { &g_thread, &glue };

    Nd500RunRequest req;
    memset(&req, 0, sizeof req);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "";
    req.domain = &info;
    req.max_steps = 100000;
    req.session = g_run_session;
    req.console = g_run_console;
    req.stop_flag = g_run_stop;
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
    snprintf(g_glue_text, sizeof g_glue_text, "%.*s", (int)sizeof g_glue_text - 1, glue.stop_text);
    ndlib_close_dom();
    return end;
}

/* ---- A terminal whose keys come from another thread, as a window's do -------------------- */

typedef struct Keys {
    pthread_mutex_t lock;
    pthread_cond_t  cond;
    char   key[64];
    size_t n, pos;
    int    closed;      /* no key can come any more */
    int    woken;       /* the host ends the run: the wait returns */
    int    waiting;     /* how many waits are going on */
    int    waits;       /* how many have begun */
} Keys;

static Keys g_keys;

static int keys_read(void* c) {
    Keys* k = (Keys*)c;
    pthread_mutex_lock(&k->lock);
    int r = k->pos < k->n ? (unsigned char)k->key[k->pos++] : -1;
    pthread_mutex_unlock(&k->lock);
    return r;
}
static int keys_peek(void* c) {
    Keys* k = (Keys*)c;
    pthread_mutex_lock(&k->lock);
    int r = k->pos < k->n ? (unsigned char)k->key[k->pos] : -1;
    pthread_mutex_unlock(&k->lock);
    return r;
}
static bool keys_available(void* c) { return keys_peek(c) >= 0; }
static bool keys_gone(void* c) { (void)c; return false; }
static bool keys_typed(void* c) { (void)c; return true; }
static size_t keys_waiting(void* c, uint8_t* out, size_t max) {
    Keys* k = (Keys*)c;
    pthread_mutex_lock(&k->lock);
    size_t n = k->n - k->pos;
    for (size_t i = 0; i < n && i < max; i++) out[i] = (uint8_t)k->key[k->pos + i];
    pthread_mutex_unlock(&k->lock);
    return n;
}
static int keys_wait_past(Keys* k, int new_only) {
    pthread_mutex_lock(&k->lock);
    size_t seen_n = new_only ? k->n : k->pos;
    k->waiting++;
    k->waits++;
    pthread_cond_broadcast(&k->cond);
    while (k->n <= seen_n && !k->closed && !k->woken) pthread_cond_wait(&k->cond, &k->lock);
    k->waiting--;
    int r = k->n > seen_n;
    pthread_mutex_unlock(&k->lock);
    return r;
}
static int keys_wait(void* c) { return keys_wait_past((Keys*)c, 0); }
/* Bytes typed between the look and this wait would be missed by a real wait for new bytes that
 * starts counting here; the test types only after it has seen the wait begin. */
static int keys_wait_new(void* c) { return keys_wait_past((Keys*)c, 1); }
static void keys_write(void* c, int ch) { (void)c; (void)ch; }

static ConsoleIO g_keys_console = { .context = &g_keys, .read_char = keys_read, .write_char = keys_write,
    .char_available = keys_available, .peek_char = keys_peek, .peek_waiting = keys_waiting,
    .is_typed = keys_typed, .line_gone = keys_gone, .wait_for_input = keys_wait,
    .wait_for_new_input = keys_wait_new };

static void keys_type(const char* t) {
    pthread_mutex_lock(&g_keys.lock);
    for (; *t; t++) g_keys.key[g_keys.n++] = *t;
    pthread_cond_broadcast(&g_keys.cond);
    pthread_mutex_unlock(&g_keys.lock);
}

static void nap(void) { usleep(10000); }

/* Wait at most 5 s for wait number `nth` to have begun and go on. */
static int keys_wait_begun(int nth) {
    for (int i = 0; i < 500; i++) {
        pthread_mutex_lock(&g_keys.lock);
        int ok = g_keys.waiting && g_keys.waits >= nth;
        pthread_mutex_unlock(&g_keys.lock);
        if (ok) return 1;
        nap();
    }
    return 0;
}

/* A program on a thread of its own. */
typedef struct Runner {
    HostMode       mode;
    const char*    descp;
    const char*    name;
    Nd500RunResult res;
    Nd500RunEnd    end;
    int            done;
    uint32_t       w1;
} Runner;

static void* runner_main(void* p) {
    Runner* r = (Runner*)p;
    MonProgram prog;
    r->end = run_one(r->descp, r->name, r->mode, &r->res, &prog);
    r->w1 = g_cpu.I[0];
    __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static int wait_done(const int* flag) {   /* at most 5 s */
    for (int i = 0; i < 500; i++) {
        if (__atomic_load_n(flag, __ATOMIC_ACQUIRE)) return 1;
        nap();
    }
    return 0;
}

/* Another session's call, on a thread of its own so that a MON thread that is blocked shows as
 * a call that is not done. */
static MonSession g_other;
static int g_other_done;

static int other_session_job(void* arg) {
    (void)arg;
    MonSession* before = mon_session_serve(&g_other);
    mon_set_command_buffer("X");
    (void)mon_session_serve(before);
    return 0;
}
static void* other_main(void* p) {
    (void)p;
    (void)host_mon_enter(&g_thread, other_session_job, NULL);
    __atomic_store_n(&g_other_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static int make_session_job(void* arg) {
    mon_session_init((MonSession*)arg);
    return 0;
}

typedef enum InputCase { KEY_COMES, HOST_ABORTS } InputCase;

static void input_case(const char* descp, const char* domain, InputCase what_comes) {
    static MonSession session;
    volatile int stop = 0;
    char what[200];
    printf("-- %s waits for input, %s\n", domain, what_comes == KEY_COMES ? "a key comes" : "the host ends the run");
    memset(g_keys.key, 0, sizeof g_keys.key);
    g_keys.n = g_keys.pos = 0;
    g_keys.closed = g_keys.woken = g_keys.waiting = g_keys.waits = 0;
    (void)host_mon_enter(&g_thread, make_session_job, &session);
    (void)host_mon_enter(&g_thread, make_session_job, &g_other);
    g_run_session = &session;
    g_run_console = &g_keys_console;
    g_run_stop = &stop;

    Runner r;
    memset(&r, 0, sizeof r);
    r.mode = ON_MON_THREAD;
    r.descp = descp;
    r.name = domain;
    pthread_t tid, other;
    pthread_create(&tid, NULL, runner_main, &r);
    int nth = 1;
    check(keys_wait_begun(nth), "the program waits for input");

    g_other_done = 0;
    pthread_create(&other, NULL, other_main, NULL);
    check(wait_done(&g_other_done), "another session's call goes through meanwhile");

    if (what_comes == KEY_COMES) {
        keys_type("A");
        if (strcmp(domain, "READ0") == 0) {   /* a line: the program waits on for its RETURN */
            check(keys_wait_begun(++nth), "after the A the program waits for the rest");
            keys_type("\r");
        }
    } else {
        mon_wait_stop(&stop, 1);
        pthread_mutex_lock(&g_keys.lock);
        g_keys.woken = 1;
        pthread_cond_broadcast(&g_keys.cond);
        pthread_mutex_unlock(&g_keys.lock);
    }
    int done = wait_done(&r.done);
    check(done, "the run ends within 5 s");
    if (!done) {                              /* let a run that did not end go, for the join */
        mon_wait_stop(&stop, 1);
        pthread_mutex_lock(&g_keys.lock);
        g_keys.closed = 1;
        pthread_cond_broadcast(&g_keys.cond);
        pthread_mutex_unlock(&g_keys.lock);
    }
    pthread_join(tid, NULL);
    pthread_join(other, NULL);
    if (what_comes == KEY_COMES) {
        snprintf(what, sizeof what, "ended by MON 0B (got %d, %.80s)", (int)r.end, r.res.text);
        check(r.end == ND500_RUN_ENDED, what);
        snprintf(what, sizeof what, "the call gave the A (W1 %03X)", (unsigned)r.w1);
        check((r.w1 & 0x7Fu) == 'A', what);
    } else {
        snprintf(what, sizeof what, "the run is ABORTED (got %d)", (int)r.end);
        check(r.end == ND500_RUN_ABORTED, what);
    }
    snprintf(what, sizeof what, "no ndmonlib call on the CPU thread (%d, first %s)", g_cpu_calls,
             g_first_bad[0] ? g_first_bad : "-");
    check(g_cpu_calls == 0, what);
    g_run_session = NULL;
    g_run_console = NULL;
    g_run_stop = NULL;
}

/* ---- A call that waits for something of its own (ndmonlib mon_wait.h) ----------------------- */

#define OWN_MAX 8

static struct Own
{
    pthread_mutex_t lock;
    pthread_cond_t cond;
    uint64_t counter; /* moved by every event and every abort */
    int events;
    int waits;        /* waits begun */
    int waiting;
    int wait_on_mon;  /* waits made on the MON thread */
    /* how the test call behaves */
    int64_t limit_ms;
    int post_after_look;  /* an event comes between the first look and its wait */
    int abort_after_look; /* the host aborts there */
    int abort_in_wait;    /* the host aborts after the run library's look at the stop flag */
    int answer_aborted;   /* the wait itself answers MON_WAIT_ABORTED */
    volatile int *stop;
    /* what each entry of the call saw */
    int entries;
    int retry[OWN_MAX];
    int result[OWN_MAX];
    int64_t left[OWN_MAX];
    pthread_t mon_thread;
} g_own = {.lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};

/* An event (or an abort, or nothing at all) from any thread. */
static void own_move(int event)
{
    pthread_mutex_lock(&g_own.lock);
    g_own.events += event;
    g_own.counter++;
    pthread_cond_broadcast(&g_own.cond);
    pthread_mutex_unlock(&g_own.lock);
}

static void own_abort(void)
{
    mon_wait_stop(g_own.stop, 1);
    own_move(0);
}

static MonWaitResult own_wait(void *context, uint64_t ticket, int64_t timeout_ms)
{
    struct Own *o = (struct Own *)context;
    struct timespec until;
    MonWaitResult r = MON_WAIT_WOKEN;
    if (o->abort_in_wait)
    {
        own_abort();
    }
    clock_gettime(CLOCK_REALTIME, &until);
    if (timeout_ms > 0)
    {
        until.tv_sec += timeout_ms / 1000;
        until.tv_nsec += (timeout_ms % 1000) * 1000000;
        if (until.tv_nsec >= 1000000000)
        {
            until.tv_sec++;
            until.tv_nsec -= 1000000000;
        }
    }
    pthread_mutex_lock(&o->lock);
    o->waits++;
    if (pthread_equal(pthread_self(), o->mon_thread))
    {
        o->wait_on_mon++;
    }
    o->waiting = 1;
    while (o->counter == ticket && r == MON_WAIT_WOKEN)
    {
        if (timeout_ms < 0)
        {
            pthread_cond_wait(&o->cond, &o->lock);
        }
        else if (pthread_cond_timedwait(&o->cond, &o->lock, &until) == ETIMEDOUT)
        {
            r = MON_WAIT_TIMEOUT;
        }
    }
    o->waiting = 0;
    if (o->answer_aborted)
    {
        r = MON_WAIT_ABORTED;
    }
    pthread_mutex_unlock(&o->lock);
    return r;
}

/* The call, on the MON thread. 1: answer it now. */
static int own_call(MonContext *ctx)
{
    struct Own *o = &g_own;
    pthread_mutex_lock(&o->lock);
    o->mon_thread = pthread_self();
    const int n = o->entries++;
    if (n < OWN_MAX)
    {
        o->retry[n] = ctx->wait_retry;
        o->result[n] = (int)ctx->wait_result;
        o->left[n] = ctx->wait_left_ms;
    }
    if (o->events > 0)
    {
        o->events--;
        pthread_mutex_unlock(&o->lock);
        return 1;
    }
    MonCallWait w = {own_wait, o, o->counter, "a test event", ctx->wait_retry ? ctx->wait_left_ms : o->limit_ms};
    pthread_mutex_unlock(&o->lock);
    if (ctx->wait_retry && ctx->wait_result == MON_WAIT_TIMEOUT)
    {
        return 1;
    }
    if (n == 0 && o->post_after_look)
    {
        own_move(1);
    }
    if (n == 0 && o->abort_after_look)
    {
        own_abort();
    }
    mon_request_wait(ctx, &w);
    return 0;
}

/* 1 once `nth` waits have begun and one goes on, 0 after 5 s. */
static int own_waits(int nth)
{
    for (int i = 0; i < 500; i++)
    {
        pthread_mutex_lock(&g_own.lock);
        const int ok = g_own.waiting && g_own.waits >= nth;
        pthread_mutex_unlock(&g_own.lock);
        if (ok)
        {
            return 1;
        }
        usleep(10000);
    }
    return 0;
}

static void own_reset(void)
{
    pthread_mutex_lock(&g_own.lock);
    g_own.events = g_own.waits = g_own.waiting = g_own.wait_on_mon = g_own.entries = 0;
    g_own.limit_ms = -1;
    g_own.post_after_look = g_own.abort_after_look = g_own.abort_in_wait = g_own.answer_aborted = 0;
    memset(g_own.retry, 0, sizeof g_own.retry);
    memset(g_own.result, 0, sizeof g_own.result);
    memset(g_own.left, 0, sizeof g_own.left);
    pthread_mutex_unlock(&g_own.lock);
}

static MonResult own_175B(MonContext *ctx)
{
    if (own_call(ctx))
    {
        mon_set_success(ctx);
    }
    return MON_SUCCESS;
}

static int own_register_job(void *arg)
{
    (void)arg;
    mon_register(0175, "175B", "US5", "UserDef5", "the test's own", own_175B, MON_STATUS_VALIDATED, 1);
    return 0;
}

#define OWN1 "OWN1"
#define OWN2 "OWN2"
#define END g_own_runner.end
#define RUN_ENDED ND500_RUN_ENDED
#define RUN_ABORTED ND500_RUN_ABORTED
#define RUN_MON_STOP ND500_RUN_MON_STOP

static Runner g_own_runner;
static pthread_t g_own_tid;
static volatile int g_own_stop;
static const char *g_own_descp;

static void own_start(const char *domain, int give_glue)
{
    g_own_stop = 0;
    g_own.stop = &g_own_stop;
    g_run_stop = &g_own_stop;
    memset(&g_own_runner, 0, sizeof g_own_runner);
    g_own_runner.mode = give_glue ? ON_MON_THREAD : ON_MON_THREAD_NO_GLUE;
    g_own_runner.descp = g_own_descp;
    g_own_runner.name = domain;
    pthread_create(&g_own_tid, NULL, runner_main, &g_own_runner);
}

static void own_join(void)
{
    const int done = wait_done(&g_own_runner.done);
    check(done, "the run ends within 5 s");
    if (!done)
    {
        own_abort(); /* let it go, for the join */
        keys_type("\r");
    }
    pthread_join(g_own_tid, NULL);
    check(g_cpu_calls == 0, "no ndmonlib call on the CPU thread");
}

static void own_other_session(void)
{
    pthread_t other;
    g_other_done = 0;
    pthread_create(&other, NULL, other_main, NULL);
    check(wait_done(&g_other_done), "another session's call goes through meanwhile");
    pthread_join(other, NULL);
}

static void own_type(void)
{
    keys_type("AB");
}

static void own_wait_cases(const char *descp)
{
    static MonSession session;
    g_own_descp = descp;
    memset(g_keys.key, 0, sizeof g_keys.key);
    g_keys.n = g_keys.pos = 0;
    g_keys.closed = g_keys.woken = g_keys.waiting = g_keys.waits = 0;
    (void)host_mon_enter(&g_thread, make_session_job, &session);
    (void)host_mon_enter(&g_thread, make_session_job, &g_other);
    (void)host_mon_enter(&g_thread, own_register_job, NULL);
    g_run_session = &session;
    g_run_console = &g_keys_console;

    printf("-- a call's own wait: an event comes from another thread\n");
    own_reset();
    own_start(OWN1, 1);
    check(own_waits(1), "the program waits");
    own_other_session();
    own_move(1);
    own_join();
    check(END == RUN_ENDED && g_own.entries == 2, "the call is made again once and the program ends");
    check(g_own.retry[0] == 0 && g_own.retry[1] == 1 && g_own.result[1] == MON_WAIT_WOKEN && g_own.left[1] == -1,
          "the second entry is told it is a retry: woken, no time limit");
    check(g_own.wait_on_mon == 0, "the wait was not made on the MON thread");

    printf("-- an event between the look and the wait\n");
    own_reset();
    g_own.post_after_look = 1;
    own_start(OWN1, 1);
    own_join();
    check(END == RUN_ENDED && g_own.entries == 2, "it is not lost");

    printf("-- typed bytes wait while the call waits for something else\n");
    own_reset();
    own_type();
    own_start(OWN1, 1);
    check(own_waits(1), "the program waits");
    usleep(100000);
    check(g_own.entries == 1, "the call is not made again for them");
    own_move(1);
    own_join();
    check(END == RUN_ENDED && g_own.entries == 2, "the program ends after the event");

    printf("-- a time limit\n");
    own_reset();
    g_own.limit_ms = 30;
    own_start(OWN1, 1);
    own_join();
    check(END == RUN_ENDED && g_own.entries == 2 && g_own.result[1] == MON_WAIT_TIMEOUT && g_own.left[1] == 0,
          "the second entry is told the time limit passed");

    printf("-- a wake with nothing to take, with a time limit\n");
    own_reset();
    g_own.limit_ms = 4000;
    own_start(OWN1, 1);
    check(own_waits(1), "the program waits");
    usleep(50000);
    own_move(0);
    check(own_waits(2), "the program waits again");
    own_move(1);
    own_join();
    check(END == RUN_ENDED && g_own.entries == 3 && g_own.retry[2] == 1, "three entries");
    check(g_own.left[1] > 0 && g_own.left[1] <= 3950 && g_own.left[2] <= g_own.left[1],
          "what is left of the limit goes down");

    printf("-- the host aborts while the program waits\n");
    own_reset();
    own_start(OWN1, 1);
    check(own_waits(1), "the program waits");
    own_abort();
    own_join();
    check(END == RUN_ABORTED && g_own.entries == 1, "ABORTED, the call is not made again");

    printf("-- the host aborts while the program waits, with a time limit\n");
    own_reset();
    g_own.limit_ms = 60000;
    own_start(OWN1, 1);
    check(own_waits(1), "the program waits");
    own_abort();
    own_join();
    check(END == RUN_ABORTED && g_own.entries == 1, "ABORTED well before the limit");

    printf("-- the host aborts between the look and the wait\n");
    own_reset();
    g_own.abort_after_look = 1;
    own_start(OWN1, 1);
    own_join();
    check(END == RUN_ABORTED && g_own.entries == 1 && g_own.waits == 0, "ABORTED, no wait is made");

    printf("-- the host aborts after the run library looked at the stop flag\n");
    own_reset();
    g_own.abort_in_wait = 1;
    own_start(OWN1, 1);
    own_join();
    check(END == RUN_ABORTED && g_own.entries == 1, "ABORTED: the wake is not lost");

    printf("-- the wait answers that the run is aborted\n");
    own_reset();
    g_own.answer_aborted = 1;
    own_start(OWN1, 1);
    check(own_waits(1), "the program waits");
    own_move(0);
    own_join();
    check(END == RUN_ABORTED && g_own.entries == 1, "ABORTED with no stop flag");

    printf("-- two calls, one after the other\n");
    own_reset();
    own_start(OWN2, 1);
    check(own_waits(1), "the first waits");
    own_move(1);
    check(own_waits(2), "the second waits");
    own_move(1);
    own_join();
    check(END == RUN_ENDED && g_own.entries == 4 && g_own.retry[1] == 1 && g_own.retry[2] == 0 &&
              g_own.retry[3] == 1,
          "the second call starts with no mark");

    printf("-- a host handler whose glue was not given to the run\n");
    own_reset();
    own_start(OWN1, 0);
    own_join();
    check(END == RUN_MON_STOP && g_own.entries == 1 && strstr(g_glue_text, "no run library") != NULL,
          "the call stops the program by name");
    g_run_session = NULL;
    g_run_console = NULL;
    g_run_stop = NULL;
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

    pthread_mutex_init(&g_thread.post, NULL);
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

    /* A program that waits for input: the wait is on the program's own thread, the MON thread
     * serves other sessions meanwhile. READ1 waits inside 1B on the terminal, READ0 for a line
     * of the command buffer. */
    pthread_mutex_init(&g_keys.lock, NULL);
    pthread_cond_init(&g_keys.cond, NULL);
    input_case(descp, "READ1", KEY_COMES);
    input_case(descp, "READ0", KEY_COMES);
    input_case(descp, "READ1", HOST_ABORTS);
    input_case(descp, "READ0", HOST_ABORTS);
    own_wait_cases(descp);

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
