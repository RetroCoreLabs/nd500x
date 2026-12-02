/*
 * speed_run.c - one program through nd500_run; prints its instructions and the user time of the
 * run. Used by tools/speed-compare.sh, not a ctest.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Usage: speed_run loop
 *        speed_run <sintran root> <user> <path of the :DOM> <what is typed, \r for RETURN>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nd500_run.h"
#include "../src/ndlib/ndlib.h"
#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_file_table.h>

static Nd500Machine g_machine;
static Nd500Cpu g_cpu;

static const char *g_typed = "";
static int con_read(void *c)
{
    (void)c;
    return *g_typed ? (unsigned char)*g_typed++ : -1;
}
static bool con_available(void *c)
{
    (void)c;
    return *g_typed != '\0';
}
static int con_wait(void *c)
{
    (void)c;
    return *g_typed != '\0';
}
static void con_write(void *c, int ch)
{
    (void)c;
    if (getenv("SPEED_SHOW"))
    {
        fputc(ch & 0x7F, stderr);
    }
}
static ConsoleIO g_console = {.read_char = con_read,
                              .write_char = con_write,
                              .char_available = con_available,
                              .wait_for_input = con_wait,
                              .wait_for_new_input = con_wait};

/* w1 := 0; L: w1 + 1; compare w1 with 2,000,000; go L if less; MON 0B (code of
 * test_fault_loop.c's JUMPS with a larger limit). */
static const uint8_t loop_code[] = {0x0D, 0x00, 0x55, 0x01, 0x35, 0xCF, 0x00, 0x1E, 0x84, 0x80,
                                    0xCA, 0xF8, 0xC3, 0xF8, 0x00, 0x00, 0x00, 0x00};

static uint8_t desc[0x5000];
static void put32(uint32_t at, uint32_t v)
{
    for (uint32_t i = 0; i < 4; i++)
    {
        desc[at + i] = (uint8_t)(v >> (24u - 8u * i));
    }
}

static void write_file(const char *dir, const char *name, const void *p, size_t n)
{
    char path[400];
    (void)snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n)
    {
        perror(path);
        exit(1);
    }
    (void)fclose(f);
}

static void make_loop(const char *dir)
{
    static const uint8_t data[8] = {0};
    const uint32_t at = 0x4000u, pos = 256u;
    memcpy(&desc[at + 4], "LOOP'", 5);
    put32(at + 56, 0xD804u);
    put32(at + 84, (1u << 11) | (1u << 6));
    put32(at + 92, sizeof loop_code - 1u);
    put32(at + 100, sizeof data - 1u);
    put32(pos, at);
    memcpy(&desc[pos + 4], "LOOP'", 5);
    put32(pos + 28, 1u << 30);
    put32(pos + 30, 0x08000000u);
    put32(pos + 48, 2);
    put32(pos + 52, 2);
    write_file(dir, "DESCRIPTION-FILE.DESC", desc, sizeof desc);
    write_file(dir, "LOOP.PSEG", loop_code, sizeof loop_code);
    write_file(dir, "LOOP.DSEG", data, sizeof data);
}

static void unescape(char *s)
{
    char *o = s;
    for (; *s; s++)
    {
        if (s[0] == '\\' && s[1] == 'r')
        {
            *o++ = '\r';
            s++;
        }
        else
        {
            *o++ = *s;
        }
    }
    *o = '\0';
}

static double user_seconds(void)
{
    struct rusage u;
    (void)getrusage(RUSAGE_SELF, &u);
    return (double)u.ru_utime.tv_sec + (double)u.ru_utime.tv_usec / 1e6;
}

int main(int argc, char **argv)
{
    char root[] = "/tmp/nd500x-speed-XXXXXX", dir[300], descp[400], why[400];
    const int loop = argc == 2 && strcmp(argv[1], "loop") == 0;
    if (!loop && argc != 5)
    {
        fprintf(stderr, "usage: speed_run loop | speed_run <root> <user> <:DOM> <typed>\n");
        return 2;
    }
    if (!mkdtemp(root) || chdir(root) != 0)
    {
        perror(root);
        return 1;
    }
    mon_config_set_sintran_root(loop ? root : argv[1]);
    if (!loop)
    {
        mon_config_set_current_user(argv[2]);
        unescape(argv[4]);
        g_typed = argv[4];
    }
    mon_init();
    Nd500RunRequest req;
    Nd500RunResult res;
    MonDomainInfo info;
    memset(&req, 0, sizeof req);
    memset(&res, 0, sizeof res);
    nd500_run_machine_start(&g_machine, &g_cpu, NULL, 0);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "";
    req.console = &g_console;
    req.domain = &info;
    int staged;
    if (loop)
    {
        (void)snprintf(dir, sizeof dir, "%s/U", root);
        (void)mkdir(dir, 0700);
        make_loop(dir);
        (void)snprintf(descp, sizeof descp, "%s/DESCRIPTION-FILE.DESC", dir);
        staged = ndlib_load_old_domain(descp, "LOOP", why, sizeof why) == 0;
        nd500_run_domain_info("U", "LOOP", 1, &info);
    }
    else
    {
        staged = nd500_run_stage_dom(argv[3], &info, why, sizeof why) == 1;
    }
    Nd500Placed placed;
    int failed = 1;
    if (!staged)
    {
        fprintf(stderr, "%s\n", why);
    }
    else if (nd500_run_place(&req, &placed) != 0)
    {
        fprintf(stderr, "could not place the program\n");
    }
    else
    {
        const double before = user_seconds();
        const Nd500RunEnd end = nd500_run_execute(&req, &res);
        const double after = user_seconds();
        nd500_run_release(&req, &placed);
        printf("%llu %.6f\n", (unsigned long long)res.steps, after - before);
        failed = end != ND500_RUN_ENDED;
        if (failed)
        {
            fprintf(stderr, "end %d: %s\n", (int)end, res.text);
        }
    }
    nd500_run_machine_stop(&g_machine, &g_cpu);
    char cmd[400];
    (void)snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (chdir("/") != 0 || system(cmd) != 0)
    {
        fprintf(stderr, "could not remove %s\n", root);
    }
    return failed;
}
