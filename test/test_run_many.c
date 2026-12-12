/*
 * test_run_many.c - several ND-500 programs at the same time in one process.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Usage: test_run_many [case]   (no case: all of them, in order)
 *
 * Each program has a machine, a CPU, a session and a thread of its own; every ndmonlib call is
 * made on one thread (the MON thread), as in a host such as sintranx (test_run_mon_thread.c).
 * The programs are old-format domains, as in test_fault_loop.c, whose RETURNS is here too. Also
 * run under ThreadSanitizer, which must have nothing to say.
 */
#include "mon_wait.h" /* mon_wait_stop: set the stop flag and wake a 104B wait */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nd500_mon_glue.h"
#include "nd500_run.h"
#include "../src/cpu/cpu_protos.h"
#include "../src/machine/machine_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/cpu/nd500_settings.h"
#include "../src/cpu/nd500_tlb.h"
#include "../src/ndlib/ndlib.h"
#ifdef DAP_ENABLED
#include <dap_server.h>
#include <dap_server_cmds.h>
#include "../src/debugger/debugger.h"
#include "../src/machine/breakpoints.h"
#endif
#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_file_table.h>
#include <ndmon/mon_session.h>

static int failures = 0;
static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
    {
        failures++;
    }
}

/* ---- The programs ----------------------------------------------------------------------- */

#define CALL_0B 0xC3, 0xF8, 0x00, 0x00, 0x00, 0x00

/* RETURNS: two protect violations a turn, 50,000 turns, then MON 0B; its handler goes on after the
 * call that faulted (test_fault_loop.c). */
static const uint8_t code_returns[] = {0x0E, 0x00, 0xC3, 0x10, 0x00, 0x00, 0x00, 0x00, 0xC3, 0x18,
                                       0x00, 0x00, 0x00, 0x00, 0x56, 0x01, 0x36, 0xCF, 0x00, 0x00,
                                       0xC3, 0x50, 0xCA, 0xEC, CALL_0B};
static const uint8_t handler_returns[] = {0xBC, 0xCE, 0x02, 0x00, 0xCE, 0x04, 0x00,
                                          0x0C, 0x45, 0x54, 0x06, 0x20, 0x46, 0x83};
/* COUNT: w1 from 0 to 1,000,000 by 1, then MON 0B. */
static const uint8_t code_count[] = {0x0D, 0x00, 0x55, 0x01, 0x35, 0xCF, 0x00,
                                     0x0F, 0x42, 0x40, 0xCA, 0xF8, CALL_0B};
/* LEAVE: MON 0B. LOOP: go to itself. */
static const uint8_t code_leave[] = {CALL_0B};
static const uint8_t code_loop[] = {0xC0, 0x00};
/* HOLD: MON 175B (the test's own), MON 0B. */
static const uint8_t code_hold[] = {0xC3, 0xF8, 0x00, 0x00, 0x7D, 0x01, 0xC4,
                                    0x08, 0x00, 0x00, 0x04, CALL_0B};

/* GROW: w1 := 0, w2 := segment 3; a turn: w1 stored at w2, w2 + 2048, w1 + 1; 40 turns; MON 0B. */
static const uint8_t code_grow[] = {
    0x84, 0x0D, 0xCF, 0x18, 0x00, 0x00, 0x00, 0x20, 0xF5, 0x00, 0x55, 0xCE, 0x08, 0x00, 0x54, 0x01,
    0x34, 0xCD, 0x28, 0xCA, 0xF4, CALL_0B};

/* WAITS: MON 104B with count 100 and unit 2 (100 seconds; WAIT_AT in its data), MON 0B. */
#define WAIT_AT 0x180u
static const uint8_t code_waits[] = {0xC3, 0xF8, 0x00, 0x00, 0x44, 0x02, 0xC4, 0x08, 0x00, 0x01,
                                     0x80, 0xC4, 0x08, 0x00, 0x01, 0x84, CALL_0B};

/* INBYTE: MON 1B (CALLG InByte, 2, DeviceNumber, ReturnValue) on device 1 (INBYTE_DEV in its
 * data, the byte to INBYTE_DEV + 4), MON 0B. The MON 1B is at the program's start, 16 bytes long:
 * it returns to 08000010H. */
#define INBYTE_DEV 0x190u
static const uint8_t code_inbyte[] = {0xC3, 0xF8, 0x00, 0x00, 0x01, 0x02, 0xC4, 0x08, 0x00,
                                      0x01, 0x90, 0xC4, 0x08, 0x00, 0x01, 0x94, CALL_0B};

/* BADARG: MON 104B, its first argument in segment 6, which the program has not; MON 0B. */
static const uint8_t code_badarg[] = {0xC3, 0xF8, 0x00, 0x00, 0x44, 0x02, 0xC4, 0x30, 0x00, 0x01,
                                      0x80, 0xC4, 0x08, 0x00, 0x01, 0x84, CALL_0B};

typedef struct Prog
{
    const char *name;
    const uint8_t *code;
    size_t size;
    const uint8_t *handler;
    size_t handler_size;
} Prog;
static const Prog progs[] = {
    {"RETURNS", code_returns, sizeof code_returns, handler_returns, sizeof handler_returns},
    {"COUNT", code_count, sizeof code_count, NULL, 0},
    {"LEAVE", code_leave, sizeof code_leave, NULL, 0},
    {"LOOP", code_loop, sizeof code_loop, NULL, 0},
    {"HOLD", code_hold, sizeof code_hold, NULL, 0},
    {"GROW", code_grow, sizeof code_grow, NULL, 0},
    {"WAITS", code_waits, sizeof code_waits, NULL, 0},
    {"BADARG", code_badarg, sizeof code_badarg, NULL, 0},
    {"INBYTE", code_inbyte, sizeof code_inbyte, NULL, 0},
};
#define NPROGS (sizeof progs / sizeof progs[0])
#define HANDLER_AT 0x100u
#define THA_AT 0x100u /* in the data segment: the handler table */
#define PV 36u

static uint8_t desc[0x5000];
static void put16(uint8_t *b, uint32_t at, uint16_t v)
{
    b[at] = (uint8_t)(v >> 8);
    b[at + 1] = (uint8_t)v;
}
static void put32(uint8_t *b, uint32_t at, uint32_t v)
{
    put16(b, at, (uint16_t)(v >> 16));
    put16(b, at + 2, (uint16_t)v);
}
static void name_at(uint32_t at, const char *n)
{
    memcpy(&desc[at], n, strlen(n));
    desc[at + strlen(n)] = '\'';
}
static void write_file(const char *dir, const char *n, const char *type, const void *p, size_t size)
{
    char path[700];
    (void)snprintf(path, sizeof path, "%s/%s.%s", dir, n, type);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, size, f) != size)
    {
        perror(path);
        exit(1);
    }
    (void)fclose(f);
}

static void make_domains(const char *dir, char *descp, size_t n)
{
    for (uint32_t i = 0; i < NPROGS; i++)
    {
        uint8_t code[0x200] = {0}, data[0x1000] = {0};
        memcpy(code, progs[i].code, progs[i].size);
        put32(data, WAIT_AT, 100u);
        put32(data, WAIT_AT + 4u, 2u);
        put32(data, INBYTE_DEV, 1u);
        if (progs[i].handler)
        {
            memcpy(&code[HANDLER_AT], progs[i].handler, progs[i].handler_size);
            put32(data, THA_AT + 4u * PV, 0x08000000u + HANDLER_AT);
        }
        write_file(dir, progs[i].name, "PSEG", code, sizeof code);
        write_file(dir, progs[i].name, "DSEG", data, sizeof data);
        const uint32_t at = 0x4000u + 0xC0u * i;
        const uint32_t pos = 56u * i + 256u;
        name_at(at + 4, progs[i].name);
        put16(desc, at + 58, 0xD804);
        put16(desc, at + 86, (uint16_t)((1 << 11) | (1 << 6)));
        put32(desc, at + 92, sizeof code - 1u);
        put32(desc, at + 100, sizeof data - 1u);
        put32(desc, pos + 0, at);
        name_at(pos + 4, progs[i].name);
        put16(desc, pos + 28, 1u << 14);
        put32(desc, pos + 30, 0x08000000u);
        if (progs[i].handler)
        {
            put32(desc, pos + 38, 0x08000000u + THA_AT);
            put32(desc, pos + 34, 1u << (PV - 9u)); /* own trap enable: 44B */
        }
        put32(desc, pos + 48, 0x02);
        put32(desc, pos + 52, 0x02);
    }
    (void)snprintf(descp, n, "%s/DESCRIPTION-FILE.DESC", dir);
    write_file(dir, "DESCRIPTION-FILE", "DESC", desc, sizeof desc);
}

/* ---- The host's MON thread: one job at a time -------------------------------------------- */

static struct
{
    pthread_mutex_t post, lock;
    pthread_cond_t cond;
    int (*fn)(void *arg);
    void *arg;
    int result, busy, quit;
} g_mon = {.post = PTHREAD_MUTEX_INITIALIZER,
           .lock = PTHREAD_MUTEX_INITIALIZER,
           .cond = PTHREAD_COND_INITIALIZER};

static void *mon_thread_main(void *p)
{
    (void)p;
    pthread_mutex_lock(&g_mon.lock);
    for (;;)
    {
        while (!g_mon.busy && !g_mon.quit)
        {
            pthread_cond_wait(&g_mon.cond, &g_mon.lock);
        }
        if (g_mon.quit)
        {
            break;
        }
        int (*fn)(void *) = g_mon.fn;
        void *arg = g_mon.arg;
        pthread_mutex_unlock(&g_mon.lock);
        const int r = fn(arg);
        pthread_mutex_lock(&g_mon.lock);
        g_mon.result = r;
        g_mon.busy = 0;
        pthread_cond_broadcast(&g_mon.cond);
    }
    pthread_mutex_unlock(&g_mon.lock);
    return NULL;
}

static int on_mon(void *host, int (*fn)(void *arg), void *arg)
{
    (void)host;
    pthread_mutex_lock(&g_mon.post);
    pthread_mutex_lock(&g_mon.lock);
    g_mon.fn = fn;
    g_mon.arg = arg;
    g_mon.busy = 1;
    pthread_cond_broadcast(&g_mon.cond);
    while (g_mon.busy)
    {
        pthread_cond_wait(&g_mon.cond, &g_mon.lock);
    }
    const int r = g_mon.result;
    pthread_mutex_unlock(&g_mon.lock);
    pthread_mutex_unlock(&g_mon.post);
    return r;
}

/* ---- One program with everything it needs ------------------------------------------------ */

typedef struct Slot
{
    Nd500Machine machine;
    Nd500Cpu cpu;
    MonSession session;
    Nd500MonGlue glue;
    ConsoleIO console;
    Nd500StagedDom *staged;
    MonDomainInfo info;
    Nd500RunRequest req;
    Nd500Placed placed;
    Nd500RunResult res;
    Nd500RunEnd end;
    volatile int stop;
    pthread_t thread;
    int done;
    int parked; /* it stands in debugger_stop */
    int hold_after; /* its monitor call waits after the glue, before the CPU goes on */
    int escape;     /* 1: its console has an ESCAPE typed, not yet read */
} Slot;

static char g_descp[700], g_dir[600];

static int con_read(void *c)
{
    (void)c;
    return -1;
}
static bool con_available(void *c)
{
    (void)c;
    return false;
}
static int con_wait(void *c)
{
    (void)c;
    return 0;
}
static void con_write(void *c, int ch)
{
    (void)c;
    (void)ch;
}
/* The console of case_escape: one ESCAPE (033B) typed, read once. c is the Slot. */
static int esc_peek(void *c)
{
    return __atomic_load_n(&((Slot *)c)->escape, __ATOMIC_ACQUIRE) ? 033 : -1;
}
static int esc_read(void *c)
{
    return __atomic_exchange_n(&((Slot *)c)->escape, 0, __ATOMIC_ACQ_REL) ? 033 : -1;
}
static bool esc_available(void *c)
{
    return __atomic_load_n(&((Slot *)c)->escape, __ATOMIC_ACQUIRE) != 0;
}

typedef struct GlueCall
{
    Slot *slot;
    const Nd500MonCall *call;
    uint32_t *out_resolved;
} GlueCall;

static int glue_call_job(void *arg)
{
    GlueCall *g = (GlueCall *)arg;
    return nd500_mon_glue_call(&g->slot->glue, &g->slot->cpu, g->call, g->out_resolved);
}

/* HOLD's 175B waits here, on the program's thread, as a call whose kernel call takes long. */
static struct
{
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int held, let_go;
} g_hold = {.lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};

static int slot_handler(void *context, Nd500Cpu *cpu, const Nd500MonCall *call, uint32_t *out)
{
    Slot *s = (Slot *)context;
    (void)cpu;
    GlueCall g = {s, call, out};
    if (call->mon_number == 0175)
    {
        pthread_mutex_lock(&g_hold.lock);
        g_hold.held = 1;
        pthread_cond_broadcast(&g_hold.cond);
        while (!g_hold.let_go)
        {
            pthread_cond_wait(&g_hold.cond, &g_hold.lock);
        }
        pthread_mutex_unlock(&g_hold.lock);
    }
    const int r = on_mon(NULL, glue_call_job, &g);
    if (s->hold_after)
    {
        pthread_mutex_lock(&g_hold.lock);
        g_hold.held = 1;
        pthread_cond_broadcast(&g_hold.cond);
        while (!g_hold.let_go)
        {
            pthread_cond_wait(&g_hold.cond, &g_hold.lock);
        }
        pthread_mutex_unlock(&g_hold.lock);
    }
    return r;
}

static int slot_start_job(void *arg)
{
    Slot *s = (Slot *)arg;
    mon_session_init(&s->session);
    nd500_run_machine_start(&s->machine, &s->cpu, &s->glue, 0);
    return 0;
}
static int slot_stop_job(void *arg)
{
    Slot *s = (Slot *)arg;
    nd500_run_machine_stop(&s->machine, &s->cpu);
    return 0;
}

static Slot *slot_new(void)
{
    Slot *s = (Slot *)calloc(1, sizeof *s);
    if (!s)
    {
        exit(1);
    }
    s->console = (ConsoleIO){.read_char = con_read,
                             .write_char = con_write,
                             .char_available = con_available,
                             .wait_for_input = con_wait,
                             .wait_for_new_input = con_wait};
    s->glue.session = &s->session;
    s->glue.collect_stop = 1;
    (void)on_mon(NULL, slot_start_job, s);
    s->req.machine = &s->machine;
    s->req.cpu = &s->cpu;
    s->req.args = "";
    s->staged = ndlib_staged_new();
    s->req.staged = s->staged;
    s->req.session = &s->session;
    s->req.console = &s->console;
    s->req.domain = &s->info;
    s->req.stop_flag = &s->stop;
    s->req.mon_enter = on_mon;
    s->req.mon_handler = slot_handler;
    s->req.mon_context = s;
    s->req.mon_glue = &s->glue;
    return s;
}

static void slot_free(Slot *s)
{
    (void)on_mon(NULL, slot_stop_job, s);
    ndlib_staged_free(s->staged);
    free(s);
}

static int slot_stage(Slot *s, const char *name)
{
    char why[400];
    if (ndlib_staged_load_old(s->staged, g_descp, name, why, sizeof why) != 0)
    {
        printf("  could not stage %s: %s\n", name, why);
        return 0;
    }
    nd500_run_domain_info_of(s->staged, "U", name, 1, &s->info);
    return 1;
}
static int slot_place(Slot *s, const char *name)
{
    return slot_stage(s, name) && nd500_run_place(&s->req, &s->placed) == 0;
}

static void slot_run(Slot *s)
{
    s->end = nd500_run_execute(&s->req, &s->res);
    nd500_run_release(&s->req, &s->placed);
    __atomic_store_n(&s->done, 1, __ATOMIC_RELEASE);
}
static void *slot_main(void *p)
{
    slot_run((Slot *)p);
    return NULL;
}
static void slot_thread(Slot *s)
{
    s->done = 0;
    if (pthread_create(&s->thread, NULL, slot_main, s) != 0)
    {
        exit(1);
    }
}

static int slot_wait_done(Slot *s, int seconds)
{
    for (int i = 0; i < seconds * 100; i++)
    {
        if (__atomic_load_n(&s->done, __ATOMIC_ACQUIRE))
        {
            return 1;
        }
        usleep(10000);
    }
    return 0;
}

static MonResult own_175B(MonContext *ctx)
{
    mon_set_success(ctx);
    return MON_SUCCESS;
}

/* ---- The cases --------------------------------------------------------------------------- */

/* Nothing has run in this process: two threads ask for the settings and for an instruction at the
 * same moment. */
static pthread_barrier_t g_first;
static void *first_main(void *p)
{
    (void)pthread_barrier_wait(&g_first);
    const int cache = nd500_settings()->tlb_enabled;
    const int same = strcmp(nd500_instr_mnemonic(0x00C0), "go") == 0;
    *(int *)p = (cache ? 1 : 0) | (same ? 2 : 0);
    return NULL;
}
static void case_first(void)
{
    pthread_t t[2];
    int got[2] = {0, 0};
    (void)pthread_barrier_init(&g_first, NULL, 2);
    for (int i = 0; i < 2; i++)
    {
        if (pthread_create(&t[i], NULL, first_main, &got[i]) != 0)
        {
            exit(1);
        }
    }
    for (int i = 0; i < 2; i++)
    {
        pthread_join(t[i], NULL);
        check((got[i] & 1) != 0, "the settings are read (translation cache on)");
        check((got[i] & 2) != 0, "the instruction table is filled (go)");
    }
    (void)pthread_barrier_destroy(&g_first);
}

/* Each program alone, then both at the same moment: both end as alone, after as many
 * instructions. */
static void case_two(void)
{
    static const char *const names[2] = {"RETURNS", "COUNT"};
    uint64_t alone[2];
    char what[300];
    for (int i = 0; i < 2; i++)
    {
        Slot *s = slot_new();
        check(slot_place(s, names[i]), "the program is placed");
        slot_run(s);
        check(s->end == ND500_RUN_ENDED, "alone it ends by MON 0B");
        alone[i] = s->res.steps;
        slot_free(s);
    }
    Slot *s[2];
    for (int i = 0; i < 2; i++)
    {
        s[i] = slot_new();
        check(slot_place(s[i], names[i]), "the program is placed");
    }
    slot_thread(s[0]);
    slot_thread(s[1]);
    for (int i = 0; i < 2; i++)
    {
        pthread_join(s[i]->thread, NULL);
        (void)snprintf(what, sizeof what, "%s: ended by MON 0B (end %d, %.150s)", names[i],
                       (int)s[i]->end, s[i]->res.text);
        check(s[i]->end == ND500_RUN_ENDED, what);
        (void)snprintf(what, sizeof what, "%s: %llu instructions, alone %llu", names[i],
                       (unsigned long long)s[i]->res.steps, (unsigned long long)alone[i]);
        check(s[i]->res.steps == alone[i], what);
        slot_free(s[i]);
    }
}

/* A program's session has a file open and a device reserved; another machine starts and ends. */
static int files_open_job(void *arg)
{
    Slot *s = (Slot *)arg;
    MonSession *before = mon_session_serve(&s->session);
    mon_config_set_current_user("U");
    const int n = mon_file_open("LEAVE", "PSEG", ACCESS_SEQ_READ);
    const int r = mon_reserve_device(60u, IO_FLAG_INPUT, false);
    (void)mon_session_serve(before);
    return r == 0 ? n : -1;
}
static int files_left_job(void *arg)
{
    Slot *s = (Slot *)arg;
    MonSession *before = mon_session_serve(&s->session);
    const OpenFileEntry *e = mon_file_table_get(s->info.known);
    const int r = (e && e->in_use && e->host_file ? 1 : 0) |
                  (mon_is_device_reserved(60u, IO_FLAG_INPUT) ? 2 : 0);
    (void)mon_session_serve(before);
    return r;
}
static int files_serve_job(void *arg)
{
    (void)mon_session_serve((MonSession *)arg);
    return 0;
}
static int files_close_job(void *arg)
{
    (void)arg;
    mon_file_table_close_all_for_exit(NULL);
    return 0;
}
static void case_files(void)
{
    Slot *one = slot_new();
    one->info.known = on_mon(NULL, files_open_job, one);
    check(one->info.known >= 64, "a file is open and a device reserved");
    Slot *two = slot_new();
    int left = on_mon(NULL, files_left_job, one);
    check((left & 1) != 0, "another machine started: the file is still open");
    check((left & 2) != 0, "another machine started: the device is still reserved");
    /* the end of a machine while the first session is the one being served */
    (void)on_mon(NULL, files_serve_job, &one->session);
    slot_free(two);
    (void)on_mon(NULL, files_serve_job, NULL);
    left = on_mon(NULL, files_left_job, one);
    check((left & 1) != 0, "the other machine ended: the file is still open");
    check((left & 2) != 0, "the other machine ended: the device is still reserved");
    (void)on_mon(NULL, files_serve_job, &one->session);
    (void)on_mon(NULL, files_close_job, NULL);
    (void)on_mon(NULL, files_serve_job, NULL);
    slot_free(one);
}

/* Two domains staged, the first placed after the second was staged; then one domain twice. */
static void case_stage(void)
{
    static const char *const names[2][2] = {{"COUNT", "LEAVE"}, {"COUNT", "COUNT"}};
    static const uint64_t steps[2][2] = {{3000002, 1}, {3000002, 3000002}};
    char what[200];
    for (int round = 0; round < 2; round++)
    {
        Slot *s[2];
        for (int i = 0; i < 2; i++)
        {
            s[i] = slot_new();
            check(slot_stage(s[i], names[round][i]), "staged");
        }
        for (int i = 0; i < 2; i++)
        {
            check(nd500_run_place(&s[i]->req, &s[i]->placed) == 0, "placed after both were staged");
            slot_run(s[i]);
            (void)snprintf(what, sizeof what, "%s: end %d, %llu instructions (%llu)",
                           names[round][i], (int)s[i]->end, (unsigned long long)s[i]->res.steps,
                           (unsigned long long)steps[round][i]);
            check(s[i]->end == ND500_RUN_ENDED && s[i]->res.steps == steps[round][i], what);
        }
        slot_free(s[0]);
        slot_free(s[1]);
    }
}

/* The same with a :DOM file: it runs until the end from the object that holds it, while the default
 * object holds another. */
static void case_stage_dom(void)
{
    /* a :DOM with one program segment (1): COUNT, then LEAVE */
    static uint8_t dom[0x1000 + 0x800];
    const uint32_t seg = 0x254u + 56u; /* segment 1 */
    char path[2][700], why[300];
    memset(dom, 0, sizeof dom);
    put32(dom, 0xD0, 0x1000);      /* the link part: the body starts behind it */
    put32(dom, 0xD8, 0x08000000u); /* the start address */
    dom[6] = 0xF8; /* a domain */
    put32(dom, seg + 0, 0x1000);
    put32(dom, seg + 4, sizeof code_count);
    put32(dom, seg + 8, 1u << 13);
    memcpy(&dom[0x1000], code_count, sizeof code_count);
    write_file(g_dir, "ONE", "DOM", dom, sizeof dom);
    put32(dom, seg + 4, sizeof code_leave);
    memcpy(&dom[0x1000], code_leave, sizeof code_leave);
    write_file(g_dir, "TWO", "DOM", dom, sizeof dom);
    Slot *s[2];
    for (int i = 0; i < 2; i++)
    {
        s[i] = slot_new();
        (void)snprintf(path[i], sizeof path[i], "%s/%s.DOM", g_dir, i ? "TWO" : "ONE");
        check(nd500_run_stage_dom_to(s[i]->staged, path[i], &s[i]->info, why, sizeof why) == 1,
              "the :DOM is staged");
    }
    for (int i = 0; i < 2; i++)
    {
        check(nd500_run_place(&s[i]->req, &s[i]->placed) == 0, "placed after both were staged");
        slot_run(s[i]);
        char what[200];
        (void)snprintf(what, sizeof what, "%s.DOM: end %d, %llu instructions (%.60s)", i ? "TWO" : "ONE",
                       (int)s[i]->end, (unsigned long long)s[i]->res.steps, s[i]->res.text);
        check(s[i]->end == ND500_RUN_ENDED && s[i]->res.steps == (i ? 1u : 3000002u), what);
        slot_free(s[i]);
    }
}

/* Two machines, both with a program in domain 1 whose data segment grows on a fault; GROW touches a new
 * page of it in every turn. One ends (its page tables are given back), the other goes on. */
static void case_grow(void)
{
    Slot *s[2];
    char what[200];
    for (int i = 0; i < 2; i++)
    {
        s[i] = slot_new();
        check(slot_place(s[i], "GROW"), "the program is placed");
        (void)snprintf(what, sizeof what, "in domain %d", s[i]->placed.domain);
        check(s[i]->placed.domain == 1, what);
        uint32_t seg = 0;
        check(nd500_mon_allocate_segment(&s[i]->cpu, &s[i]->machine, 1, 3, 2048, &seg) == 0 && seg == 3,
              "422B's routine makes segment 3 of one page");
    }
    slot_thread(s[0]);
    pthread_join(s[0]->thread, NULL);
    (void)snprintf(what, sizeof what, "the first ends (end %d, %.100s)", (int)s[0]->end,
                   s[0]->res.text);
    check(s[0]->end == ND500_RUN_ENDED, what);
    slot_free(s[0]);
    slot_thread(s[1]);
    pthread_join(s[1]->thread, NULL);
    (void)snprintf(what, sizeof what, "the second grows its own segment (end %d, %.100s)",
                   (int)s[1]->end, s[1]->res.text);
    check(s[1]->end == ND500_RUN_ENDED, what);
    slot_free(s[1]);
}

/* Ten machines at the same time each have a translation cache; a page table written in one
 * machine marks no cache of another; one machine is freed while another runs. */
static void case_caches(void)
{
    enum { N = 10 };
    Slot *s[N];
    int have = 0;
    for (int i = 0; i < N; i++)
    {
        s[i] = slot_new();
        have += s[i]->cpu.tlb != NULL;
    }
    char what[100];
    (void)snprintf(what, sizeof what, "%d of %d machines have a translation cache", have, N);
    check(have == N, what);
    if (!s[1]->cpu.tlb)
    {
        return;
    }
    check(slot_place(s[0], "GROW") && slot_place(s[1], "COUNT"), "two programs are placed");
    uint32_t seg = 0;
    check(nd500_mon_allocate_segment(&s[0]->cpu, &s[0]->machine, 1, 3, 2048, &seg) == 0,
          "the first one's segment 3");
    __atomic_store_n(&s[1]->cpu.tlb->flush_pending, 0u, __ATOMIC_RELAXED);
    slot_run(s[0]); /* writes its page tables 40 times */
    check(s[0]->end == ND500_RUN_ENDED, "the first one has grown and ended");
    check(__atomic_load_n(&s[1]->cpu.tlb->flush_pending, __ATOMIC_RELAXED) == 0,
          "its page table writes have not marked the second one's cache");
    slot_thread(s[1]);
    slot_free(s[0]);
    for (int i = 2; i < N; i++)
    {
        slot_free(s[i]);
    }
    pthread_join(s[1]->thread, NULL);
    check(s[1]->end == ND500_RUN_ENDED, "the second ran to its end while the others were freed");
    slot_free(s[1]);
}

/* A bad argument address makes the trap in the monitor call, on the MON thread. Before the program's
 * thread has seen it, another CPU is stepped: the trap is the first one's only. */
static void case_traps(void)
{
    Slot *a = slot_new();
    Slot *b = slot_new();
    char what[300];
    check(slot_place(a, "BADARG") && slot_place(b, "COUNT"), "two programs are placed");
    a->hold_after = 1;
    slot_thread(a);
    pthread_mutex_lock(&g_hold.lock);
    while (!g_hold.held)
    {
        pthread_cond_wait(&g_hold.cond, &g_hold.lock);
    }
    pthread_mutex_unlock(&g_hold.lock);
    int ok = 0;
    b->machine.run_flag = 1;
    for (int i = 0; i < 1000; i++)
    {
        ok += nd500_cpu_step(&b->cpu) ? 1 : 0;
    }
    (void)snprintf(what, sizeof what, "the other CPU made %d of 1000 instructions", ok);
    check(ok == 1000 && b->machine.stop_reason == STOP_NONE, what);
    b->machine.run_flag = 0;
    pthread_mutex_lock(&g_hold.lock);
    g_hold.let_go = 1;
    pthread_cond_broadcast(&g_hold.cond);
    pthread_mutex_unlock(&g_hold.lock);
    pthread_join(a->thread, NULL);
    (void)snprintf(what, sizeof what, "the first ends by its own fault (end %d, stop %d, %.150s)",
                   (int)a->end, a->res.stop_reason, a->res.text);
    check(a->end == ND500_RUN_FAULT && a->machine.stop_data == 0x30000180u, what);
    nd500_run_release(&b->req, &b->placed);
    slot_free(b);
    slot_free(a);
}

static uint64_t count_of(Slot *s)
{
    nd500_cpu_lock(&s->machine); /* as a debugger reads it: the run hands the lock over */
    const uint64_t n = s->cpu.instruction_count;
    nd500_cpu_unlock(&s->machine);
    return n;
}

/* Two programs that never end run at the same time. Both instruction counts move in the same
 * second, and neither is kept to half of what it does alone. */
static void case_same_second(void)
{
    char what[200];
    Slot *s[2];
    for (int i = 0; i < 2; i++)
    {
        s[i] = slot_new();
        check(slot_place(s[i], "LOOP"), "the program is placed");
    }
    const uint64_t none[2] = {count_of(s[0]), count_of(s[1])};
    slot_thread(s[0]);
    slot_thread(s[1]);
    for (int i = 0; i < 200 && (count_of(s[0]) == none[0] || count_of(s[1]) == none[1]); i++)
    {
        usleep(10000);
    }
    uint64_t at[2] = {count_of(s[0]), count_of(s[1])};
    usleep(300000);
    for (int i = 0; i < 2; i++)
    {
        const uint64_t d = count_of(s[i]) - at[i];
        (void)snprintf(what, sizeof what, "program %d: %llu instructions in the same 0.3 s", i,
                       (unsigned long long)d);
        check(d > 0, what);
    }
    for (int i = 0; i < 2; i++)
    {
        mon_wait_stop(&s[i]->stop, 1);
        pthread_join(s[i]->thread, NULL);
        check(s[i]->end == ND500_RUN_ABORTED, "the stop flag ends it");
        check(s[i]->res.abort == ND500_RUN_ABORT_STOP_FLAG, "the result says it was the stop flag");
        /* LOOP is one jump to itself: P is where it was placed to start */
        (void)snprintf(what, sizeof what, "P is the loop's own address (P %08X, start %08X, %u %o)",
                       (unsigned)s[i]->res.p, (unsigned)s[i]->placed.start,
                       (unsigned)s[i]->res.p_segment, (unsigned)s[i]->res.p_address);
        check(s[i]->res.p == s[i]->placed.start && s[i]->res.p_segment == (s[i]->placed.start >> 27) &&
                  s[i]->res.p_address == (s[i]->placed.start & 0x07FFFFFFu),
              what);
        slot_free(s[i]);
    }
}

/* ESCAPE typed while LOOP computes: the run ends ABORTED, the result says ESCAPE while running
 * and gives P (sintranx prints ` *** N500 USER BREAK AT:  <segment> <address>B ***` from it). */
static void case_escape(void)
{
    char what[200];
    Slot *s = slot_new();
    s->console.context = s;
    s->console.peek_char = esc_peek;
    s->console.read_char = esc_read;
    check(slot_place(s, "LOOP"), "the program is placed");
    __atomic_store_n(&s->escape, 1, __ATOMIC_RELEASE);
    slot_thread(s);
    check(slot_wait_done(s, 30), "ESCAPE ends the loop");
    pthread_join(s->thread, NULL);
    (void)snprintf(what, sizeof what, "ABORTED by ESCAPE while running (end %d, abort %d)", (int)s->end,
                   (int)s->res.abort);
    check(s->end == ND500_RUN_ABORTED && s->res.abort == ND500_RUN_ABORT_ESCAPE, what);
    (void)snprintf(what, sizeof what, "P is the loop's address (P %08X, start %08X)", (unsigned)s->res.p,
                   (unsigned)s->placed.start);
    check(s->res.p == s->placed.start && s->res.p_address == (s->placed.start & 0x07FFFFFFu), what);
    slot_free(s);
}

/* ESCAPE typed while INBYTE waits in MON 1B for its terminal: ndmonlib ends the program as a user
 * break in the call (MonContext.user_break). The run ends ABORTED with a kind of its own, not as an
 * ordinary monitor-call stop, and P is where the call returns to: SINTRAN prints that address in
 * ` *** N500 USER BREAK WHEN EXECUTING MONITOR CALL AT:  1      4346B ***` (sintranx PLAN H20,
 * lane 2, IN01: MON 1B with resume address 4346B). */
static void case_escape_call(void)
{
    char what[300];
    Slot *s = slot_new();
    s->console.context = s;
    s->console.peek_char = esc_peek;
    s->console.read_char = esc_read;
    s->console.char_available = esc_available;
    check(slot_place(s, "INBYTE"), "the program is placed");
    __atomic_store_n(&s->escape, 1, __ATOMIC_RELEASE);
    slot_thread(s);
    check(slot_wait_done(s, 30), "ESCAPE ends the read");
    pthread_join(s->thread, NULL);
    (void)snprintf(what, sizeof what, "ABORTED by ESCAPE in a monitor call (end %d, abort %d, text %.120s)",
                   (int)s->end, (int)s->res.abort, s->res.text);
    check(s->end == ND500_RUN_ABORTED && s->res.abort == ND500_RUN_ABORT_ESCAPE_CALL, what);
    (void)snprintf(what, sizeof what, "P is the return address of the MON 1B (P %08X, start %08X)",
                   (unsigned)s->res.p, (unsigned)s->placed.start);
    check(s->res.p == s->placed.start + 16u && s->res.p_segment == 1u &&
              s->res.p_address == ((s->placed.start + 16u) & 0x07FFFFFFu),
          what);
    slot_free(s);
}

/* One program is held in a monitor call; the other runs to its end meanwhile. */
static void case_held(void)
{
    Slot *a = slot_new();
    Slot *b = slot_new();
    check(slot_place(a, "HOLD") && slot_place(b, "COUNT"), "two programs are placed");
    slot_thread(a);
    pthread_mutex_lock(&g_hold.lock);
    while (!g_hold.held)
    {
        pthread_cond_wait(&g_hold.cond, &g_hold.lock);
    }
    pthread_mutex_unlock(&g_hold.lock);
    slot_thread(b);
    check(slot_wait_done(b, 60), "the other ends while the first is held in its monitor call");
    check(!slot_wait_done(a, 0), "the first is held still");
    pthread_mutex_lock(&g_hold.lock);
    g_hold.let_go = 1;
    pthread_cond_broadcast(&g_hold.cond);
    pthread_mutex_unlock(&g_hold.lock);
    pthread_join(a->thread, NULL);
    pthread_join(b->thread, NULL);
    check(a->end == ND500_RUN_ENDED && b->end == ND500_RUN_ENDED, "both end by MON 0B");
    slot_free(a);
    slot_free(b);
}

static int nothing_job(void *arg)
{
    (void)arg;
    return 7;
}
static double now_s(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* One program in 104B for 100 seconds: the MON thread serves another at once, and the stop flag ends
 * the wait. */
static void case_wait_104(void)
{
    Slot *s = slot_new();
    check(slot_place(s, "WAITS"), "the program is placed");
    slot_thread(s);
    usleep(300000); /* it is in its 104B */
    const double t = now_s();
    check(on_mon(NULL, nothing_job, NULL) == 7 && now_s() - t < 1.0, "the MON thread is free");
    check(!slot_wait_done(s, 0), "the program waits");
    mon_wait_stop(&s->stop, 1);
    pthread_join(s->thread, NULL);
    check(s->end == ND500_RUN_ABORTED && now_s() - t < 2.0, "the stop flag ends its wait");
    slot_free(s);
}

static int end_session_job(void *arg)
{
    mon_session_end(&((Slot *)arg)->session);
    return 0;
}

/* The console of a session goes while its program is at a monitor call that takes long: the call it
 * makes after that is refused by name. */
static void case_session_end(void)
{
    Slot *s = slot_new();
    check(slot_place(s, "HOLD"), "the program is placed");
    slot_thread(s);
    pthread_mutex_lock(&g_hold.lock);
    while (!g_hold.held)
    {
        pthread_cond_wait(&g_hold.cond, &g_hold.lock);
    }
    pthread_mutex_unlock(&g_hold.lock);
    (void)on_mon(NULL, end_session_job, s);
    pthread_mutex_lock(&g_hold.lock);
    g_hold.let_go = 1;
    pthread_cond_broadcast(&g_hold.cond);
    pthread_mutex_unlock(&g_hold.lock);
    pthread_join(s->thread, NULL);
    check(s->end == ND500_RUN_MON_STOP && strstr(s->res.text, "ended") != NULL,
          "its call is refused by name");
    (void)on_mon(NULL, end_session_job, s);
    slot_free(s);
}

/* Two machine starts at once, with no thread of the host in between: each gives the process-wide
 * services, which the other reads (ThreadSanitizer reported it before the write was dropped). */
static void *start_main(void *arg)
{
    Slot *s = (Slot *)arg;
    nd500_run_machine_start(&s->machine, &s->cpu, &s->glue, 4u << 20u);
    nd500_run_machine_stop(&s->machine, &s->cpu);
    return NULL;
}
static void case_starts(void)
{
    static Slot a, b;
    pthread_t ta, tb;
    if (pthread_create(&ta, NULL, start_main, &a) != 0 || pthread_create(&tb, NULL, start_main, &b) != 0)
    {
        exit(1);
    }
    (void)pthread_join(ta, NULL);
    (void)pthread_join(tb, NULL);
    check(nd500_mon_get_services() == nd500_mon_glue_services(), "two machine starts at once: the services are set");
    /* A start clears the trap store of its own CPU, not the one its thread has at that moment */
    nd500_trap_set_state(1u, 0u, 0u, "another CPU's trap");
    nd500_run_machine_start(&a.machine, &a.cpu, &a.glue, 4u << 20u);
    check(nd500_trap_occurred() == 1, "a machine start leaves the thread's other trap store alone");
    nd500_run_machine_stop(&a.machine, &a.cpu);
    nd500_trap_clear();
}

#ifdef DAP_ENABLED
/* ---- A debugger on one of two programs --------------------------------------------------- */

static DAPServer *g_srv;

/* The callback libdap calls for a request; the arguments are in current_command. */
static int dap_request(DAPCommandType command)
{
    g_srv->current_command.type = command;
    return g_srv->command_callbacks[command](g_srv);
}

static void dap_server_new(Nd500Machine *m)
{
    DAPServerConfig config;
    memset(&config, 0, sizeof config);
    config.transport.type = DAP_TRANSPORT_TCP;
    config.transport.config.tcp.host = "localhost";
    g_srv = dap_server_create(&config);
    if (!g_srv || nd500_dap_bind(m, g_srv) != 0)
    {
        exit(1);
    }
    g_srv->is_running = true;
    g_srv->debugger_state.program_context = -1;
}

static int dap_attach(int64_t number)
{
    g_srv->debugger_state.program_context = number;
    return dap_request(DAP_CMD_ATTACH);
}

static int dap_breakpoint(uint32_t address, int count)
{
    InstructionBreakpointCommandContext *c = &g_srv->current_command.context.instruction_breakpoint;
    uint32_t addresses[1] = {address};
    DAPBreakpoint bp[1];
    memset(c, 0, sizeof *c);
    memset(bp, 0, sizeof bp);
    c->breakpoint_count = count;
    c->addresses = addresses;
    c->breakpoints = bp;
    const int r = dap_request(DAP_CMD_SET_INSTRUCTION_BREAKPOINTS);
    const int verified = bp[0].verified;
    free((void *)bp[0].message);
    return r == 0 && (count == 0 || verified);
}

static uint64_t steps_of(Slot *s)
{
    nd500_cpu_lock(&s->machine);
    const uint64_t n = s->cpu.instruction_count;
    nd500_cpu_unlock(&s->machine);
    return n;
}
/* It goes on within 20 seconds. */
static int goes_on(Slot *s)
{
    const uint64_t before = steps_of(s);
    for (int i = 0; i < 2000; i++)
    {
        if (steps_of(s) > before)
        {
            return 1;
        }
        usleep(10000);
    }
    return 0;
}
static int stands_still(Slot *s)
{
    const uint64_t before = steps_of(s);
    usleep(100000);
    return steps_of(s) == before;
}
static int wait_parked(Slot *s)
{
    for (int i = 0; i < 2000 && !__atomic_load_n(&s->parked, __ATOMIC_ACQUIRE); i++)
    {
        usleep(10000);
    }
    return __atomic_load_n(&s->parked, __ATOMIC_ACQUIRE);
}

static int slot_debugger_stop(void *host)
{
    Slot *s = (Slot *)host;
    __atomic_store_n(&s->parked, 1, __ATOMIC_RELEASE);
    const int go_on = nd500_run_park(&s->machine, &s->stop);
    __atomic_store_n(&s->parked, 0, __ATOMIC_RELEASE);
    return go_on;
}
static Slot *slot_debugged(const char *name)
{
    Slot *s = slot_new();
    s->req.debugger_stop = slot_debugger_stop;
    s->req.host = s;
    check(slot_place(s, name), "the program is placed");
    return s;
}
static void slot_end(Slot *s)
{
    mon_wait_stop(&s->stop, 1);
    pthread_join(s->thread, NULL);
}

/* A pause stops the program where it is; a continue lets it go on. */
static void case_dap_pause(void)
{
    Slot *s = slot_debugged("LOOP");
    dap_server_new(&s->machine);
    slot_thread(s);
    check(goes_on(s), "the program runs");
    check(dap_request(DAP_CMD_ATTACH) == 0 && dap_request(DAP_CMD_PAUSE) == 0, "attach and pause");
    check(wait_parked(s) && stands_still(s) && !slot_wait_done(s, 0), "it is stopped, not ended");
    check(dap_request(DAP_CMD_CONTINUE) == 0 && goes_on(s), "a continue lets it go on");
    slot_end(s);
    check(s->end == ND500_RUN_ABORTED, "the stop flag ends it");
    slot_free(s);
    dap_server_free(g_srv);
}

/* Two programs, the debugger attached to one by its number. */
static void case_dap_attach(void)
{
    Slot *a = slot_debugged("LOOP");
    Slot *b = slot_debugged("LOOP");
    const uint32_t loop_at = a->placed.start;
    dap_server_new(NULL);
    check(dap_attach(-1) != 0, "with no program an attach is refused");
    check(nd500_dap_add_machine(&a->machine, 1, "A") == 0 &&
              nd500_dap_add_machine(&b->machine, 2, "B") == 0,
          "two programs are known");
    check(nd500_dap_add_machine(&b->machine, 3, "B") != 0, "a program is known once");
    slot_thread(a);
    slot_thread(b);
    check(goes_on(a) && goes_on(b), "both run");
    check(dap_attach(-1) != 0, "an attach that names none of two is refused");
    check(dap_attach(7) != 0, "an attach to a number that is not there is refused");

    check(dap_attach(2) == 0 && dap_request(DAP_CMD_PAUSE) == 0, "attach to B and pause");
    check(wait_parked(b) && stands_still(b), "B is stopped");
    check(goes_on(a), "A goes on");
    check(dap_request(DAP_CMD_CONTINUE) == 0 && goes_on(b), "B goes on");

    check(dap_breakpoint(loop_at, 1), "a breakpoint in the loop both programs run");
    check(wait_parked(b) && stands_still(b), "it stops B");
    check(goes_on(a) && a->machine.bp_mgr->bp_count == 0, "A has no breakpoint and goes on");

    check(dap_attach(1) == 0 && a->machine.bp_mgr->bp_count == 0, "attach to A");
    nd500_cpu_lock(&b->machine);
    const int left = b->machine.bp_mgr->bp_count;
    const int hooks = b->machine.bp_mgr->log_hook != NULL || b->machine.step_hook != NULL;
    nd500_cpu_unlock(&b->machine);
    check(left == 0 && !hooks, "nothing of the debugger is left in B");
    check(wait_parked(b) && stands_still(b), "B stays stopped");
    check(dap_breakpoint(loop_at, 1) && wait_parked(a), "a breakpoint stops A");
    check(dap_attach(2) == 0 && dap_request(DAP_CMD_CONTINUE) == 0 && goes_on(b), "back to B: it goes on");
    check(wait_parked(a) && stands_still(a), "A stays stopped");

    slot_end(b);
    nd500_dap_remove_machine(&b->machine, 0);
    check(dap_request(DAP_CMD_CONTINUE) != 0, "a program that has ended takes no requests");
    slot_free(b);
    check(dap_request(DAP_CHECK_CPU_EVENTS) == 0, "its end is told");
    check(dap_attach(-1) == 0 && dap_request(DAP_CMD_CONTINUE) == 0 && goes_on(a),
          "the one that is left is taken without a number");
    slot_end(a);
    nd500_dap_remove_machine(&a->machine, 0);
    slot_free(a);
    dap_server_free(g_srv);
}
#endif

static const struct
{
    const char *name;
    void (*run)(void);
} cases[] = {
    {"grow", case_grow},
    {"caches", case_caches},
    {"traps", case_traps},
    {"same_second", case_same_second},
    {"escape", case_escape},
    {"escape_call", case_escape_call},
    {"held", case_held},
    {"wait_104", case_wait_104},
    {"session_end", case_session_end},
    {"stage", case_stage},
    {"stage_dom", case_stage_dom},
    {"first", case_first},
    {"files", case_files},
    {"two", case_two},
    {"starts", case_starts},
#ifdef DAP_ENABLED
    {"dap_pause", case_dap_pause},
    {"dap_attach", case_dap_attach},
#endif
};

static int start_job(void *arg)
{
    mon_config_set_sintran_root((const char *)arg);
    mon_init();
    mon_register(0175, "175B", "US5", "UserDef5", "the test's own", own_175B, MON_STATUS_VALIDATED, 1);
    return 0;
}

int main(int argc, char **argv)
{
    char root[] = "/tmp/nd500x-runmany-XXXXXX", dir[600], cwd[600];
    if (!mkdtemp(root) || !getcwd(cwd, sizeof cwd) || chdir(root) != 0)
    {
        perror(root);
        return 1;
    }
    (void)snprintf(dir, sizeof dir, "%s/U", root);
    (void)mkdir(dir, 0755);
    (void)snprintf(g_dir, sizeof g_dir, "%s", dir);
    make_domains(dir, g_descp, sizeof g_descp);
    pthread_t mon;
    if (pthread_create(&mon, NULL, mon_thread_main, NULL) != 0)
    {
        return 1;
    }
    (void)on_mon(NULL, start_job, root);
    int known = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
    {
        if (argc > 1 && strcmp(argv[1], cases[i].name) != 0)
        {
            continue;
        }
        known = 1;
        printf("-- %s\n", cases[i].name);
        cases[i].run();
    }
    check(known, "the case is known");
    pthread_mutex_lock(&g_mon.lock);
    g_mon.quit = 1;
    pthread_cond_broadcast(&g_mon.cond);
    pthread_mutex_unlock(&g_mon.lock);
    pthread_join(mon, NULL);
    if (chdir(cwd) != 0)
    {
        perror(cwd);
    }
    char cmd[700];
    (void)snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0)
    {
        fprintf(stderr, "could not remove %s\n", root);
    }
    printf("%s\n", failures ? "FAILURES PRESENT" : "All run-many tests passed");
    return failures ? 1 : 0;
}
