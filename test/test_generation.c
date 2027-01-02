/*
 * The instructions that are not the same in the ND-500 and the ND-5000.
 *
 * Nd500Cpu.generation says which machine the processor is. Each case here is one instruction,
 * run once as each machine. The expected values are those of the two microprograms (10611 for
 * the ND-500, B30 for the ND-5000); the words are named at the code that does it.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/nd500_instructions.h"
#include "../src/machine/machine_protos.h"
#include "../src/cpu/instruction_helpers.h"

#define MEMORY_SIZE (1 << 20)
#define CODE_ADDR 0x1000u

static int tests_passed = 0;
static int tests_failed = 0;

static Nd500Machine m;
static Nd500Cpu cpu;

/* A new machine of the given kind with the code at CODE_ADDR. The caller sets registers and steps. */
static void build(Nd500Generation generation, const uint8_t *code, uint32_t len)
{
    memset(&m, 0, sizeof m);
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    cpu.generation = generation;
    for (uint32_t i = 0u; i < len; i++) {
        nd500_bus_write8(&m, CODE_ADDR + i, code[i]);
    }
    cpu.PC = CODE_ADDR;
    cpu.ST1 = 0u;
    cpu.ST2 = 0u;
    m.run_flag = 1;
    nd500_trap_clear();
}

static void step(void)
{
    nd500_cpu_step(&cpu);
}

static void done(void)
{
    nd500_machine_free(&m);
}

static void check(const char *name, bool ok)
{
    if (ok) {
        printf("  [PASS] %s\n", name);
        tests_passed++;
    } else {
        printf("  [FAIL] %s (ST1 0x%08X I1 0x%08X I2 0x%08X A1 0x%08X PC 0x%X)\n", name, cpu.ST1, cpu.I[0],
               cpu.I[1], cpu.A[0], cpu.PC);
        tests_failed++;
    }
}

static const char *kind(Nd500Generation g)
{
    return g == ND500_GENERATION_ND500 ? "ND-500" : "ND-5000";
}

int main(void)
{
    char name[160];
    printf("Instructions that differ between the ND-500 and the ND-5000\n");

    /* A new processor is what the settings say, and a reset keeps it. */
    {
        static const uint8_t noop[] = {0x00};
        nd500_settings()->generation = ND500_GENERATION_ND5000;
        build(ND500_GENERATION_ND5000, noop, 1);
        memset(&cpu, 0, sizeof cpu);
        nd500_cpu_init(&cpu, &m);
        check("a new processor takes the machine of the settings", cpu.generation == ND500_GENERATION_ND5000);
        nd500_cpu_reset(&cpu);
        check("a reset keeps the machine", cpu.generation == ND500_GENERATION_ND5000);
        done();
        nd500_settings()->generation = ND500_GENERATION_ND500;
        build(ND500_GENERATION_ND500, noop, 1);
        memset(&cpu, 0, sizeof cpu);
        nd500_cpu_init(&cpu, &m);
        check("the machine is the ND-500 when nothing else is said", cpu.generation == ND500_GENERATION_ND500);
        done();
    }

    for (int g = 0; g < 2; g++) {
        const Nd500Generation gen = g == 0 ? ND500_GENERATION_ND500 : ND500_GENERATION_ND5000;
        const bool nd500 = g == 0;

        /* F2 COMP A3 and D2 COMP A3 with a difference out of range, against the tables of Norsk
         * Data's test program N500-VERIFY, module FLOAT-COMP: status of the ND-500/I at DSEG 29C4
         * (F) and 2B5C (D), of the ND-500/II and the ND-5000 at 29F8 and 2B90. The mask is the
         * program's own, 00017AE0. Too small: S and FU in the ND-500, S alone in the ND-5000. Too
         * large: FO in the ND-500, nothing in the ND-5000. */
        {
            static const struct {
                uint8_t code;
                uint32_t a, a_low, b, b_low, nd500_status, nd5000_status;
            } rows[] = {
                {0x39, 0x004A1B60u, 0u, 0x004A1B90u, 0u, 0x2080u, 0x0080u},
                {0x39, 0x7FEE8AFFu, 0u, 0xFFEE8AFFu, 0u, 0x4000u, 0x0000u},
                {0x39, 0x7FEE8AFFu, 0u, 0x7FEE8AFFu, 0u, 0x0020u, 0x0020u},
                {0x3D, 0x004A1B60u, 0x3B064372u, 0x004A1B90u, 0xCC1AF9FAu, 0x2080u, 0x0080u},
                {0x3D, 0x7FEE8AFFu, 0x4357FD6Du, 0xFFEE8AFFu, 0x4357FD6Du, 0x4000u, 0x0000u},
            };
            for (unsigned r = 0u; r < sizeof rows / sizeof rows[0]; r++) {
                const uint8_t code[] = {rows[r].code, 0xD2};
                build(gen, code, sizeof code);
                cpu.A[1] = rows[r].a;
                cpu.E[1] = rows[r].a_low;
                cpu.A[2] = rows[r].b;
                cpu.E[2] = rows[r].b_low;
                step();
                const uint32_t expected = nd500 ? rows[r].nd500_status : rows[r].nd5000_status;
                snprintf(name, sizeof name, "%s: %s COMP %08X with %08X, status %04X", kind(gen),
                         rows[r].code == 0x39 ? "F" : "D", rows[r].a, rows[r].b, expected);
                check(name, (cpu.ST1 & 0x00017AE0u) == expected);
                done();
            }
        }

        /* CES=: R2 (FE 56 D1) and CAS=: R2 (FE 57 D1): both machines store bits 27 to 31 of P, the
         * number of the segment the program runs in, and save Z and S (microprogram 10611,
         * 000511B and 000512B, then 012560B and 012561B; MICRO-5800-A30, 001146B and 001150B). The machine runs without page tables here,
         * so an address is its own place in memory and segment 1 needs memory up to 08001003. */
        for (unsigned r = 0u; r < 4u; r++) {
            const uint8_t second = (r & 1u) == 0u ? 0x56 : 0x57;
            const uint32_t address = r < 2u ? CODE_ADDR : 0x08001000u;
            memset(&m, 0, sizeof m);
            nd500_machine_init(&m, 0x08002000u);
            nd500_cpu_init(&cpu, &m);
            cpu.generation = gen;
            nd500_bus_write8(&m, address, 0xFE);
            nd500_bus_write8(&m, address + 1u, second);
            nd500_bus_write8(&m, address + 2u, 0xD1);
            cpu.PC = address;
            cpu.ST1 = 0u;
            cpu.ST2 = 0u;
            cpu.I[1] = 0x12345678u;
            m.run_flag = 1;
            nd500_trap_clear();
            step();
            const uint32_t segment = address >> 27;
            snprintf(name, sizeof name, "%s: FE%02X at %08X stores segment %u", kind(gen), second, address, segment);
            check(name, cpu.I[1] == segment && cpu.PC == address + 3u && !nd500_trap_occurred() &&
                            (cpu.ST1 & 0xA0u) == (segment == 0u ? 0x20u : 0u));
            done();
        }

        /* BI TEST R2 with the bit on: C is on in both, as the manual says (Norsk Data test program, SIARITH). */
        {
            static const uint8_t code[] = {0x41, 0xD1};
            build(gen, code, sizeof code);
            cpu.I[1] = 1u;
            step();
            snprintf(name, sizeof name, "%s: BI TEST, C is on", kind(gen));
            check(name, (cpu.ST1 & ND500_FLAG_C) != 0);
            done();
        }

        /* F BICONV A2 (1.0) to BI1: the bit is 1; S is off in both (N500-VERIFY). */
        {
            static const uint8_t code[] = {0xFD, 0x58, 0xD1, 0xD0};
            build(gen, code, sizeof code);
            cpu.A[1] = 0x40400000u;
            step();
            snprintf(name, sizeof name, "%s: F BICONV of 1.0, S is off", kind(gen));
            check(name, cpu.I[0] == 1u && (cpu.ST1 & ND500_FLAG_S) == 0 &&
                        (cpu.ST1 & ND500_FLAG_Z) == 0);
            done();
        }

        /* D FCONV D2 to F1: the ND-500 adds 1 to the last bit before the cut, unless the upper half is 0. */
        {
            static const uint8_t code[] = {0xFD, 0x61, 0xD1, 0xD0};
            static const uint32_t in[3][2] = {{0x40400000u, 0xFFFFFFFFu}, {0x40400000u, 0xFFFFFFFEu}, {0u, 0xFFFFFFFFu}};
            static const uint32_t out500[3] = {0x40400001u, 0x40400000u, 0u};
            static const uint32_t out5000[3] = {0x40400000u, 0x40400000u, 0u};
            for (int i = 0; i < 3; i++) {
                build(gen, code, sizeof code);
                cpu.A[1] = in[i][0];
                cpu.E[1] = in[i][1];
                step();
                snprintf(name, sizeof name, "%s: D FCONV of %08X %08X", kind(gen), in[i][0], in[i][1]);
                check(name, cpu.A[0] == (nd500 ? out500[i] : out5000[i]));
                done();
            }
        }

        /* W LOOP I1 with the step 0: the index stays, IOV; Z and S from the index in the ND-500, off in the ND-5000. */
        {
            static const uint8_t code[] = {0xFD, 0x2F, 0xD0, 0x00, 0x05, 0xF0};
            static const uint32_t index[2] = {0u, 0x80000000u};
            for (int i = 0; i < 2; i++) {
                build(gen, code, sizeof code);
                cpu.I[0] = index[i];
                cpu.ST1 = ND500_FLAG_C;   /* a bit the instruction clears */
                step();
                const uint32_t want = nd500 ? (i == 0 ? ND500_FLAG_Z : ND500_FLAG_S) : 0u;
                snprintf(name, sizeof name, "%s: W LOOP with step 0 and index %08X", kind(gen), index[i]);
                check(name, cpu.I[0] == index[i] && (cpu.ST1 & (uint32_t)TRAP_IOV) != 0 &&
                            (cpu.ST1 & (ND500_FLAG_Z | ND500_FLAG_S | ND500_FLAG_C)) == want);
                done();
            }
        }

        /* W1 PWCONV B.100 of -2147483648: the ND-500 tests the positive sum before it turns the sign, so the
         * word is right and O and K are on; on the ND-5000 the number fits. */
        {
            static const uint8_t code[] = {0xFE, 0xBC, 0x59};
            static const uint8_t descriptor[] = {0x00, 0x00, 0x00, 0x0B, 0x00, 0x00, 0x21, 0x90};
            static const uint8_t number[] = {0x02, 0x14, 0x74, 0x83, 0x64, 0x8D};
            build(gen, code, sizeof code);
            for (uint32_t i = 0; i < sizeof descriptor; i++) nd500_bus_write8(&m, 0x2064u + i, descriptor[i]);
            for (uint32_t i = 0; i < sizeof number; i++) nd500_bus_write8(&m, 0x2190u + i, number[i]);
            cpu.B = 0x2000u;
            step();
            const uint32_t want = ND500_FLAG_S | (nd500 ? (ND500_FLAG_O | ND500_FLAG_K) : 0u);
            snprintf(name, sizeof name, "%s: PWCONV of -2147483648, O and K %s", kind(gen), nd500 ? "on" : "off");
            check(name, cpu.I[0] == 0x80000000u &&
                        (cpu.ST1 & (ND500_FLAG_S | ND500_FLAG_O | ND500_FLAG_K | ND500_FLAG_Z)) == want);
            done();
        }

        /* ST1 := R2, then ST1 =: R1. ATR, ATW and AZ (22 to 24) stay in the ND-500 until the next
         * read or write of data; in the ND-5000 they are off (N500-VERIFY, module LOADWORD). */
        {
            static const uint8_t code[] = {0xFD, 0xB9, 0xD1, 0xFD, 0xC3, 0xD0};
            build(gen, code, sizeof code);
            cpu.I[1] = 0x7FFFFFFFu;
            step();
            step();
            snprintf(name, sizeof name, "%s: ST1 loaded with ones and stored again", kind(gen));
            check(name, cpu.I[0] == (nd500 ? 0x3FC1FFE0u : 0x3E01FFE0u));
            done();
        }

        /* A number exactly halfway made whole. F WCONR F2 to W1 and F1 INTR F2 go away from zero in both
         * (N500-VERIFY, modules FLOAT-CONR and FLOAT-FUNC). */
        {
            static const uint8_t wconr[] = {0xFE, 0x74, 0xD1, 0xD0};
            static const uint8_t intr[] = {0xFE, 0x68, 0xD1};
            static const uint32_t in[4] = {0x40000000u, 0x40900000u, 0xC0900000u, 0x40600000u};   /* 0.5 2.5 -2.5 1.5 */
            static const int32_t whole[4] = {1, 3, -3, 2};
            static const uint32_t rounded[4] = {0x40400000u, 0x40A00000u, 0xC0A00000u, 0x40800000u};
            for (int i = 0; i < 4; i++) {
                build(gen, wconr, sizeof wconr);
                cpu.A[1] = in[i];
                step();
                snprintf(name, sizeof name, "%s: F WCONR of %08X", kind(gen), in[i]);
                check(name, (int32_t)cpu.I[0] == whole[i]);
                done();
                build(gen, intr, sizeof intr);
                cpu.A[1] = in[i];
                step();
                snprintf(name, sizeof name, "%s: F INTR of %08X", kind(gen), in[i]);
                check(name, cpu.A[0] == rounded[i]);
                done();
            }
        }

        /* W1 CHAIN 3000H,0,1 with the link 08000000H (address 0 of segment 1) at 3000H. The ND-500
         * looks at the address inside the segment only, so the chain ends there: K on, I1 = 3000H
         * (005335B, 005341B). The ND-5000 looks at the whole word and follows the link (010413B). */
        {
            static const uint8_t code[] = {0xFD, 0x6C, 0xC4, 0x00, 0x00, 0x30, 0x00, 0x00, 0x01};
            build(gen, code, sizeof code);
            nd500_bus_write32(&m, 0x3000u, 0x08000000u);
            step();
            snprintf(name, sizeof name, "%s: CHAIN, a link to address 0 of another segment %s", kind(gen),
                     nd500 ? "ends the chain" : "is followed");
            check(name, nd500 ? (cpu.I[0] == 0x3000u && (cpu.ST1 & ND500_FLAG_K) != 0u)
                              : (cpu.I[0] == 0x08000000u && (cpu.ST1 & ND500_FLAG_K) == 0u));
            done();
        }

        /* BY SMATCH B.100, B.200: the substring at B.100 is "ABC", the string at B.200 "XXAB". The ND-500 compares
         * byte by byte to the end of the string: the match that began at 2 runs out, and I2 stays
         * on its first byte (004603B-004615B). The ND-5000 gives I2 the length of the string. */
        {
            static const uint8_t code[] = {0xFD, 0xB3, 0x59, 0x72};
            static const uint8_t string[] = {'X', 'X', 'A', 'B'};
            static const uint8_t substring[] = {'A', 'B', 'C'};
            build(gen, code, sizeof code);
            cpu.B = 0x2000u;
            nd500_bus_write32(&m, 0x2000u + 100u, sizeof substring);
            nd500_bus_write32(&m, 0x2000u + 104u, 0x3100u);
            nd500_bus_write32(&m, 0x2000u + 200u, sizeof string);
            nd500_bus_write32(&m, 0x2000u + 204u, 0x3000u);
            for (uint32_t i = 0; i < sizeof string; i++) nd500_bus_write8(&m, 0x3000u + i, string[i]);
            for (uint32_t i = 0; i < sizeof substring; i++) nd500_bus_write8(&m, 0x3100u + i, substring[i]);
            step();
            snprintf(name, sizeof name, "%s: SMATCH, a match that runs past the end leaves I2 at %u", kind(gen),
                     nd500 ? 2u : 4u);
            check(name, cpu.I[1] == (nd500 ? 2u : 4u));
            done();
        }

        /* The area of LL and HL: above LL, up to and with HL (ND-05.009.4, 6.5.3). W1 := B.8 reads
         * 2008H; the traps are off, so the status bit alone tells whether the address counted. */
        {
            static const uint8_t code[] = {0x0C, 0x42};
            static const uint32_t low[9] = {0x2008u, 0x2007u, 0x2000u, 0x2000u, 0x3000u, 0x3000u, 0x2008u, 0x2007u, 0x2008u};
            static const uint32_t high[9] = {0x2010u, 0x2010u, 0x2008u, 0x2007u, 0x2008u, 0x2007u, 0x1800u, 0x1800u, 0x2008u};
            static const bool inside[9] = {false, true, true, false, true, false, false, true, false};
            for (int i = 0; i < 9; i++) {
                build(gen, code, sizeof code);
                nd500_bus_write32(&m, 0x2008u, 0x11223344u);
                cpu.B = 0x2000u;
                cpu.LL = low[i];
                cpu.HL = high[i];
                step();
                snprintf(name, sizeof name, "%s: read of 2008H with LL %X and HL %X is %s the area", kind(gen), low[i],
                         high[i], inside[i] ? "in" : "outside");
                check(name, cpu.I[0] == 0x11223344u && ((cpu.ST1 & (uint32_t)TRAP_ATR) != 0u) == inside[i]);
                done();
            }
        }

        /* The fetch trap, enabled, with a handler at 7000H. The instruction is the two bytes at
         * 1000H. The ND-500 compares its first byte only; the ND-5000 here every byte. */
        {
            static const uint8_t code[] = {0x0C, 0x42};
            static const uint8_t handler[] = {0xBC, 0xCD, 0x7F, 0xCD, 0x7F};
            static const uint32_t low[3] = {0x0FFFu, 0x1000u, 0x0F00u};
            static const uint32_t high[3] = {0x1000u, 0x1001u, 0x0FFFu};
            const bool inside[3] = {true, !nd500, false};
            for (int i = 0; i < 3; i++) {
                build(gen, code, sizeof code);
                for (uint32_t k = 0; k < sizeof handler; k++) nd500_bus_write8(&m, 0x7000u + k, handler[k]);
                nd500_bus_write32(&m, 0x6000u + 21u * 4u, 0x7000u);
                cpu.THA = 0x6000u;
                cpu.TOS = 0x9000u;
                cpu.OTE1 = (uint32_t)TRAP_ATF;
                cpu.B = 0x2000u;
                cpu.LL = low[i];
                cpu.HL = high[i];
                step();
                snprintf(name, sizeof name, "%s: fetch at 1000H with LL %X and HL %X %s", kind(gen), low[i], high[i],
                         inside[i] ? "goes to the handler" : "does not trap");
                check(name, cpu.PC == (inside[i] ? 0x7000u : 0x1002u));
                done();
            }
        }

        /* The rare cases where the machines do not do what ND-05.009.4 says, but what both
         * microprograms and Norsk Data's test program N500-VERIFY (DESMODUR version 88.02.01) say.
         * The comment over each group names the module of the test program. Same values as
         * TestND500_NorskDataTestProgram.cs in RetroCore. */
        {
            enum { Z = 0x20, C = 0x40, S = 0x80, O = 0x200, DZ = 0x1000, FU = 0x2000, FO = 0x4000 };
            static const struct {
                const char *what;
                uint8_t code[5];
                uint32_t a1, e1, a2, e2, a3, e3, i2, i3;
                bool in_i1;   /* the result is in I1, otherwise in A1 */
                uint32_t result500, status500, result5000, status5000;
            } rows[] = {
                /* FLOAT-COMP: NEG of a floating 0 sets C (10.12 has it for a whole 0 only). */
                {"D NEG of 0", {0x94}, 0, 0, 0, 0, 0, 0, 0, 0, false, 0, Z | C, 0, Z | C},
                {"D NEG, upper word 0", {0x94}, 0, 0x12345678, 0, 0, 0, 0, 0, 0, false, 0, Z | C, 0, Z | C},
                {"D NEG of -0", {0x94}, 0x80000000, 0, 0, 0, 0, 0, 0, 0, false, 0, Z, 0, Z},
                /* FLOAT-FUNC: IXI with a result that does not fit (6.5.1 has the low bits). */
                {"BY IXI 2 8", {0xFC, 0xC8, 0xD1, 0xD2}, 0, 0, 0, 0, 0, 0, 2, 8, true, 0x7F, O, 0, O | Z},
                {"H IXI 2 16", {0xFC, 0xCC, 0xD1, 0xD2}, 0, 0, 0, 0, 0, 0, 2, 16, true, 0x7FFF, O, 0, O | Z},
                {"W IXI 2 32", {0xFC, 0xD0, 0xD1, 0xD2}, 0, 0, 0, 0, 0, 0, 2, 32, true, 0x7FFFFFFF, O, 0, O | Z},
                {"BY IXI -10 3", {0xFC, 0xC8, 0xD1, 0xD2}, 0, 0, 0, 0, 0, 0, 0xFFFFFFF6, 3, true, 0x80, O | S, 0x18, O},
                {"BY IXI -2 7", {0xFC, 0xC8, 0xD1, 0xD2}, 0, 0, 0, 0, 0, 0, 0xFFFFFFFE, 7, true, 0x80, S, 0x80, S},
                /* FLOAT-CONV-F and FLOAT-CONR: D numbers that do not fit (15.2, 15.3). */
                {"D HCONV", {0xFD, 0x5F, 0xD1, 0xD0}, 0, 0, 0x5FDCE0E9, 0xA53831E4, 0, 0, 0, 0, true, 0xE500, O | S, 0, O | Z},
                {"D HCONR", {0xFE, 0x73, 0xD1, 0xD0}, 0, 0, 0x5FDCE0E9, 0xA53831E4, 0, 0, 0, 0, true, 0xE400, O | S, 0, O | Z},
                {"D WCONV", {0xFD, 0x60, 0xD1, 0xD0}, 0, 0, 0x5FDCE0E9, 0xA53831E4, 0, 0, 0, 0, true, 0x3831E500, O, 0, O | Z},
                {"D WCONR", {0xFE, 0x75, 0xD1, 0xD0}, 0, 0, 0x5FDCE0E9, 0xA53831E4, 0, 0, 0, 0, true, 0x3831E400, O, 0, O | Z},
                {"D HCONV below 32768", {0xFD, 0x5F, 0xD1, 0xD0}, 0, 0, 0x43FFFFFF, 0xFFFFFFFF, 0, 0, 0, 0, true, 0x8000, O | S, 0x7FFF, 0},
                /* FLOAT-CONR: exponent 0 and other bits set (7.2.5 has it as zero). */
                {"D FCONR of 1 bit", {0xFE, 0x84, 0xD2, 0xD0}, 0x40400000, 0, 0, 0, 0, 1, 0, 0, false, 0, FU, 0, Z},
                {"D FCONV of 1 bit", {0xFD, 0x61, 0xD2, 0xD0}, 0x40400000, 0, 0, 0, 0, 1, 0, 0, false, 0, FU, 0, Z},
                {"F DCONV of 1 bit", {0xFD, 0x5C, 0xD2, 0xD0}, 0x40400000, 0, 0, 0, 0x80000001, 0, 0, 0, false, 0x80000000, FU | S, 0, Z},
                {"D ADD3 of 1 bit", {0xFC, 0x6B, 0xD1, 0xD2, 0xD0}, 0x40400000, 0, 0, 0, 0, 1, 0, 0, false, 0, FU, 0, Z},
                {"D SUB3 of 1 bit", {0xFC, 0x70, 0xD1, 0xD2, 0xD0}, 0x40400000, 0, 0, 0, 0, 1, 0, 0, false, 0x80000000, FU | S, 0, Z},
                /* From a register it goes through the adder first (000037B) and is 0 in the test. */
                {"D TEST of 1 bit in a register", {0x46, 0xD2}, 0x40400000, 0, 0, 0, 0, 1, 0, 0, false, 0x40400000, Z, 0x40400000, Z},
                /* The sign bit of a zero y counts: -pi (ND-500 006135B, 007022B; ND-5000 024750B, 025062B). */
                {"F ATAN2 of -0 and -1", {0xFF, 0x70, 0xD0, 0xD1}, 0x80000000, 0, 0xC0400000, 0, 0, 0, 0, 0, false, 0xC0A487ED, S, 0xC0A487ED, S},
                {"D ATAN2 of -0 and -1", {0xFF, 0x9C, 0xD0, 0xD1}, 0x80000000, 0, 0xC0400000, 0, 0, 0, 0, 0, false, 0xC0A487ED, S, 0xC0A487ED, S},
                /* REM, the quotient goes to A1. 0 by 0 and a too large quotient: 10.33 and 6.5.1 have 0 and FO.
                 * ND-500 002073B, 002074B, 002101B, D 002113B; ND-5000 023216B, 025533B, D 023540B. */
                {"F2 REM of 0 and 0", {0xFE, 0x59, 0xD1, 0xD2, 0xD0}, 0x40400000, 0, 0, 0, 0, 0, 0, 0, false, 0x7FFFFFFF, DZ | Z, 0, DZ | Z},
                {"D2 REM of 0 and 0", {0xFE, 0x5D, 0xD1, 0xD2, 0xD0}, 0x40400000, 0, 0, 0, 0, 0, 0, 0, false, 0x7FFFFFFF, DZ | Z, 0, DZ | Z},
                {"F2 REM, quotient too large", {0xFE, 0x59, 0xD1, 0xD2, 0xD0}, 0x40400000, 0, 0x7FFFFFFF, 0, 0x00400000, 0, 0, 0, false, 0x7FFFFFFF, 0, 0x7FFFFFFF, FO | Z},
                {"D2 COMP with 1 bit", {0x3D, 0xD2}, 0x40400000, 0, 0, 0, 0, 1, 0, 0, false, 0x40400000, FU | S, 0x40400000, Z},
                {"D DIV3 of a small number by 0", {0xFC, 0x7A, 0xD2, 0xD1, 0xD0}, 0x40400000, 0, 0, 0, 1, 0, 0, 0, false, 0x7FFFFFFF, DZ, 0, DZ | Z},
            };
            for (unsigned r = 0u; r < sizeof rows / sizeof rows[0]; r++) {
                build(gen, rows[r].code, sizeof rows[r].code);
                cpu.A[0] = rows[r].a1;
                cpu.E[0] = rows[r].e1;
                cpu.A[1] = rows[r].a2;
                cpu.E[1] = rows[r].e2;
                cpu.A[2] = rows[r].a3;
                cpu.E[2] = rows[r].e3;
                cpu.I[1] = rows[r].i2;
                cpu.I[2] = rows[r].i3;
                step();
                snprintf(name, sizeof name, "%s: %s", kind(gen), rows[r].what);
                check(name, (rows[r].in_i1 ? cpu.I[0] : cpu.A[0]) == (nd500 ? rows[r].result500 : rows[r].result5000) &&
                                (cpu.ST1 & 0x7AE0u) == (nd500 ? rows[r].status500 : rows[r].status5000));
                done();
            }

            /* FLOAT-CONR has its numbers in memory, where D TEST sees them as they are (000036B). */
            {
                static const uint8_t code[] = {0x46, 0xC4, 0x00, 0x00, 0x20, 0x00};
                build(gen, code, sizeof code);
                nd500_bus_write32(&m, 0x2000u, 0u);
                nd500_bus_write32(&m, 0x2004u, 1u);
                step();
                snprintf(name, sizeof name, "%s: D TEST of 1 bit in memory", kind(gen));
                check(name, (cpu.ST1 & 0x7AE0u) == (nd500 ? (uint32_t)FU : (uint32_t)Z));
                done();
            }

            /* SPEC-REG: OTE1:= and OTE2:= that TEMM refuses. Z and S are those of the register that
             * stays, C and O are off (6.5.3.1 has the instruction as a NOOP). */
            static const uint32_t own[3] = {0u, 0x80000000u, 4u};
            static const uint32_t status[3] = {Z, S, 0u};
            for (unsigned r = 0u; r < 6u; r++) {
                const uint8_t code[] = {0xFD, r < 3u ? 0xBB : 0xBC, 0xD1};
                build(gen, code, sizeof code);
                cpu.OTE1 = own[r % 3u];
                cpu.OTE2 = own[r % 3u];
                cpu.TEMM1 = 0u;
                cpu.TEMM2 = 0u;
                cpu.I[1] = 0x40u;
                cpu.ST1 = C | O;
                step();
                snprintf(name, sizeof name, "%s: OTE%u:= refused with %08X in the register", kind(gen), r < 3u ? 1u : 2u,
                         own[r % 3u]);
                check(name, (r < 3u ? cpu.OTE1 : cpu.OTE2) == own[r % 3u] &&
                                (cpu.ST1 & (uint32_t)(Z | C | S | O | TRAP_IOV)) == (status[r % 3u] | (uint32_t)TRAP_IOV));
                done();
            }
        }

        /* SOLO inside an open region: switch error (bit 31) in the ND-500, nothing in the ND-5000. */
        {
            static const uint8_t code[] = {0xFE, 0x00};
            build(gen, code, sizeof code);
            cpu.ST1 = ND500_FLAG_PSD;
            step();
            snprintf(name, sizeof name, "%s: SOLO in an open region, %s", kind(gen), nd500 ? "switch error" : "no trap");
            check(name, ((cpu.ST1 & (uint32_t)TRAP_DE) != 0) == nd500);
            done();
        }
    }

    printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
