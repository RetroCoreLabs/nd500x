/*
 * test_dap_dump.c - a debugger on the dump of an ended program (nd500_dump_load.h): what it is
 * told is what it is told of the same program where it stopped.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Usage: test_dap_dump            the tests
 *        test_dap_dump make FILE  a dump, for dump_dap.py
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <dap_server.h>
#include <dap_server_cmds.h>

#include "../src/cpu/nd500_mmu.h"
#include "../src/debugger/debugger.h"
#include "../src/machine/breakpoints.h"
#include "../src/machine/machine_protos.h"
#include "../src/ndlib/ndlib.h"
#include "nd500_dump.h"
#include "nd500_dump_load.h"
#include "nd500_run.h"
#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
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

/* ---- The program: call 0x10000000,$0, a segment it has not got ---------------------------- */

static const uint8_t code[] = {0xC3, 0x10, 0, 0, 0, 0};
#define DATA_BYTES 0x4000u
#define NO_PAGE_AT 0x30000000u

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

static int write_file(const char *path, const void *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    const int ok = f && fwrite(p, 1, n, f) == n;
    if (f)
    {
        (void)fclose(f);
    }
    return ok;
}

static char g_root[] = "/tmp/nd500x-dapdump-XXXXXX";
static char g_descp[400];
static char g_file[400];

static void make_domain(void)
{
    static uint8_t data[DATA_BYTES];
    char path[400];
    for (uint32_t i = 0; i < sizeof data; i++)
    {
        data[i] = (uint8_t)(i ^ (i >> 8));
    }
    /* two frames: B=100 called by B=200 at 08000003, that by nobody */
    static const uint8_t frame1[] = {8, 0, 2, 0, 8, 0, 0, 3};
    static const uint8_t frame2[] = {0, 0, 0, 0, 0, 0, 0, 0};
    memcpy(&data[0x100], frame1, sizeof frame1);
    memcpy(&data[0x200], frame2, sizeof frame2);
    (void)snprintf(path, sizeof path, "%s/U/FAULT.PSEG", g_root);
    (void)write_file(path, code, sizeof code);
    (void)snprintf(path, sizeof path, "%s/U/FAULT.DSEG", g_root);
    (void)write_file(path, data, sizeof data);
    name_at(0x4004, "FAULT");
    put16(0x4000 + 58, 0xD804);
    put16(0x4000 + 86, (uint16_t)((1 << 11) | (1 << 6)));
    put32(0x4000 + 92, sizeof code - 1u);
    put32(0x4000 + 100, sizeof data - 1u);
    put32(256 + 0, 0x4000);
    name_at(256 + 4, "FAULT");
    put16(256 + 28, 1u << 14);
    put32(256 + 30, 0x08000000u);
    put32(256 + 48, 0x02);
    put32(256 + 52, 0x02);
    (void)snprintf(g_descp, sizeof g_descp, "%s/U/DESCRIPTION-FILE.DESC", g_root);
    (void)write_file(g_descp, desc, sizeof desc);
}

/* ---- What a client is told ----------------------------------------------------------------- */

static DAPServer *g_srv;
static int request(DAPCommandType command)
{
    g_srv->current_command.type = command;
    return g_srv->command_callbacks[command](g_srv);
}

static void attach_as(int number)
{
    g_srv->debugger_state.program_context = number;
    check(request(DAP_CMD_ATTACH) == 0, "attach");
}

typedef struct Told
{
    char registers[8000];
    char stack[2000];
    char code[2000];
    char memory[2000];
} Told;

static void add(char *to, size_t size, const char *a, const char *b)
{
    const size_t at = strlen(to);
    (void)snprintf(to + at, size - at, "%s=%s;", a ? a : "", b ? b : "");
}

static void read_at(Told *t, uint32_t address, int count, DAPDataBreakpointAddressSpace space)
{
    ReadMemoryCommandContext *c = &g_srv->current_command.context.read_memory;
    char n[64];
    memset(c, 0, sizeof *c);
    c->memory_reference = address;
    c->count = count;
    c->address_space = space;
    (void)request(DAP_CMD_READ_MEMORY);
    (void)snprintf(n, sizeof n, "%08X -%u", (unsigned)address, (unsigned)c->unreadable_bytes);
    add(t->memory, sizeof t->memory, n, c->base64_data);
    free((void *)c->base64_data);
}

static void ask(Told *t)
{
    /* every register scope of the adapter (core to trap control, the flags, the MMU) */
    static const int scopes[] = {1001, 1002, 1003, 1004, 1005, 1006, 1100, 1200};
    memset(t, 0, sizeof *t);
    for (size_t i = 0; i < sizeof scopes / sizeof scopes[0]; i++)
    {
        VariablesCommandContext *v = &g_srv->current_command.context.variables;
        memset(v, 0, sizeof *v);
        v->variables_reference = scopes[i];
        (void)request(DAP_CMD_VARIABLES);
        for (int k = 0; k < v->variable_count; k++)
        {
            add(t->registers, sizeof t->registers, v->variable_array[k].name, v->variable_array[k].value);
            free((void *)v->variable_array[k].name);
            free((void *)v->variable_array[k].value);
            free((void *)v->variable_array[k].type);
        }
        free(v->variable_array);
    }
    StackTraceCommandContext *s = &g_srv->current_command.context.stack_trace;
    memset(s, 0, sizeof *s);
    (void)request(DAP_CMD_STACK_TRACE);
    for (int k = 0; k < s->frame_count; k++)
    {
        add(t->stack, sizeof t->stack, "frame", s->frames[k].name);
        free((void *)s->frames[k].name);
        free((void *)s->frames[k].source_path);
        free((void *)s->frames[k].source_name);
    }
    free(s->frames);
    DisassembleCommandContext *d = &g_srv->current_command.context.disassemble;
    memset(d, 0, sizeof *d);
    d->memory_reference = 0x08000000u;
    d->instruction_count = 3;
    (void)request(DAP_CMD_DISASSEMBLE);
    for (int k = 0; k < d->actual_instruction_count; k++)
    {
        add(t->code, sizeof t->code, d->instructions[k].address, d->instructions[k].instruction);
        free((void *)d->instructions[k].address);
        free((void *)d->instructions[k].instruction);
    }
    free(d->instructions);
    read_at(t, 0x08000100u, 32, DAP_DATA_BP_ADDR_VIRTUAL);
    read_at(t, 0x08000000u, 6, DAP_DATA_BP_ADDR_ISPACE);
    read_at(t, 0x080007F8u, 16, DAP_DATA_BP_ADDR_VIRTUAL);
    read_at(t, NO_PAGE_AT, 4, DAP_DATA_BP_ADDR_VIRTUAL);
}

static void same(const char *live, const char *dump, const char *what)
{
    check(live[0] && strcmp(live, dump) == 0, what);
    if (strcmp(live, dump) != 0)
    {
        printf("  where it stopped: %s\n  the dump:         %s\n", live, dump);
    }
}

/* ---- The dump ------------------------------------------------------------------------------ */

static Nd500Machine g_machine;
static Nd500Cpu g_cpu;
static MonSession g_session;

/* Runs FAULT to its fault and writes the dump of it to g_file; live: what a debugger on it is told. */
static int fault_and_dump(Told *live)
{
    char why[400];
    Nd500RunRequest req;
    Nd500RunResult res;
    MonDomainInfo info;
    Nd500Placed placed;
    if (ndlib_load_old_domain(g_descp, "FAULT", why, sizeof why) != 0)
    {
        printf("  %s\n", why);
        return 0;
    }
    nd500_run_domain_info("U", "FAULT", 1, &info);
    memset(&req, 0, sizeof req);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "";
    req.domain = &info;
    req.session = &g_session;
    req.program_name = "FAULT";
    if (nd500_run_place(&req, &placed) != 0)
    {
        return 0;
    }
    for (int i = 0; i < 4; i++)
    {
        g_cpu.I[i] = 0x1234567u * (uint32_t)(i + 1);
        g_cpu.A[i] = 0x76543210u + (uint32_t)i;
        g_cpu.E[i] = 0x0F0F0F0Fu + (uint32_t)i;
    }
    g_cpu.B = 0x08000100u;
    g_cpu.R = 0x08000300u;
    g_cpu.L = 0x08000005u;
    check(nd500_run_execute(&req, &res) == ND500_RUN_FAULT, "FAULT faults");
    if (live)
    {
        /* P of the dump is the instruction that failed; the CPU stands after it */
        const uint32_t pc = g_cpu.PC;
        g_cpu.PC = g_machine.stop_addr;
        attach_as(1);
        ask(live);
        g_cpu.PC = pc;
    }
    MonDump *d = mon_dump_new(MON_DUMP_KIND_ND500);
    MonDumpResult out;
    size_t n = 0;
    nd500_dump_cpu(d, &g_cpu, &res);
    const int ok = mon_dump_begin(d, &g_session, &out) == 0 && mon_dump_assemble(d, &out) == 0;
    if (!ok)
    {
        printf("  %s\n", out.why);
    }
    const uint8_t *p = ok ? mon_dump_bytes(d, &n) : NULL;
    const int written = p && write_file(g_file, p, n);
    mon_dump_free(d);
    nd500_run_release(&req, &placed);
    ndlib_close_dom();
    return written;
}

static Nd500Machine g_dump_machine;
static Nd500Cpu g_dump_cpu;

static int load_dump(Nd500LoadedDump *d, char *why, size_t why_max)
{
    nd500_run_machine_start(&g_dump_machine, &g_dump_cpu, NULL, ND500_RUN_MACHINE_MEMORY);
    const int r = nd500_dump_load(g_file, &g_dump_machine, d, why, why_max);
    if (r != 0)
    {
        nd500_run_machine_stop(&g_dump_machine, &g_dump_cpu);
    }
    return r;
}

static void refused_bytes(const char *what, size_t at, const char *change, size_t n, size_t shorter,
                          const char *want)
{
    static uint8_t b[1u << 20];
    char why[400] = "";
    Nd500LoadedDump d;
    char line[600];
    FILE *f = fopen(g_file, "rb");
    size_t size = f ? fread(b, 1, sizeof b, f) : 0;
    if (f)
    {
        (void)fclose(f);
    }
    char saved[400];
    (void)snprintf(saved, sizeof saved, "%s", g_file);
    (void)snprintf(g_file, sizeof g_file, "%s/CHANGED.DUMP", g_root);
    memcpy(&b[at], change, n);
    (void)write_file(g_file, b, size - shorter);
    const int r = load_dump(&d, why, sizeof why);
    (void)snprintf(line, sizeof line, "%s is refused: %s", what, why);
    check(r != 0 && strstr(why, want) != NULL, line);
    if (r == 0)
    {
        nd500_dump_unload(&d);
        nd500_run_machine_stop(&g_dump_machine, &g_dump_cpu);
    }
    (void)snprintf(g_file, sizeof g_file, "%s", saved);
}

/* Where the version of the MAP block stands in the file. */
static size_t version_of_map(void)
{
    static uint8_t b[1u << 20];
    FILE *f = fopen(g_file, "rb");
    const size_t n = f ? fread(b, 1, sizeof b, f) : 0;
    if (f)
    {
        (void)fclose(f);
    }
    size_t at = 0;
    for (size_t i = 0; i + 6u < n; i++)
    {
        if (memcmp(&b[i], "MAP \0\2", 6) == 0)
        {
            at = i + 4u;
        }
    }
    return at;
}

static void tests(void)
{
    static Told live, dump;
    static Nd500LoadedDump d;
    char why[400] = "";
    check(nd500_dap_add_machine(&g_machine, 1, "FAULT") == 0, "the live program");
    check(fault_and_dump(&live), "the dump is written");
    nd500_dap_remove_machine(&g_machine, 1);
    check(load_dump(&d, why, sizeof why) == 0, "it is read into a fresh machine");
    if (why[0])
    {
        printf("  %s\n", why);
        return;
    }
    check(strcmp(d.program, "FAULT") == 0 && strstr(d.text, "protection violation") != NULL &&
              g_dump_machine.mmu_enabled && nd500_mmu_is_data_enabled(&g_dump_cpu) &&
              nd500_mmu_is_program_enabled(&g_dump_cpu),
          "its name, its stop, the MMU on as it was");
    if (strstr(d.text, "protection violation") == NULL)
    {
        printf("  %s\n", d.text);
    }
    check(nd500_dap_add_dump(&g_dump_machine, 2, d.program, d.text, nd500_dump_has_page, &d) == 0,
          "the dump is known");
    attach_as(2);
    ask(&dump);
    same(live.registers, dump.registers, "the registers are those of the stop");
    same(live.stack, dump.stack, "the stack is");
    same(live.code, dump.code, "the disassembly is");
    same(live.memory, dump.memory, "the memory is, and what has no page has none");

    /* A page the tables name and the dump does not hold is not shown as zeros. */
    const uint32_t page = nd500_mmu_peek_space(&g_dump_cpu, 0x08000100u, (uint8_t)g_dump_cpu.CED, 0) >> 11;
    d.here[page / 8u] &= (uint8_t)~(1u << (page % 8u));
    Told t;
    memset(&t, 0, sizeof t);
    read_at(&t, 0x08000100u, 4, DAP_DATA_BP_ADDR_VIRTUAL);
    read_at(&t, page << 11, 4, DAP_DATA_BP_ADDR_PHYSICAL);
    check(strstr(t.memory, "08000100 -4=") != NULL && strstr(strchr(t.memory, ';') + 1, " -4=") != NULL,
          "a page that is not in the dump cannot be read");
    nd500_dap_remove_machine(&g_dump_machine, 0);
    nd500_dump_unload(&d);
    nd500_run_machine_stop(&g_dump_machine, &g_dump_cpu);

    refused_bytes("a dump of an ND-100 program", 9, "100", 3, 0, "kind 100");
    refused_bytes("a dump that is cut off", 0, "", 0, 40, "cut off");
    refused_bytes("a file that is no dump", 0, "X", 1, 0, "");
    refused_bytes("a dump whose MAP block is the older form", version_of_map(), "\0\1", 2, 0, "version 1");
}

int main(int argc, char **argv)
{
    char path[400];
    if (!mkdtemp(g_root))
    {
        perror(g_root);
        return 1;
    }
    (void)snprintf(path, sizeof path, "%s/U", g_root);
    (void)mkdir(path, 0755);
    (void)snprintf(path, sizeof path, "%s/USERS.JSON", g_root);
    static const char users[] =
        "{\"users\": [{\"name\": \"U\", \"directory_index\": 0, \"user_index\": 1}]}";
    (void)write_file(path, users, sizeof users - 1u);
    (void)snprintf(g_file, sizeof g_file, "%s/FAULT.DUMP", g_root);
    make_domain();
    mon_init();
    mon_config_set_sintran_root(g_root);
    mon_session_init(&g_session);
    (void)snprintf(g_session.user, sizeof g_session.user, "U");
    nd500_run_machine_start(&g_machine, &g_cpu, NULL, 0);

    DAPServerConfig config;
    memset(&config, 0, sizeof config);
    config.transport.type = DAP_TRANSPORT_TCP;
    config.transport.config.tcp.host = "localhost";
    g_srv = dap_server_create(&config);
    if (!g_srv || nd500_dap_bind(NULL, g_srv) != 0)
    {
        return 1;
    }
    if (argc == 3 && strcmp(argv[1], "make") == 0)
    {
        (void)snprintf(g_file, sizeof g_file, "%s", argv[2]);
        check(fault_and_dump(NULL), "the dump is written");
    }
    else
    {
        tests();
    }
    dap_server_free(g_srv);
    nd500_run_machine_stop(&g_machine, &g_cpu);
    /* the root and the dump folder beside it (ndmonlib docs/dump-files.md) */
    (void)snprintf(path, sizeof path, "rm -rf '%s' '%s-DUMPS'", g_root, g_root);
    if (system(path) != 0)
    {
        fprintf(stderr, "could not remove %s\n", g_root);
    }
    printf("%s\n", failures ? "FAILURES PRESENT" : "All dump debugger tests passed");
    return failures ? 1 : 0;
}
