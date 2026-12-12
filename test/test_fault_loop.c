/*
 * test_fault_loop.c - a program that faults without end is ended (Nd500FaultLoop, cpu_protos.h),
 * and the programs that must not be ended are not.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * The programs are old-format domains (DESCRIPTION-FILE:DESC, :PSEG, :DSEG) with a trap handler
 * for the protect violation (44B), as in test_run_stops.c. Their code is nd500-as output of the
 * source in the comment above each. call 0x10000000,$0 and call 0x18000000,$0 call into segments
 * the domain has not got: a protect violation each time. In a handler b.20 is the address of the
 * trapping instruction and b.24 the one RETT goes to.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>

#include "nd500_run.h"
#include "nd500_mon_glue.h"
#include "../src/cpu/cpu_protos.h"      /* nd500_trap_trace_close */
#include "../src/cpu/nd500_settings.h"  /* trap_trace_path */
#include "../src/ndlib/ndlib.h"
#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_file_table.h>
#include <ndmon/mon_terminal_input.h>

static int failures = 0;
static void check(int ok, const char* what) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static const uint8_t code_alt[] = {
    0xC3, 0x10, 0x00, 0x00, 0x00, 0x00, 0xC3, 0x18, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t code_alt_h[] = {
    0xBC, 0xCE, 0x02, 0x00, 0xCE, 0x04, 0x00, 0x0C, 0xCF, 0x10, 0x00, 0x00,
    0x06, 0x60, 0x45, 0x20, 0x46, 0x83 };
static const uint8_t code_returns[] = {
    0x0E, 0x00, 0xC3, 0x10, 0x00, 0x00, 0x00, 0x00, 0xC3, 0x18, 0x00, 0x00,
    0x00, 0x00, 0x56, 0x01, 0x36, 0xCF, 0x00, 0x00, 0xC3, 0x50, 0xCA, 0xEC,
    0xC3, 0xF8, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t code_returns_h[] = {
    0xBC, 0xCE, 0x02, 0x00, 0xCE, 0x04, 0x00, 0x0C, 0x45, 0x54, 0x06, 0x20,
    0x46, 0x83 };
static const uint8_t code_jumps[] = {
    0x0E, 0x00, 0x0D, 0x00, 0x55, 0x01, 0x35, 0xCE, 0x0F, 0xA0, 0xCA, 0xFA,
    0xC3, 0x10, 0x00, 0x00, 0x00, 0x00, 0x56, 0x01, 0x36, 0x1E, 0xCA, 0xEC,
    0xC3, 0xF8, 0x00, 0x00, 0x00, 0x00, 0xBC, 0xCE, 0x02, 0x00, 0xCE, 0x04,
    0x00, 0xC0, 0xED, 0x00 };
static const uint8_t code_inbt_h[] = {
    0xBC, 0xCE, 0x02, 0x00, 0xCE, 0x04, 0x00, 0x0C, 0x01, 0x20, 0xC2, 0x01,
    0x2C, 0xC3, 0xF8, 0x00, 0x00, 0x01, 0x02, 0xC2, 0x01, 0x2C, 0xC2, 0x01,
    0x30, 0x0C, 0xCF, 0x10, 0x00, 0x00, 0x06, 0x60, 0x45, 0x20, 0x46, 0x83 };
static const uint8_t code_outbt_h[] = {
    0xBC, 0xCE, 0x02, 0x00, 0xCE, 0x04, 0x00, 0x0C, 0x01, 0x20, 0xC2, 0x01,
    0x2C, 0x0C, 0xCD, 0x41, 0x20, 0xC2, 0x01, 0x30, 0xC3, 0xF8, 0x00, 0x00,
    0x02, 0x02, 0xC2, 0x01, 0x2C, 0xC2, 0x01, 0x30, 0x0C, 0xCF, 0x10, 0x00,
    0x00, 0x06, 0x60, 0x45, 0x20, 0x46, 0x83, 0x00 };
static const uint8_t code_same_h[] = {
    0xBC, 0xCE, 0x02, 0x00, 0xCE, 0x04, 0x00, 0x83 };

/* name, program, handler (NULL: it is inside the program, at handler_at) */
typedef struct Prog {
    const char*    name;
    const uint8_t* code;
    size_t         size;
    const uint8_t* handler;
    size_t         handler_size;
    uint32_t       handler_at;
} Prog;
#define P(n, c, h) { n, code_##c, sizeof code_##c, code_##h, sizeof code_##h, 0x100u }
static const Prog progs[] = {
    P("ALTERNATE", alt, alt_h),       /* the handler returns to the other call */
    P("SAME", alt, same_h),           /* the handler returns to the same call */
    P("RETURNS", returns, returns_h), /* two faults a turn, 50,000 turns, then MON 0B */
    { "JUMPS", code_jumps, sizeof code_jumps, NULL, 0, 0x1Eu }, /* leaves its handler by a jump */
    P("READS", alt, inbt_h),          /* as ALTERNATE, and reads a byte from the terminal */
    P("WRITES", alt, outbt_h),        /* as ALTERNATE, and writes a byte to the terminal */
};
#define NPROGS (sizeof progs / sizeof progs[0])

#define THA_AT 0x100u   /* in the data segment: the handler table; ENTT's frame is at THA + 256 */
#define PV     36u
#define DESC_ENABLEINT 34u  /* nd500_desc.h: DESC_DOMAIN_ENABLEINT_OFFSET, DESC_DOMAIN_THA_OFFSET */
#define DESC_THA       38u

static uint8_t desc[0x5000];
static void put16(uint8_t* b, uint32_t at, uint16_t v) { b[at] = (uint8_t)(v >> 8); b[at + 1] = (uint8_t)v; }
static void put32(uint8_t* b, uint32_t at, uint32_t v) { put16(b, at, (uint16_t)(v >> 16)); put16(b, at + 2, (uint16_t)v); }
static void name_at(uint32_t at, const char* n) { memcpy(&desc[at], n, strlen(n)); desc[at + strlen(n)] = '\''; }

static void write_file(const char* dir, const char* n, const char* type, const uint8_t* bytes, size_t size) {
    char p[700];
    snprintf(p, sizeof p, "%s/%s.%s", dir, n, type);
    FILE* f = fopen(p, "wb");
    if (!f) { perror(p); exit(1); }
    fwrite(bytes, 1, size, f);
    fclose(f);
}

static void make_domains(const char* dir, char* descp, size_t n) {
    for (uint32_t i = 0; i < NPROGS; i++) {
        uint8_t code[0x200] = { 0 }, data[0x1000] = { 0 };
        memcpy(code, progs[i].code, progs[i].size);
        if (progs[i].handler) memcpy(&code[progs[i].handler_at], progs[i].handler, progs[i].handler_size);
        put32(data, THA_AT + 4u * PV, 0x08000000u + progs[i].handler_at);
        write_file(dir, progs[i].name, "PSEG", code, sizeof code);
        write_file(dir, progs[i].name, "DSEG", data, sizeof data);
        const uint32_t at = 0x4000u + 0xC0u * i;
        name_at(at + 4, progs[i].name);
        put16(desc, at + 58, 0xD804);
        put16(desc, at + 86, (uint16_t)((1 << 11) | (1 << 6)));
        put32(desc, at + 92, sizeof code - 1u);
        put32(desc, at + 100, sizeof data - 1u);
        const uint32_t pos = 56u * i + 256u;
        put32(desc, pos + 0, at);
        name_at(pos + 4, progs[i].name);
        put16(desc, pos + 28, 1u << 14);
        put32(desc, pos + 30, 0x08000000u);
        put32(desc, pos + DESC_THA, 0x08000000u + THA_AT);
        put32(desc, pos + DESC_ENABLEINT, 1u << (PV - 9u));   /* OTE: bit 27 is 44B */
        put32(desc, pos + 48, 0x02);
        put32(desc, pos + 52, 0x02);
    }
    snprintf(descp, n, "%s/DESCRIPTION-FILE.DESC", dir);
    write_file(dir, "DESCRIPTION-FILE", "DESC", desc, sizeof desc);
}

static Nd500Machine g_machine;
static Nd500Cpu     g_cpu;
static int          g_debugger_stops;

/* A terminal that has g_left bytes to give, and then none. */
static int g_left, g_written;
static int  con_read(void* ctx) { (void)ctx; return g_left > 0 ? (g_left--, 65) : -1; }
static bool con_available(void* ctx) { (void)ctx; return g_left > 0; }
static void con_write(void* ctx, int ch) { (void)ctx; (void)ch; g_written++; }
static ConsoleIO g_console = { .read_char = con_read, .write_char = con_write, .char_available = con_available };

/* A debugger that goes on once, then says stop. */
static int debugger(void* host) {
    (void)host;
    g_machine.run_flag = 1;
    g_machine.stop_reason = g_debugger_stops ? STOP_FAULTS_WITHOUT_END : STOP_NONE;
    return ++g_debugger_stops == 1;
}

static Nd500RunEnd run_one(const char* descp, const char* name, int limit, int with_debugger, Nd500RunResult* res) {
    char why[400];
    if (ndlib_load_old_domain(descp, name, why, sizeof why) != 0) {
        printf("  could not stage %s: %s\n", name, why);
        return ND500_RUN_PLACE_FAILED;
    }
    MonDomainInfo info;
    nd500_run_domain_info("U", name, 1, &info);
    Nd500RunRequest req;
    memset(&req, 0, sizeof req);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "";
    req.domain = &info;
    req.console = &g_console;
    req.max_steps = 2000000;
    req.fault_limit = limit;
    if (with_debugger) req.debugger_stop = debugger;
    Nd500Placed placed;
    Nd500RunEnd end = ND500_RUN_PLACE_FAILED;
    memset(res, 0, sizeof *res);
    if (nd500_run_place(&req, &placed) == 0) {
        end = nd500_run_execute(&req, res);
        nd500_run_release(&req, &placed);
    }
    ndlib_close_dom();
    printf("  %s: end %d, %llu instructions, text \"%s\"\n", name, (int)end,
           (unsigned long long)res->steps, res->text);
    return end;
}

int main(void) {
    char root[] = "/tmp/nd500x-faultloop-XXXXXX";
    if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }
    char dir[600], descp[700];
    snprintf(dir, sizeof dir, "%s/U", root);
    mkdir(dir, 0755);
    make_domains(dir, descp, sizeof descp);
    char cwd[600];
    if (!getcwd(cwd, sizeof cwd) || chdir(root) != 0) { perror("chdir"); return 1; }
    mon_init();
    mon_config_set_sintran_root(root);
    Nd500MonGlue start_glue;
    memset(&start_glue, 0, sizeof start_glue);
    nd500_run_machine_start(&g_machine, &g_cpu, &start_glue, 0);

    Nd500RunResult res;
    Nd500RunEnd end = run_one(descp, "ALTERNATE", 0, 0, &res);
    check(end == ND500_RUN_FAULTS, "two faults that alternate end the program");
    check(strstr(res.text, "faults without end: 1000 traps in a row") != NULL, "... at 1,000 traps, which the text says");
    int lines = 0;
    for (const char* p = res.text; (p = strstr(p, "44B protect violation: at program address 1 ")) != NULL; p++) lines++;
    check(lines == 8, "... and it names the last 8 traps");
    check(strstr(res.text, "program address 1 0B, data address 2 0B") && strstr(res.text, "program address 1 6B, data address 3 0B"),
          "... with their program and data addresses");
    check(res.stop_reason == STOP_FAULTS_WITHOUT_END, "... and the stop reason is its own");

    end = run_one(descp, "SAME", 300, 0, &res);
    check(end == ND500_RUN_FAULTS && strstr(res.text, "300 traps"), "one fault again and again ends it, at another limit (300)");
    end = run_one(descp, "SAME", 301, 0, &res);
    check(end == ND500_RUN_FAULTS && strstr(res.text, "301 traps"), "the program after it starts at 0");

    end = run_one(descp, "SAME", 0, 0, &res);
    check(end == ND500_RUN_FAULT && res.steps < 2000, "at the default limit the older guard (501 identical traps) ends it first");

    end = run_one(descp, "RETURNS", 2, 0, &res);
    check(end == ND500_RUN_FAULTS, "two faults with nothing between them are ended at the limit 2");
    end = run_one(descp, "RETURNS", 3, 0, &res);
    check(end == ND500_RUN_ENDED, "100,000 traps, two in a row and then work, are not ended at the limit 3");
    /* JUMPS leaves its handler by a jump, so no RETT reloads OTE. ND-05.009.4 chapter 6: OTE is
     * cleared at the handler's entry, "forcing propagation to the mother domain of any trap
     * condition occurring during trap handler execution". Its second protect violation is
     * therefore not its own: with no mother here the run ends on that trap, not by the
     * fault-loop guard (which needs 2 traps without progress) and not at MON 0B. Until
     * 2026-12-12 nd500x gave the second trap to the same handler again and the run ended. */
    end = run_one(descp, "JUMPS", 2, 0, &res);
    check(end == ND500_RUN_FAULT && res.stop_reason == STOP_TRAP_PROTECTION_VIOLATION,
          "a program that leaves its handler by a jump has OTE cleared: its next trap ends it");
    end = run_one(descp, "WRITES", 1000, 0, &res);
    check(end == ND500_RUN_FAULTS, "output is not progress");
    check(g_written >= 990, "... the program wrote to the terminal at each trap");

    /* 2,500 bytes of terminal input, one in each handler: no 1,000 traps without progress. */
    g_left = 2500;
    end = run_one(descp, "READS", 1000, 0, &res);
    check(g_left == 0, "terminal input is progress: the program read all 2,500 bytes");

    end = run_one(descp, "ALTERNATE", -1, 0, &res);
    check(end == ND500_RUN_STEP_LIMIT, "off (-1): the instruction limit ends it");
    end = run_one(descp, "ALTERNATE", 0, 1, &res);
    check(g_debugger_stops == 2 && end == ND500_RUN_FAULTS, "a debugger gets the stop, goes on, and gets it again 1,000 traps later");

    /* The trap trace (setting trap_trace_path). SAME calls 1 0B -> 2 0B (segment 2 is not the
     * domain's: a protect violation, trap 36 = 44B); its handler at 1 400B (08000100H) is ENTT
     * (BC CE 02 00 CE 04 00, 7 bytes) and RETT at 08000107H, back to the same call. Limit 3:
     * three traps, then the fault-loop guard ends it. The trace must not change the run. */
    {
        Nd500RunResult plain;
        run_one(descp, "SAME", 3, 0, &plain);
        char tpath[700];
        snprintf(tpath, sizeof tpath, "%s/traps.txt", root);
        nd500_settings()->trap_trace_path = tpath;
        end = run_one(descp, "SAME", 3, 0, &res);
        nd500_settings()->trap_trace_path = NULL;
        nd500_trap_trace_close();
        check(end == ND500_RUN_FAULTS && res.steps == plain.steps,
              "trap trace on: the run ends the same way after the same number of instructions");
        char buf[4096] = { 0 };
        FILE* tf = fopen(tpath, "r");
        size_t got = tf ? fread(buf, 1, sizeof buf - 1, tf) : 0;
        if (tf) fclose(tf);
        int raises = 0, enters = 0, returns = 0;
        for (const char* p = buf; (p = strstr(p, " RAISE n=36 ")) != NULL; p++) raises++;
        for (const char* p = buf; (p = strstr(p, " ENTER n=36 P=08000000 handler=08000100 resume=08000000\n")) != NULL; p++) enters++;
        for (const char* p = buf; (p = strstr(p, " RETURN at=08000107 to=08000000\n")) != NULL; p++) returns++;
        check(got > 0 && raises == 3, "... a RAISE line for each of the 3 protect violations");
        check(strstr(buf, "P=08000000 data=10000000 call") != NULL,
              "... naming the trapping P, the data address and the instruction there");
        /* The third trap is ended by the fault-loop guard in raise_trap, after its RAISE line and
         * before any dispatch: so 2 ENTER and 2 RETURN lines. */
        check(enters == 2, "... an ENTER line with the handler's start and the P RETT goes back to");
        check(returns == 2, "... a RETURN line for the RETT of each handler run");
        if (raises != 3 || enters != 2 || returns != 2) printf("  the trace file:\n%s", buf);
        remove(tpath);
        run_one(descp, "SAME", 3, 0, &res);
        check(access(tpath, F_OK) != 0, "trap trace off: no file is written");
    }

    nd500_run_machine_stop(&g_machine, &g_cpu);
    if (chdir(cwd) != 0) perror("chdir");
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0) fprintf(stderr, "could not remove %s\n", root);
    printf("%s\n", failures ? "FAILURES PRESENT" : "All fault-loop tests passed");
    return failures ? 1 : 0;
}
