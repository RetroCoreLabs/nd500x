/*
 * test_subroutine_returns.c - RET, RETK, IF K RET, RETB, RETBK, RETD and ENTT's L
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * ND-05.009.4 13.13: "If B.PREVB or B.RETA is zero" the instruction returns to the
 * calling domain when there is one, and otherwise a stack underflow occurs. STU is an
 * ignorable trap (Table 10): when it is not enabled the return is done all the same,
 * with P and L from B.RETA and B from B.PREVB. ND-500 002542B to 002557B with 012615B to
 * 012622B; ND-5000 RET_2 004410B to RET_SUR 004430B. RETB and RETBK release the block and
 * then run the same words (002562B, 004366B); RETD tests L alone (002551B, 004416B).
 * STU is replaced by every return (6.5.3.1).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"

#define MEMORY_SIZE  (1u << 20)
#define CODE_ADDR    0x1000u
#define FRAME        0x2000u
#define OLD_FRAME    0x2800u
#define RETURN_TO    0x1800u
#define HANDLERS     0x3000u
#define HEAP         0x4000u
#define HANDLER_ADDR 0x6000u
#define DIT          0x8000u
#define STU_NUMBER   28u
#define K            (1u << 8)
#define STU          (1u << STU_NUMBER)
#define LOG_SIZE     6u

typedef struct
{
    const char *name;
    uint8_t code[2];
    uint32_t code_len;
    bool has_block;
    uint32_t st;       /* status before */
    uint32_t want_k;   /* K after */
} ReturnKind;

static const ReturnKind kinds[] = {
    {"RET", {0x80}, 1, false, K, 0},
    {"RETK", {0x81}, 1, false, 0, K},
    {"IF K RET", {0x9D}, 1, false, K, K},
    {"RETB", {0xFE, 0x1C}, 2, true, K, 0},
    {"RETBK", {0xFE, 0x1D}, 2, true, 0, K},
};

static int passed = 0;
static int failed = 0;

static void check(bool ok, const char *name, const char *what, const Nd500Cpu *cpu)
{
    if (ok)
    {
        passed++;
        return;
    }
    failed++;
    printf("FAIL: %s, %s: P=%X L=%X B=%X ST1=%08X CED=%u CAD=%u\n", name, what, cpu->PC, cpu->L,
           cpu->B, cpu->ST1, cpu->CED, cpu->CAD);
}

static void prepare(Nd500Machine *m, Nd500Cpu *cpu, const uint8_t *code, uint32_t code_len,
                    uint32_t prev_b, uint32_t reta)
{
    memset(m, 0, sizeof(*m));
    nd500_machine_init(m, MEMORY_SIZE);
    nd500_cpu_init(cpu, m);
    nd500_trap_clear();
    for (uint32_t i = 0; i < code_len; i++)
    {
        nd500_bus_write8(m, CODE_ADDR + i, code[i]);
    }
    nd500_bus_write32(m, FRAME, prev_b);
    nd500_bus_write32(m, FRAME + 4u, reta);
    nd500_bus_write32(m, FRAME + 12u, LOG_SIZE);
    nd500_bus_write32(m, HEAP, 10u);  /* MAXL */
    cpu->PC = CODE_ADDR;
    cpu->B = FRAME;
    cpu->TOS = HEAP;
    cpu->L = 0x1234u;
    m->run_flag = 1;
}

static bool block_is_free(Nd500Machine *m)
{
    return nd500_bus_read32(m, HEAP + 12u + (4u * LOG_SIZE)) == FRAME;
}

static void run_kind(const ReturnKind *t)
{
    Nd500Machine m;
    Nd500Cpu cpu;

    /* An ordinary return; an old STU goes away. */
    prepare(&m, &cpu, t->code, t->code_len, OLD_FRAME, RETURN_TO);
    cpu.ST1 = t->st | STU;
    nd500_cpu_step(&cpu);
    check((cpu.PC == RETURN_TO) && (cpu.L == RETURN_TO) && (cpu.B == OLD_FRAME) &&
              (cpu.ST1 == t->want_k) && (block_is_free(&m) == t->has_block),
          t->name, "ordinary return", &cpu);
    nd500_machine_free(&m);

    /* PREVB, RETA or both are zero, STU not enabled: the return is done, STU is set. */
    static const uint32_t zeros[3][2] = {{0, RETURN_TO}, {OLD_FRAME, 0}, {0, 0}};
    static const char *const names[3] = {"PREVB zero", "RETA zero", "both zero"};
    for (int i = 0; i < 3; i++)
    {
        prepare(&m, &cpu, t->code, t->code_len, zeros[i][0], zeros[i][1]);
        cpu.ST1 = t->st;
        nd500_cpu_step(&cpu);
        check((cpu.PC == zeros[i][1]) && (cpu.L == zeros[i][1]) && (cpu.B == zeros[i][0]) &&
                  (cpu.ST1 == (t->want_k | STU)) && (block_is_free(&m) == t->has_block),
              t->name, names[i], &cpu);
        nd500_machine_free(&m);

        /* STU enabled: the handler runs, B is still the frame that has no way back. */
        prepare(&m, &cpu, t->code, t->code_len, zeros[i][0], zeros[i][1]);
        cpu.ST1 = t->st;
        cpu.THA = HANDLERS;
        cpu.OTE1 = STU;
        nd500_bus_write32(&m, HANDLERS + (4u * STU_NUMBER), HANDLER_ADDR);
        nd500_bus_write8(&m, HANDLER_ADDR, 0xBC);
        nd500_cpu_step(&cpu);
        check((cpu.PC == HANDLER_ADDR) && (cpu.B == FRAME) && ((cpu.ST1 & K) == t->want_k),
              t->name, "STU enabled", &cpu);
        nd500_machine_free(&m);

        /* A calling domain: P and B come from the domain information table (4.2.5.2). */
        prepare(&m, &cpu, t->code, t->code_len, zeros[i][0], zeros[i][1]);
        cpu.ST1 = t->st;
        cpu.CED = 2;
        cpu.CAD = 1;
        cpu.DITBASE = DIT;
        nd500_bus_write8(&m, DIT + 512u + 128u, 1);
        nd500_bus_write8(&m, DIT + 512u + 129u, 3);
        nd500_bus_write32(&m, DIT + 512u + 131u, 0x1900u);
        nd500_bus_write32(&m, DIT + 512u + 135u, 0x2900u);
        nd500_cpu_step(&cpu);
        check((cpu.PC == 0x1900u) && (cpu.L == 0x1900u) && (cpu.B == 0x2900u) && (cpu.CED == 1) &&
                  (cpu.CAD == 3) && ((cpu.ST1 & (K | STU)) == t->want_k) &&
                  (nd500_bus_read32(&m, DIT + 512u + 131u) == 0) &&
                  (nd500_bus_read32(&m, DIT + 512u + 135u) == 0),
              t->name, "return to the calling domain", &cpu);
        nd500_machine_free(&m);
    }
}

int main(void)
{
    static const uint8_t retd[] = {0x82};
    static const uint8_t if_k_ret[] = {0x9D};
    static const uint8_t entt[] = {0xBC, 0xCD, 0x60, 0xCE, 0x01, 0x00};
    Nd500Machine m;
    Nd500Cpu cpu;

    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
    {
        run_kind(&kinds[i]);
    }

    /* K off: no return, and the status stays (13.13). */
    prepare(&m, &cpu, if_k_ret, sizeof(if_k_ret), OLD_FRAME, RETURN_TO);
    cpu.ST1 = STU;
    nd500_cpu_step(&cpu);
    check((cpu.PC == CODE_ADDR + 1u) && (cpu.B == FRAME) && (cpu.ST1 == STU), "IF K RET", "K off",
          &cpu);
    nd500_machine_free(&m);

    prepare(&m, &cpu, retd, sizeof(retd), 0, 0);
    cpu.L = RETURN_TO;
    cpu.ST1 = K | STU;
    nd500_cpu_step(&cpu);
    check((cpu.PC == RETURN_TO) && (cpu.L == RETURN_TO) && (cpu.B == FRAME) && (cpu.ST1 == K),
          "RETD", "ordinary return", &cpu);
    nd500_machine_free(&m);

    prepare(&m, &cpu, retd, sizeof(retd), 0, 0);
    cpu.L = 0;
    nd500_cpu_step(&cpu);
    check((cpu.PC == 0) && (cpu.L == 0) && (cpu.B == FRAME) && (cpu.ST1 == STU), "RETD", "L zero",
          &cpu);
    nd500_machine_free(&m);

    /* ENTT: figure 41 shows B.RETA = 0 with "contents -> L"; ND-500 011703B, ND-5000
     * 014053B write the zero to both. */
    prepare(&m, &cpu, entt, sizeof(entt), 0, 0);
    cpu.THA = HANDLERS;
    cpu.B = OLD_FRAME;
    nd500_set_in_trap_handler(&cpu, true);
    nd500_cpu_step(&cpu);
    check((cpu.L == 0) && (cpu.B == HANDLERS + 256u) && (cpu.TOS == HANDLERS + 512u) &&
              (nd500_bus_read32(&m, HANDLERS + 256u + 4u) == 0) &&
              (nd500_bus_read32(&m, HANDLERS + 256u + 8u) == HANDLERS + 256u + 0x60u) &&
              (nd500_bus_read32(&m, HANDLERS + 256u + 28u) == 0x1234u),
          "ENTT", "L is zero", &cpu);
    nd500_machine_free(&m);

    printf("%d passed, %d failed\n", passed, failed);
    return (failed == 0) ? 0 : 1;
}
