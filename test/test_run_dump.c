/*
 * test_run_dump.c - which ends of a program write a dump (nd500_dump.h), what is in it, and that
 * a machine in any state can be dumped.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * The programs are old-format domains, as in test_run_stops.c.
 */
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/cpu/nd500_mmu.h"
#include "../src/ndlib/ndlib.h"
#include "nd500_dump.h"
#include "nd500_run.h"
#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_dump.h>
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

typedef struct Prog
{
    const char *name;
    uint8_t code[32];
    uint32_t size;
} Prog;

/* LEAVE: MON 0B. FAULT: call 0x10000000,$0, a segment the domain has not got. UNKNOWN: MON 145B.
 * LOOP: go to itself (byte go, displacement 0). READ: MON 1B from device 1. ERROR: MON 65B of
 * error 46B, the program's own end. BIG: as FAULT, with a megabyte of data. ONEFAULT: MON 2B
 * OUTBT of the byte 61B (the digit 1, data word 4) to device 1 with no line end, then as FAULT
 * (shell_stop_line.cmake). */
static const Prog progs[] = {
    {"LEAVE", {0xC3, 0xF8, 0, 0, 0, 0}, 6},
    {"FAULT", {0xC3, 0x10, 0, 0, 0, 0}, 6},
    {"UNKNOWN", {0xC3, 0xF8, 0, 0, 0x65, 0}, 6},
    {"LOOP", {0xC0, 0x00}, 2},
    {"READ", {0xC3, 0xF8, 0, 0, 1, 2, 0xC4, 8, 0, 0, 0, 0xC4, 8, 0, 0, 4}, 16},
    {"ERROR", {0xC3, 0xF8, 0, 0, 0x35, 1, 0xC4, 8, 0, 0, 8}, 11},
    {"BIG", {0xC3, 0x10, 0, 0, 0, 0}, 6},
    {"ONEFAULT",
     {0xC3, 0xF8, 0, 0, 2, 2, 0xC4, 8, 0, 0, 0, 0xC4, 8, 0, 0, 4, 0xC3, 0x10, 0, 0, 0, 0},
     22},
};
#define NPROGS (sizeof progs / sizeof progs[0])

static uint8_t desc[0x5000];
static void put16(uint32_t at, uint16_t v)
{
    desc[at] = (uint8_t)(v >> 8);
    desc[at + 1] = (uint8_t)v;
}
static void put32(uint32_t at, uint32_t v)
{
    put16(at, (uint16_t)(v >> 16));
    put16(at + 2, (uint16_t)v);
}
static void name_at(uint32_t at, const char *n)
{
    memcpy(&desc[at], n, strlen(n));
    desc[at + strlen(n)] = '\'';
}

static void write_file(const char *dir, const char *name, const void *p, size_t n)
{
    char path[400];
    (void)snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f)
    {
        perror(path);
        exit(1);
    }
    (void)fwrite(p, 1, n, f);
    (void)fclose(f);
}

static void make_domains(const char *dir, char *descp, size_t n)
{
    for (uint32_t i = 0; i < NPROGS; i++)
    {
        static uint8_t data[0x80000];
        const uint32_t size = strcmp(progs[i].name, "BIG") == 0 ? sizeof data : 0x1000u;
        for (uint32_t k = 0; k < sizeof data; k++)
        {
            data[k] = k < 0x1000u ? 0 : (uint8_t)(k >> 11 | 1u);
        }
        char f[64];
        data[3] = 1;     /* device 1 */
        data[7] = 061;   /* the byte ONEFAULT writes: the digit 1 */
        data[11] = 046;  /* the error number */
        (void)snprintf(f, sizeof f, "%s.PSEG", progs[i].name);
        write_file(dir, f, progs[i].code, progs[i].size);
        (void)snprintf(f, sizeof f, "%s.DSEG", progs[i].name);
        write_file(dir, f, data, size);
        const uint32_t at = 0x4000u + 0xC0u * i;
        name_at(at + 4, progs[i].name);
        put16(at + 58, 0xD804);
        put16(at + 86, (uint16_t)((1 << 11) | (1 << 6)));
        put32(at + 92, progs[i].size - 1u);
        put32(at + 100, size - 1u);
        const uint32_t pos = 56u * i + 256u;
        put32(pos + 0, at);
        name_at(pos + 4, progs[i].name);
        put16(pos + 28, 1u << 14);
        put32(pos + 30, 0x08000000u);
        put32(pos + 48, 0x02);
        put32(pos + 52, 0x02);
    }
    (void)snprintf(descp, n, "%s/DESCRIPTION-FILE.DESC", dir);
    write_file(dir, "DESCRIPTION-FILE.DESC", desc, sizeof desc);
}

static Nd500Machine g_machine;
static Nd500Cpu g_cpu;
static char g_descp[400];
static char g_user_dir[200];
/* the dumps: in the user's dump folder beside the SINTRAN root (ndmonlib docs/dump-files.md) */
static char g_dump_dir[220];
static MonSession g_session;

/* A terminal whose input has ended. */
static int con_read(void *ctx)
{
    (void)ctx;
    return -1;
}
static bool con_available(void *ctx)
{
    (void)ctx;
    return false;
}
static int con_wait(void *ctx)
{
    (void)ctx;
    return 0;
}
static char g_out[2000];
static size_t g_out_n;
static void con_write(void *ctx, int ch)
{
    (void)ctx;
    if (g_out_n < sizeof g_out - 1)
    {
        g_out[g_out_n++] = (char)ch;
        g_out[g_out_n] = '\0';
    }
}
static ConsoleIO g_console = {.read_char = con_read,
                              .write_char = con_write,
                              .char_available = con_available,
                              .wait_for_input = con_wait,
                              .wait_for_new_input = con_wait};

static int dumps(void)
{
    int n = 0;
    DIR *d = opendir(g_dump_dir);
    const struct dirent *e;
    while (d && (e = readdir(d)) != NULL)
    {
        const size_t len = strlen(e->d_name);
        n += len > 5 && strcmp(&e->d_name[len - 5], ".DUMP") == 0;
    }
    if (d)
    {
        (void)closedir(d);
    }
    return n;
}

/* What another session sees between two ndmonlib steps of the run. */
static int g_steps_entered;
static int g_served_other;
static MonSession g_other;
static int host_enter(void *host, int (*fn)(void *arg), void *arg)
{
    (void)host;
    g_steps_entered++;
    /* another session's monitor call, between the run's steps */
    MonContext ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.session = &g_other;
    ctx.mon_number = 0776;
    (void)mon_dispatch(&ctx);
    const int r = fn(arg);
    MonSession *served = mon_session_serve(NULL);
    g_served_other += served == &g_other;
    (void)mon_session_serve(served);
    return r;
}

typedef enum Extra
{
    PLAIN,
    BAD_B,
    CHAIN_LOOPS,
    BAD_TABLES
} Extra;

static void poke(uint32_t address, uint32_t v)
{
    const uint32_t p = nd500_mmu_peek_space(&g_cpu, address, (uint8_t)g_cpu.CED, 0);
    for (uint32_t i = 0; i < 4u && p != 0xFFFFFFFFu; i++)
    {
        g_machine.memory[p + i] = (uint8_t)(v >> (24u - 8u * i));
    }
}

static Nd500RunEnd run(const char *name, uint64_t steps, volatile int *stop, int enter,
                       Nd500RunResult *res, MonDump **extra_dump, Extra extra)
{
    char why[400];
    Nd500RunRequest req;
    MonDomainInfo info;
    Nd500Placed placed;
    if (ndlib_load_old_domain(g_descp, name, why, sizeof why) != 0)
    {
        printf("  %s\n", why);
        return ND500_RUN_PLACE_FAILED;
    }
    nd500_run_domain_info("RONNY", name, 1, &info);
    memset(&req, 0, sizeof req);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "ONE,TWO";
    req.domain = &info;
    req.max_steps = steps;
    req.session = &g_session;
    req.console = &g_console;
    req.stop_flag = stop;
    req.program_name = name;
    req.mon_enter = enter ? host_enter : NULL;
    Nd500RunEnd end = ND500_RUN_PLACE_FAILED;
    if (nd500_run_place(&req, &placed) == 0)
    {
        end = nd500_run_execute(&req, res);
        if (extra_dump)
        {
            if (extra == BAD_B)
            {
                g_cpu.B = 0xFFFFFFFEu;
                g_cpu.TOS = 0xFFFFFFFFu;
                g_cpu.I[0] = 0x7FFFFFFFu;
            }
            else if (extra == CHAIN_LOOPS)
            {
                g_cpu.B = 0x08000100u; /* 100 -> 200 -> 100 */
                poke(0x08000100u, 0x08000200u);
                poke(0x08000104u, 0x08000010u);
                poke(0x08000200u, 0x08000100u);
                poke(0x08000204u, 0x08000020u);
            }
            else if (extra == BAD_TABLES)
            {
                for (uint32_t i = 0; i < MAX_PST; i++)
                {
                    g_cpu.mmu->pst[i].index_mode = (uint8_t)(i & 3u);
                    g_cpu.mmu->pst[i].physical_pfn = 0x100000u + i;
                }
            }
            *extra_dump = mon_dump_new(MON_DUMP_KIND_ND500);
            nd500_dump_cpu(*extra_dump, &g_cpu, res);
        }
        nd500_run_release(&req, &placed);
    }
    ndlib_close_dom();
    return end;
}

static char g_text[200000];
static const char *report(const char *name)
{
    char path[300];
    size_t n = 0;
    (void)snprintf(path, sizeof path, "%s/%s", g_dump_dir, name);
    FILE *f = fopen(path, "rb");
    if (f)
    {
        n = fread(g_text, 1, sizeof g_text - 1, f);
        (void)fclose(f);
    }
    for (size_t i = 0; i < n; i++) /* the text ends at the FF byte */
    {
        if ((uint8_t)g_text[i] == 0xFF)
        {
            n = i;
        }
    }
    g_text[n] = '\0';
    return g_text;
}

static int has(const char *text, const char *what)
{
    if (strstr(text, what) != NULL)
    {
        return 1;
    }
    printf("  not there: %s\n%s\n", what, text);
    return 0;
}

static void yes_row(const char *program, uint64_t steps, volatile int *stop, Nd500RunEnd want,
                    const char *line)
{
    Nd500RunResult res;
    char what[400];
    char file[64];
    const int before = dumps();
    const Nd500RunEnd end = run(program, steps, stop, 0, &res, NULL, PLAIN);
    (void)snprintf(what, sizeof what, "%s: end %d (wanted %d), dump \"%s\" %s", program, (int)end,
                   (int)want, res.dump.name, res.dump.why);
    check(end == want && res.dump.name[0] && dumps() == before + 1, what);
    (void)snprintf(file, sizeof file, "%s", res.dump.name);
    char *colon = strchr(file, ':');
    if (colon)
    {
        *colon = '.';
    }
    check(has(report(file), line), "its report says why");
}

static void no_row(const char *program, volatile int *stop, Nd500RunEnd want)
{
    Nd500RunResult res;
    char what[400];
    const int before = dumps();
    const Nd500RunEnd end = run(program, 1000000, stop, 0, &res, NULL, PLAIN);
    (void)snprintf(what, sizeof what, "%s: end %d (wanted %d), no dump and no word of one (%s)",
                   program, (int)end, (int)want, res.dump.why);
    check(end == want && !res.dump.name[0] && !res.dump.why[0] && dumps() == before, what);
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* The bytes of an index page (space 'T') of the dump, or NULL. A page of zeros is given as one. */
static const uint8_t *index_page(const MonDumpBlock *mem, uint32_t page)
{
    static const uint8_t zeros[NBPG];
    const uint8_t *data = NULL;
    uint32_t bytes = 0;
    bool zero = false;
    if (mon_dump_memory_page(mem, 'T', page, &data, &bytes, &zero) != 1 || bytes != NBPG)
    {
        return NULL;
    }
    return zero ? zeros : data;
}

/* From the dump alone, as a reader does it: every index page the segment table entries of MAP
 * name is there, and the second level's too. */
static void index_pages(void)
{
    Nd500RunResult res;
    MonDump *d = NULL;
    MonDumpResult out;
    MonDumpFile file;
    MonDumpBlock map;
    MonDumpBlock mem;
    char why[200];
    size_t n = 0;
    int pages = 0;
    int missing = 0;
    (void)run("BIG", 1000, NULL, 0, &res, &d, PLAIN);
    check(d && mon_dump_begin(d, &g_session, &out) == 0 && mon_dump_assemble(d, &out) == 0,
          "a dump of BIG");
    const uint8_t *p = mon_dump_bytes(d, &n);
    const int found = mon_dump_file_open(&file, p, n, why, sizeof why) == 0 &&
                      mon_dump_file_find(&file, "MAP ", &map, why, sizeof why) == 1 &&
                      mon_dump_file_find(&file, "MEM ", &mem, why, sizeof why) == 1;
    check(found, "its MAP and MEM blocks");
    for (uint32_t at = 0; found && at + 8u <= map.length; at += 8u)
    {
        const uint32_t v = get32(&map.data[at + 4u]);
        const uint32_t mode = v >> 30;
        if (map.data[at] != 'S' || (mode != PS_ASI && mode != PS_ADI))
        {
            continue;
        }
        const uint8_t *first = index_page(&mem, v & 0x3FFFFFFFu);
        pages++;
        missing += first == NULL;
        for (uint32_t i = 0; first && mode == PS_ADI && i < NBPG / 4u; i++)
        {
            /* the page is the low 30 bits, 0 is no page (nd500_mmu_read_pte) */
            const uint32_t l1 = get32(&first[i * 4u]) & 0x3FFFFFFFu;
            if (l1 != 0)
            {
                pages++;
                missing += index_page(&mem, l1) == NULL;
            }
        }
    }
    printf("  %d index pages, %d not in the dump\n", pages, missing);
    check(pages > 0 && missing == 0, "the index pages are in the dump");
    mon_dump_end(d, &out);
    mon_dump_free(d);
}

static void any_state(const char *what, Extra extra, const char *line)
{
    Nd500RunResult res;
    MonDump *d = NULL;
    MonDumpResult out;
    size_t n = 0;
    (void)run("FAULT", 1000, NULL, 0, &res, &d, extra);
    check(d && mon_dump_begin(d, &g_session, &out) == 0 && mon_dump_assemble(d, &out) == 0, what);
    const uint8_t *p = mon_dump_bytes(d, &n);
    size_t text = 0;
    while (text < n && p[text] != 0xFF && text < sizeof g_text - 1)
    {
        g_text[text] = (char)p[text];
        text++;
    }
    g_text[text] = '\0';
    check(has(g_text, line), "and the report says so");
    mon_dump_end(d, &out);
    mon_dump_free(d);
}

int main(int argc, char **argv)
{
    char dir[] = "/tmp/nd500-run-dump-XXXXXX";
    /* --make-domains DIR: only write the programs into DIR (DESCRIPTION-FILE.DESC, :PSEG, :DSEG)
     * for the shell test shell_dump_log.cmake, and end. */
    if (argc == 3 && strcmp(argv[1], "--make-domains") == 0)
    {
        make_domains(argv[2], g_descp, sizeof g_descp);
        return 0;
    }
    char cmd[200];
    static const char users[] =
        "{\"users\": [{\"name\": \"RONNY\", \"directory_index\": 0, \"user_index\": 1}]}";
    Nd500RunResult res;
    volatile int stop = 0;
    if (!mkdtemp(dir))
    {
        return 1;
    }
    (void)snprintf(g_user_dir, sizeof g_user_dir, "%s/RONNY", dir);
    (void)mkdir(g_user_dir, 0755);
    (void)snprintf(g_dump_dir, sizeof g_dump_dir, "%s-DUMPS/RONNY", dir);
    write_file(dir, "USERS.JSON", users, sizeof users - 1);
    make_domains(dir, g_descp, sizeof g_descp);
    mon_init();
    mon_config_set_sintran_root(dir);
    mon_session_init(&g_session);
    (void)snprintf(g_session.user, sizeof g_session.user, "RONNY");
    mon_session_init(&g_other);
    nd500_run_machine_start(&g_machine, &g_cpu, NULL, 0);

    yes_row("FAULT", 1000, NULL, ND500_RUN_FAULT, "[STOP] protection violation");
    const char *t = report("FAULT-001.DUMP");
    check(has(t, "Program        FAULT\r\n") && has(t, "Parameters     ONE,TWO\r\n") &&
              has(t, "User           RONNY") && has(t, "program address 1 0B") &&
              has(t, "MEM holds ") && has(t, "P=1000000000B"),
          "program, parameters, user, place, registers, memory");
    char dump_path[300];
    (void)snprintf(dump_path, sizeof dump_path, "%s/FAULT-001.DUMP", g_dump_dir);
    struct stat st;
    check(stat(dump_path, &st) == 0 && (st.st_mode & 0777) == 0600 && st.st_size < 1000000,
          "readable by its user only, and small");
    yes_row("UNKNOWN", 1000, NULL, ND500_RUN_MON_STOP, "145B");
    yes_row("LOOP", 20000, NULL, ND500_RUN_STEP_LIMIT, "the instruction limit was reached");
    stop = ND500_RUN_STOP_DUMP;
    yes_row("LOOP", 0, &stop, ND500_RUN_ABORTED, "ended from outside the program");
    stop = 1;
    no_row("LOOP", &stop, ND500_RUN_ABORTED);
    stop = 0;
    no_row("LEAVE", NULL, ND500_RUN_ENDED);
    no_row("READ", NULL, ND500_RUN_INPUT_ENDED);
    no_row("ERROR", NULL, ND500_RUN_ENDED);

    g_steps_entered = 0;
    (void)run("LEAVE", 1000, NULL, 1, &res, NULL, PLAIN);
    const int plain = g_steps_entered;
    g_steps_entered = 0;
    (void)run("FAULT", 1000, NULL, 1, &res, NULL, PLAIN);
    check(res.dump.name[0] && g_steps_entered == plain + 3,
          "begin, the piece and the end are steps of their own (mon_enter)");
    const int one_piece = g_steps_entered;
    const uint32_t others = g_other.call_count;
    g_steps_entered = 0;
    (void)run("BIG", 1000, NULL, 1, &res, NULL, PLAIN);
    check(res.dump.name[0] && g_steps_entered >= one_piece + 2 &&
              g_other.call_count == others + (uint32_t)g_steps_entered && g_served_other == 0,
          "half a megabyte: several pieces, another session's call before each");

    /* what the program wrote is the same with a dump and without one */
    g_out_n = 0;
    g_out[0] = '\0';
    (void)run("FAULT", 1000, NULL, 0, &res, NULL, PLAIN);
    check(g_out_n == 0, "the dump writes nothing on the terminal");
    char with[sizeof res.text];
    (void)snprintf(with, sizeof with, "%s", res.text);
    (void)snprintf(g_session.user, sizeof g_session.user, "NOBODY");
    const int before = dumps();
    Nd500RunEnd end = run("FAULT", 1000, NULL, 0, &res, NULL, PLAIN);
    check(end == ND500_RUN_FAULT && strcmp(with, res.text) == 0 && !res.dump.name[0] &&
              has(res.dump.why, "NOBODY") && dumps() == before,
          "a user that does not exist: no dump, the reason, the same end and text");
    (void)snprintf(g_session.user, sizeof g_session.user, "RONNY");

    index_pages();
    any_state("B and the registers outside memory", BAD_B, "cannot be read");
    any_state("a chain of frames that comes back", CHAIN_LOOPS, "the chain comes back to B=1000000400B");
    any_state("page tables that are bad", BAD_TABLES, "there is no memory at that program address");

    nd500_run_machine_stop(&g_machine, &g_cpu);
    (void)snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s-DUMPS'", dir, dir);
    if (system(cmd) != 0)
    {
        fprintf(stderr, "could not remove %s\n", dir);
    }
    printf("%s\n", failures ? "FAILURES" : "all passed");
    return failures ? 1 : 0;
}
