/*
 * test_string_endings.c - how string instructions end (ND-05.009.4 chapter 14)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Every case runs twice: with the data status bits off and with Z, C, S, O and K
 * on, so a bit that the ending must clear shows. Sources, by case:
 *  - SCOPA, SCOPT outside a string (14.12, 14.13): the string counts as pad bytes
 *    and DR is set. ND-500 004360B to 004371B and 004424B to 004434B, ND-5000
 *    007662B to 007673B. With the trap enabled nothing is compared (004363B).
 *  - SSPAR (14.19): ends with K on. Outside the string DR is set, and the mode is not
 *    looked at (ND-500 004622B to 004625B, ND-5000 010270B, 010271B). A mode above 3
 *    is an illegal operand value (004634B, 004741B; 010272B to 010274B).
 *  - SCHPAR (14.20): the same order, K off (ND-500 004667B to 004702B, ND-5000
 *    010343B to 010347B).
 *  - SLOCA outside (14.15): the manual's table says Z is on, both microprograms save the
 *    status of the constant 1, so Z is off (ND-500 004516B, ND-5000 010133B, 010153B).
 *    The microprogram decides.
 *  - SMVTR (14.5): "Overlap is taken care of", by moving from the last byte down when
 *    the destination begins inside the source (ND-5000 007271B to 007303B).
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
#define B_ADDR       0x2000u
#define HANDLERS     0x3000u
#define STRING1      0x4000u
#define STRING2      0x5000u
#define HANDLER_ADDR 0x6000u
#define DR_NUMBER    25u

#define Z   (1u << 5)
#define C   (1u << 6)
#define S   (1u << 7)
#define K   (1u << 8)
#define O   (1u << 9)
#define IOV (1u << 16)
#define DR  (1u << DR_NUMBER)
#define ALL_DATA_BITS (Z | C | S | K | O)

typedef struct
{
    const char *name;
    uint8_t code[8];
    uint32_t code_len;
    const char *string1;   /* descriptor at B.100 */
    const char *string2;   /* descriptor at B.200 */
    uint32_t i1;
    uint32_t i2;
    uint32_t want_i1;
    uint32_t want_i2;
    uint32_t want_st;
    const char *want_string1;  /* NULL: must stay as it was */
} EndingCase;

/* B.100 is 59H, B.200 is 72H, B.208 (the table) is 74H, CDH is a byte constant. */
#define SCOPA(pad) {0xFD, 0xBE, 0x59, 0x72, 0xCD, (pad)}, 6
#define SCOPT(pad) {0xFD, 0xBF, 0x59, 0x72, 0x74, 0xCD, (pad)}, 7
#define SSPAR(mode) {0xFD, 0xB4, 0x59, (mode)}, 4
#define SCHPAR(mode) {0xFD, 0xB5, 0x59, (mode)}, 4
#define SLOCA(test) {0xFD, 0xB0, 0x59, (test)}, 4

static const EndingCase cases[] = {
    {"SCOPA empty / blanks", SCOPA(0x20), "", "   ", 0, 0, 0, 3, Z | DR, NULL},
    {"SCOPA I1 outside / C", SCOPA(0x20), "AB", "  C", 5, 0, 5, 2, K | S | DR, NULL},
    {"SCOPA C / empty", SCOPA(0x20), "  C", "", 0, 0, 2, 0, K | DR, NULL},
    {"SCOPA both empty", SCOPA(0x20), "", "", 0, 0, 0, 0, Z | DR, NULL},
    {"SCOPA inside, padded", SCOPA(0x20), "AB", "AB  ", 0, 0, 2, 4, Z, NULL},
    {"SCOPT empty / blanks", SCOPT(0x20), "", "   ", 0, 0, 0, 3, Z | DR, NULL},
    {"SCOPT I1 outside / C", SCOPT(0x20), "AB", "  C", 5, 0, 5, 2, K | S | DR, NULL},
    {"SCOPT both empty", SCOPT(0x20), "", "", 0, 0, 0, 0, Z | DR, NULL},
    {"SSPAR inside, set parity", SSPAR(1), "AB", "", 0, 0, 2, 0, K, "\xC1\xC2"},
    {"SSPAR empty, even parity", SSPAR(2), "", "", 0, 0, 0, 0, K | DR, NULL},
    {"SSPAR empty, illegal mode", SSPAR(7), "", "", 0, 0, 0, 0, K | DR, NULL},
    {"SSPAR I1 outside", SSPAR(2), "AB", "", 2, 0, 2, 0, K | DR, NULL},
    {"SSPAR inside, illegal mode", SSPAR(7), "AB", "", 0, 0, 0, 0, K | IOV, NULL},
    {"SCHPAR parity error", SCHPAR(1), "\x81\x02", "", 0, 0, 1, 0, Z, NULL},
    {"SCHPAR no error", SCHPAR(0), "AB", "", 0, 0, 2, 0, 0, NULL},
    {"SCHPAR outside", SCHPAR(0), "AB", "", 2, 0, 2, 0, DR, NULL},
    {"SCHPAR outside, illegal mode", SCHPAR(7), "AB", "", 2, 0, 2, 0, DR, NULL},
    {"SCHPAR inside, illegal mode", SCHPAR(7), "AB", "", 0, 0, 0, 0, IOV, NULL},
    {"SLOCA outside", SLOCA(0), "AB", "", 2, 0, 2, 0, DR, NULL},
    {"SLOCA empty", SLOCA(0), "", "", 0, 0, 0, 0, DR, NULL},
};

static int passed = 0;
static int failed = 0;

static void report(bool ok, const char *name, const char *how)
{
    if (ok)
    {
        passed++;
    }
    else
    {
        failed++;
        printf("FAIL: %s, %s\n", name, how);
    }
}

static void put_string(Nd500Machine *m, uint32_t descriptor, uint32_t address, const char *text)
{
    uint32_t length = (uint32_t)strlen(text);

    nd500_bus_write32(m, descriptor, length);
    nd500_bus_write32(m, descriptor + 4u, address);
    for (uint32_t i = 0; i < length; i++)
    {
        nd500_bus_write8(m, address + i, (uint8_t)text[i]);
    }
}

static void prepare(Nd500Machine *m, Nd500Cpu *cpu, const uint8_t *code, uint32_t code_len)
{
    memset(m, 0, sizeof(*m));
    nd500_machine_init(m, MEMORY_SIZE);
    nd500_cpu_init(cpu, m);
    nd500_trap_clear();
    for (uint32_t i = 0; i < 256u; i++)
    {
        nd500_bus_write8(m, B_ADDR + 208u + i, (uint8_t)i);  /* table: every byte is itself */
    }
    for (uint32_t i = 0; i < code_len; i++)
    {
        nd500_bus_write8(m, CODE_ADDR + i, code[i]);
    }
    cpu->PC = CODE_ADDR;
    cpu->B = B_ADDR;
    m->run_flag = 1;
}

static void run_case(const EndingCase *t, uint32_t st)
{
    Nd500Machine m;
    Nd500Cpu cpu;
    const char *want = (t->want_string1 != NULL) ? t->want_string1 : t->string1;
    bool same = true;

    prepare(&m, &cpu, t->code, t->code_len);
    put_string(&m, B_ADDR + 100u, STRING1, t->string1);
    put_string(&m, B_ADDR + 200u, STRING2, t->string2);
    cpu.I[0] = t->i1;
    cpu.I[1] = t->i2;
    cpu.ST1 = st;
    nd500_cpu_step(&cpu);

    for (uint32_t i = 0; want[i] != '\0'; i++)
    {
        same = same && (nd500_bus_read8(&m, STRING1 + i) == (uint8_t)want[i]);
    }
    bool ok = same && (cpu.ST1 == t->want_st) && (cpu.I[0] == t->want_i1) &&
              (cpu.I[1] == t->want_i2) && (cpu.PC == CODE_ADDR + t->code_len);
    report(ok, t->name, (st == 0) ? "status off" : "status on");
    if (!ok)
    {
        printf("      got I1=%u I2=%u ST1=%08X P=%X, want I1=%u I2=%u ST1=%08X\n", cpu.I[0],
               cpu.I[1], cpu.ST1, cpu.PC, t->want_i1, t->want_i2, t->want_st);
    }
    nd500_machine_free(&m);
}

/* With the descriptor range trap enabled the handler runs and nothing is compared. */
static void run_enabled(const char *name, const uint8_t *code, uint32_t code_len)
{
    Nd500Machine m;
    Nd500Cpu cpu;

    prepare(&m, &cpu, code, code_len);
    put_string(&m, B_ADDR + 100u, STRING1, "");
    put_string(&m, B_ADDR + 200u, STRING2, "   ");
    nd500_bus_write32(&m, HANDLERS + (4u * DR_NUMBER), HANDLER_ADDR);
    nd500_bus_write8(&m, HANDLER_ADDR, 0xBC);  /* ENTT begins every trap handler */
    cpu.THA = HANDLERS;
    cpu.OTE1 = DR;
    nd500_cpu_step(&cpu);
    report((cpu.PC == HANDLER_ADDR) && (cpu.I[0] == 0) && (cpu.I[1] == 0), name, "trap enabled");
    nd500_machine_free(&m);
}

/* SMVTR inside one string: source ABCDEF, destination begins `shift` bytes from it. */
static void run_smvtr(const char *name, uint32_t source, uint32_t dest, const char *want)
{
    static const uint8_t code[] = {0xFD, 0x74, 0x59, 0x72, 0x74};
    Nd500Machine m;
    Nd500Cpu cpu;
    bool same = true;

    prepare(&m, &cpu, code, sizeof(code));
    put_string(&m, B_ADDR + 100u, STRING1 + source, "ABCDEF");
    nd500_bus_write32(&m, B_ADDR + 200u, 6u);
    nd500_bus_write32(&m, B_ADDR + 204u, STRING1 + dest);
    for (uint32_t i = 0; i < 26u; i++)
    {
        nd500_bus_write8(&m, B_ADDR + 208u + 'A' + i, (uint8_t)('a' + i));  /* to lower case */
    }
    nd500_cpu_step(&cpu);
    for (uint32_t i = 0; i < 6u; i++)
    {
        same = same && (nd500_bus_read8(&m, STRING1 + dest + i) == (uint8_t)want[i]);
    }
    report(same && (cpu.I[0] == 6u) && (cpu.I[1] == 6u) && (cpu.ST1 == 0), name, "moved bytes");
    nd500_machine_free(&m);
}

int main(void)
{
    static const uint8_t scopa[] = {0xFD, 0xBE, 0x59, 0x72, 0xCD, 0x20};
    static const uint8_t scopt[] = {0xFD, 0xBF, 0x59, 0x72, 0x74, 0xCD, 0x20};
    static const uint8_t sspar[] = {0xFD, 0xB4, 0x59, 0x02};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        run_case(&cases[i], 0);
        run_case(&cases[i], ALL_DATA_BITS);
    }
    run_enabled("SCOPA empty / blanks", scopa, sizeof(scopa));
    run_enabled("SCOPT empty / blanks", scopt, sizeof(scopt));
    run_enabled("SSPAR empty", sspar, sizeof(sspar));
    run_smvtr("SMVTR, destination 2 above the source", 0, 2, "abcdef");
    run_smvtr("SMVTR, destination 2 below the source", 2, 0, "abcdef");
    run_smvtr("SMVTR, destination is the source", 0, 0, "abcdef");
    run_smvtr("SMVTR, no overlap", 0, 16, "abcdef");
    printf("%d passed, %d failed\n", passed, failed);
    return (failed == 0) ? 0 : 1;
}
