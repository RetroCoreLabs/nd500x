/*
 * THA:= and the domain information table.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * ND-05.009.4 EN (ND-500 Reference Manual), section 16.27, about the registers
 * that live in the domain information table (TOS, LL, HL, THA, the trap
 * enables): "Registers residing in the domain information table are modified
 * whenever they are changed. These registers are loaded from the domain
 * information table before execution is started." Table 6 (page 47) puts the
 * trap handler address at 266B = 182 in each 256-byte domain entry.
 *
 * So THA:= must also write DIT[CED] + 266B. The octobus lane (nd100x
 * mfbus_bridge.c) reloads THA from that word on every activation; with only
 * the live register written, a program that set its own trap handler with
 * THA:= (LED-NEW:DOM) lost it at its first monitor call or park and ran on
 * with the header value from the :DOM file.
 */
#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"

extern void nd500_instr_ThaSet(Nd500Cpu*, const Nd500FetchedInstruction*);

static int tests_passed = 0;
static int tests_failed = 0;
#define CHECK(cond, name) do {     if (cond) { printf("  PASS: %s\n", name); tests_passed++; }     else      { printf("  FAIL: %s\n", name); tests_failed++; } } while (0)

#define MEMORY_SIZE (8 * 1024 * 1024)
#define CODE_AT     0x1000u
#define FRAME_B     0x80000u
#define DIT_AT      0x40000u
#define DOMAIN      3u
#define THA_WORD    (DIT_AT + DOMAIN * 256u + 182u)   /* 266B */

/* THA:= b.0x14 - opcode 0xFDCA, operand byte 0x45 = local word at B+0x14. */
static void build(Nd500Machine* m, Nd500Cpu* cpu, uint32_t value, Nd500FetchedInstruction* fi) {
    nd500_bus_write8(m, CODE_AT + 0, 0xFD);
    nd500_bus_write8(m, CODE_AT + 1, 0xCA);
    nd500_bus_write8(m, CODE_AT + 2, 0x45);
    cpu->B = FRAME_B;
    nd500_bus_write32(m, FRAME_B + 0x14, value);
    memset(fi, 0, sizeof(*fi));
    nd500_decode_at(m, CODE_AT, fi);
    cpu->instr_aborted = 0;
}

static void test_writes_dit(Nd500Machine* m, Nd500Cpu* cpu) {
    printf("\nTest 1: THA:= with a domain information table writes DIT[CED]+266B\n");
    Nd500FetchedInstruction fi;
    cpu->DITBASE = DIT_AT;
    cpu->dit_configured = 1;
    cpu->CED = DOMAIN;
    nd500_bus_write32(m, THA_WORD, 0x0806011Cu);       /* the :DOM header value */
    build(m, cpu, 0x08123450u, &fi);
    nd500_instr_ThaSet(cpu, &fi);
    CHECK(cpu->THA == 0x08123450u, "live THA holds the new value");
    CHECK(nd500_bus_read32(m, THA_WORD) == 0x08123450u, "DIT[CED] 266B holds the new value");
    CHECK(nd500_dit_read_tha(cpu, DOMAIN) == 0x08123450u, "a reload from the DIT gives the new value");
    CHECK(nd500_bus_read32(m, DIT_AT + 2u * 256u + 182u) == 0u, "another domain entry is untouched");
}

static void test_no_dit(Nd500Machine* m, Nd500Cpu* cpu) {
    printf("\nTest 2: THA:= with no domain information table writes the register only\n");
    Nd500FetchedInstruction fi;
    cpu->DITBASE = DIT_AT;
    cpu->dit_configured = 0;
    cpu->CED = DOMAIN;
    nd500_bus_write32(m, THA_WORD, 0x11111111u);
    build(m, cpu, 0x08000400u, &fi);
    nd500_instr_ThaSet(cpu, &fi);
    CHECK(cpu->THA == 0x08000400u, "live THA holds the new value");
    CHECK(nd500_bus_read32(m, THA_WORD) == 0x11111111u, "memory at the would-be DIT word is untouched");
}

int main(void) {
    static Nd500Machine m;
    static Nd500Cpu cpu;
    printf("=== THA:= writes the domain information table (ND-05.009.4 16.27) ===\n");
    memset(&m, 0, sizeof(m));
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    test_writes_dit(&m, &cpu);
    test_no_dit(&m, &cpu);
    nd500_machine_free(&m);
    printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}
