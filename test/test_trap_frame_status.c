/*
 * The status that the handler finds in the trap frame after an illegal operand specifier, a
 * breakpoint instruction and a trap inside a SOLO region.
 *
 * The instructions and the values are those of Norsk Data's test program N500-VERIFY, modules
 * TRAP-N-3, TRAP-N-4 and TRAP-N-7, which has one table for the ND-500 and one for the ND-5000. Two
 * or more traps could come from most of these instructions; the program says which one does and
 * what it leaves.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"

#define MEMORY_SIZE (1 << 20)
#define CODE_ADDR 0x1000u
#define HANDLER_TABLE 0x6000u
#define SAVED_STATUS (HANDLER_TABLE + 256u + 88u)
#define SAVED_TRAPPING_P (HANDLER_TABLE + 256u + 20u)
#define HANDLER_OF(trap) (0x7000u + (trap) * 16u)

typedef struct {
    const char *name;
    uint8_t code[32];
    uint32_t len;
    uint32_t trap;
    uint32_t status[2]; /* ND-500, ND-5000 */
} TrapCase;

static const TrapCase CASES[] = {
    {"B=: 1", {0xFC, 0x0A, 0xCF, 0x00, 0x00, 0x00, 0x01}, 7, 34, {0x0u, 0x0u}},
    {"R=: 1", {0xFC, 0x09, 0xCF, 0x00, 0x00, 0x00, 0x01}, 7, 34, {0x0u, 0x0u}},
    {"BY DIV2 1, 0", {0xFC, 0x62, 0x01, 0xC4, 0x00, 0x00, 0x20, 0x00}, 8, 34, {0x0u, 0x0u}},
    {"D DIV3 0, 0, constant", {0xFC, 0x7A, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xCC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 21, 34, {0x0u, 0x1000u}},
    {"H2 DIV4 0, 0, constant", {0xFC, 0x31, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xC4, 0x00, 0x00, 0x20, 0x00, 0x00}, 13, 34, {0x0u, 0x1000u}},
    {"W4 UDIV 0, 0, constant", {0xFE, 0x4B, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xC4, 0x00, 0x00, 0x20, 0x00, 0x00}, 13, 34, {0x0u, 0x1000u}},
    {"D1 REM 0, 0, constant", {0xFE, 0x5C, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xCC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 21, 34, {0x0u, 0x1000u}},
    {"H SHA 2, 20", {0xFC, 0xAC, 0x02, 0x14}, 4, 34, {0x10000u, 0x0u}},
    {"W SHR 0, 40", {0xFC, 0xB0, 0x00, 0xCD, 0x28}, 5, 34, {0x10000u, 0x0u}},
    {"BY SHL 0, 0", {0xFC, 0xA8, 0x00, 0x00}, 4, 34, {0x0u, 0x0u}},
    {"H1 PUTBF 0, 0, 0", {0xFD, 0xF0, 0x00, 0x00, 0x00}, 5, 34, {0x0u, 0x0u}},
    {"D LOOP 0, 0, 0", {0xFD, 0x31, 0x00, 0x00, 0x00, 0x06}, 6, 34, {0x10000u, 0x0u}},
    {"INIT with two constants of 64 bits", {0xDC, 0x00, 0x00, 0x28, 0x00, 0xCC, 0x41, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xCC, 0x41, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 23, 34, {0x0u, 0x0u}},
    {"CALL with the number of arguments in a register", {0xC3, 0x00, 0x00, 0x28, 0x00, 0xD1}, 6, 34, {0x0u, 0x0u}},
    {"CALL with the number of arguments in memory", {0xC3, 0x00, 0x00, 0x28, 0x00, 0xC4, 0x00, 0x00, 0x20, 0x00}, 10, 34, {0x0u, 0x0u}},
    {"CALLG with the number of arguments in a register", {0xB5, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xD0}, 7, 34, {0x0u, 0x0u}},
    {"BP with the breakpoint trap off", {0x02}, 1, 33, {0x100000u, 0x100000u}},
};

static int tests_passed = 0;
static int tests_failed = 0;

static Nd500Machine m;
static Nd500Cpu cpu;

/* Every vector has its own handler, 16 bytes apart: ENTT $7F, $7F and RETT. */
static void build(Nd500Generation generation, const uint8_t *code, uint32_t len)
{
    static const uint8_t handler[] = {0xBC, 0xCD, 0x7F, 0xCD, 0x7F, 0x83};
    memset(&m, 0, sizeof m);
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    cpu.generation = generation;
    for (uint32_t i = 0u; i < len; i++) {
        nd500_bus_write8(&m, CODE_ADDR + i, code[i]);
    }
    for (uint32_t trap = 0u; trap < 64u; trap++) {
        for (uint32_t i = 0u; i < sizeof handler; i++) {
            nd500_bus_write8(&m, HANDLER_OF(trap) + i, handler[i]);
        }
        nd500_bus_write32(&m, HANDLER_TABLE + trap * 4u, HANDLER_OF(trap));
    }
    cpu.THA = HANDLER_TABLE;
    cpu.TEMM1 = 0xFFFFFFFFu;
    cpu.TEMM2 = 0xFFFFFFFFu;
    cpu.OTE1 = 0u;
    cpu.OTE2 = 0xFFFFFFFFu;
    cpu.TOS = 0x9000u;
    cpu.PC = CODE_ADDR;
    cpu.ST1 = 0u;
    cpu.ST2 = 0u;
    m.run_flag = 1;
    nd500_trap_clear();
}

static void check(const char *machine, const char *name, const char *what, uint32_t got, uint32_t expected)
{
    if (got == expected) {
        tests_passed++;
    } else {
        printf("  [FAIL] %s, %s: %s is 0x%08X, expected 0x%08X\n", machine, name, what, got, expected);
        tests_failed++;
    }
}

int main(void)
{
    printf("The status in the trap frame\n");
    for (int g = 0; g < 2; g++) {
        const Nd500Generation gen = g == 0 ? ND500_GENERATION_ND500 : ND500_GENERATION_ND5000;
        const char *machine = g == 0 ? "ND-500" : "ND-5000";

        for (uint32_t i = 0u; i < sizeof CASES / sizeof CASES[0]; i++) {
            const TrapCase *c = &CASES[i];
            build(gen, c->code, c->len);
            nd500_cpu_step(&cpu);
            check(machine, c->name, "the handler", cpu.PC, HANDLER_OF(c->trap));
            nd500_cpu_step(&cpu);
            /* The test program does not compare bits 5 to 7; bit 8 is the flag bit K. */
            check(machine, c->name, "the saved status", nd500_bus_read32(&m, SAVED_STATUS) & 0xFFFFFE1Fu, c->status[g]);
            check(machine, c->name, "the trapping P", nd500_bus_read32(&m, SAVED_TRAPPING_P), CODE_ADDR);
            nd500_machine_free(&m);
        }

        /* A trap inside a SOLO region goes to its own handler with DE on and PSD off in the frame.
         * When that handler returns, DE traps, and its frame has neither bit. */
        {
            static const uint8_t code[] = {0xFE, 0x00, 0x4F, 0x00}; /* SOLO; W INCR of a constant */
            const char *name = "a trap inside SOLO";
            build(gen, code, sizeof code);
            nd500_cpu_step(&cpu);
            nd500_cpu_step(&cpu);
            check(machine, name, "the first handler", cpu.PC, HANDLER_OF(34u));
            nd500_cpu_step(&cpu);
            check(machine, name, "the first saved status", nd500_bus_read32(&m, SAVED_STATUS), 0x80000000u);
            nd500_cpu_step(&cpu); /* RETT */
            if (cpu.PC != HANDLER_OF(31u)) {
                nd500_cpu_step(&cpu);
            }
            check(machine, name, "the second handler", cpu.PC, HANDLER_OF(31u));
            nd500_cpu_step(&cpu);
            check(machine, name, "the second saved status", nd500_bus_read32(&m, SAVED_STATUS), 0u);
            check(machine, name, "the second trapping P", nd500_bus_read32(&m, SAVED_TRAPPING_P), CODE_ADDR + 2u);
            nd500_machine_free(&m);
        }

        /* A decimal field of width zero (PCOMP): DR, BO and K, and which trap comes with what on.
         * The manual has the descriptor range trap only. ND-500: 007446B to 007454B and 000266B,
         * the DR trap comes before K is set and the BO trap at the end. ND-5000: 017625B sets the
         * three bits at once. The trap routine takes the bit of the trap itself out of the saved
         * status (ND-500 011365B). */
        {
            static const uint8_t code[] = {0xFE, 0xB3, 0xC4, 0x00, 0x00, 0x20, 0x00, 0xC4, 0x00, 0x00, 0x20, 0x08};
            static const struct {
                uint32_t enabled, trap, status[2];
            } rows[] = {
                {0u, 0u, {0x02008100u, 0x02008100u}},
                {1u << 25, 25u, {0x00008000u, 0x00008100u}},
                {1u << 15, 15u, {0x02000100u, 0x02000100u}},
            };
            /* The ND-5000 with the BCD overflow trap alone: the words after 017625B are not read. */
            const uint32_t count = g == 0 ? 3u : 2u;
            for (uint32_t r = 0u; r < count; r++) {
                const char *name = "PCOMP with width zero";
                build(gen, code, sizeof code);
                cpu.OTE1 = rows[r].enabled;
                nd500_cpu_step(&cpu);
                if (rows[r].trap == 0u) {
                    check(machine, name, "the next instruction", cpu.PC, CODE_ADDR + sizeof code);
                    check(machine, name, "the status", cpu.ST1, rows[r].status[g]);
                } else {
                    check(machine, name, "the handler", cpu.PC, HANDLER_OF(rows[r].trap));
                    nd500_cpu_step(&cpu);
                    check(machine, name, "the saved status", nd500_bus_read32(&m, SAVED_STATUS), rows[r].status[g]);
                }
                nd500_machine_free(&m);
            }
        }
    }
    printf("%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
