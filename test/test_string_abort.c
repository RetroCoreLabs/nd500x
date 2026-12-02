/*
 * test_string_abort.c - a string instruction that page-faults commits nothing
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

/*
 * SMOVE, SFILL, SMATCH and SCOTR each run a loop over string elements and then
 * commit I1/I2 and the status flags. A page fault on an element access aborts
 * the instruction; it is restarted after page-in. The restart only works if
 * the first attempt left I1, I2 and the flags as they were.
 *
 * Reference: $RETROCORE/Emulated.HW/ND/CPU/ND500/Instructions/STRING/Smove.cs
 * lines 105-110 return before the commit, and
 * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.UncaughtFaults.cs
 * (UnwindOnAbortedAccess) unwinds every faulted access to the instruction
 * boundary, which gives SFILL, SMATCH and SCOTR the same behaviour.
 *
 * Measured failure this pins: LED-CONV, by smove at 0x080308D7, 20 bytes, the
 * source page not present. The first attempt committed I1 = I2 = 20, the
 * restart copied nothing, and the file name "DDBTABLES-E" was never built.
 *
 * SLOCA has the same shape with one result, I1 (test_sloca below). SSKIP, SSCAN,
 * SSPAN, SSPAR, SCHPAR, SCOPA, SCOPT, SMOVN and SFILLN follow (nd-lang BUGS.md P16).
 *
 * Each case runs the instruction twice: once with the page missing (nothing
 * may change), once after the page is mapped (the full result must appear).
 * The second half is the control - a guard that simply refused to execute
 * would pass the first half and fail the second.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/cpu/nd500_tlb.h"

extern void nd500_instr_Smove(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Sfill(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Smatch(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Scotr(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Sloca(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Sskip(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Sscan(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Sspan(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Sspar(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Schpar(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Scopa(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Scopt(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Smovn(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);
extern void nd500_instr_Sfilln(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);

static int tests_passed = 0;
static int tests_failed = 0;
#define CHECK(cond, name) do { \
    if (cond) { printf("  PASS: %s\n", (name)); tests_passed++; } \
    else      { printf("  FAIL: %s\n", (name)); tests_failed++; } \
} while (0)

#define MEMORY_SIZE   (4u * 1024u * 1024u)
#define PSTP_AT       0x30000u
#define DITBASE_AT    0x38000u
#define INSTR_PC      0x00002000u

/* One mapped segment for descriptors, destinations and tables, and one
 * segment per case whose PST entry starts as zero (page fault). */
#define SEG_MAPPED    4
#define PSN_MAPPED    30u
#define PFN_MAPPED    0x98u
#define SEG_SMOVE     5
#define PSN_SMOVE     20u
#define PFN_SMOVE     0xA0u
#define SEG_SFILL     6
#define PSN_SFILL     21u
#define PFN_SFILL     0xA1u
#define SEG_SMATCH    7
#define PSN_SMATCH    22u
#define PFN_SMATCH    0xA2u
#define SEG_SCOTR     8
#define PSN_SCOTR     23u
#define PFN_SCOTR     0xA3u
#define SEG_SLOCA     9
#define PSN_SLOCA     24u
#define PFN_SLOCA     0xA4u

/* nd-lang BUGS.md P16: nine more string instructions, one faulting segment each. */
#define SEG_SSKIP     10
#define PSN_SSKIP     25u
#define PFN_SSKIP     0xA5u
#define SEG_SSCAN     11
#define PSN_SSCAN     26u
#define PFN_SSCAN     0xA6u
#define SEG_SSPAN     12
#define PSN_SSPAN     27u
#define PFN_SSPAN     0xA7u
#define SEG_SSPAR     13
#define PSN_SSPAR     28u
#define PFN_SSPAR     0xA8u
#define SEG_SCHPAR    14
#define PSN_SCHPAR    29u
#define PFN_SCHPAR    0xA9u
#define SEG_SCOPA     15
#define PSN_SCOPA     31u
#define PFN_SCOPA     0xAAu
#define SEG_SCOPT     16
#define PSN_SCOPT     32u
#define PFN_SCOPT     0xABu
#define SEG_SMOVN     17
#define PSN_SMOVN     33u
#define PFN_SMOVN     0xACu
#define SEG_SFILLN    18
#define PSN_SFILLN    34u
#define PFN_SFILLN    0xADu

#define TRAPN_PGF     38u    /* 46B */

/* Offsets inside the mapped segment's single page. */
#define OFF_DESC_A    0x010u
#define OFF_DESC_B    0x020u
#define OFF_DEST      0x100u
#define OFF_SUBSTR    0x180u
#define OFF_SOURCE1   0x1C0u
#define OFF_TABLE     0x400u   /* 256-byte translation table */
#define OFF_TABLE2    0x500u   /* second table: 0xFF everywhere but 'X' (SSPAN) */

#define OFF_IN_FAULT  0x042u   /* where the data sits in the faulting segment */
#define MARKER        0xEEu

static int sink_calls = 0;
static uint16_t sink_last_trap = 0xFFFFu;

static int recording_sink(void *ctx, uint16_t trap_number,
                          uint32_t trapping_pc, uint32_t trap_address)
{
    (void)ctx;
    (void)trapping_pc;
    (void)trap_address;
    sink_calls++;
    sink_last_trap = trap_number;
    return 0;
}

static void put_be16(Nd500Machine *m, uint32_t addr, uint32_t value)
{
    nd500_bus_write8(m, addr, (uint8_t)((value >> 8u) & 0xFFu));
    nd500_bus_write8(m, addr + 1u, (uint8_t)(value & 0xFFu));
}

static void put_be32(Nd500Machine *m, uint32_t addr, uint32_t value)
{
    for (uint32_t i = 0; i < 4u; i++)
    {
        nd500_bus_write8(m, addr + i, (uint8_t)((value >> (24u - (i * 8u))) & 0xFFu));
    }
}

static void set_data_cap(Nd500Machine *m, int segment, uint32_t cap)
{
    put_be16(m, DITBASE_AT + 64u + ((uint32_t)segment * 2u), cap);
}

static void set_pst(Nd500Machine *m, uint32_t psn, uint32_t mode, uint32_t pfn)
{
    put_be32(m, PSTP_AT + (psn * 4u), (mode << 30u) | pfn);
}

static uint32_t seg_addr(int segment, uint32_t offset)
{
    return ((uint32_t)segment << SGSHIFT) | offset;
}

static uint32_t phys(uint32_t pfn, uint32_t offset)
{
    return (pfn << PGSHIFT) + offset;
}

static void put_bytes(Nd500Machine *m, uint32_t addr, const char *text, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        nd500_bus_write8(m, addr + i, (uint8_t)text[i]);
    }
}

static void fill_bytes(Nd500Machine *m, uint32_t addr, uint8_t value, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        nd500_bus_write8(m, addr + i, value);
    }
}

static bool bytes_equal(Nd500Machine *m, uint32_t addr, const char *text, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (nd500_bus_read8(m, addr + i) != (uint8_t)text[i])
        {
            return false;
        }
    }
    return true;
}

static bool bytes_all(Nd500Machine *m, uint32_t addr, uint8_t value, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (nd500_bus_read8(m, addr + i) != value)
        {
            return false;
        }
    }
    return true;
}

/* A string descriptor: element count, then the address of element 0. */
static void put_descriptor(Nd500Machine *m, uint32_t offset, uint32_t count, uint32_t address)
{
    put_be32(m, phys(PFN_MAPPED, offset), count);
    put_be32(m, phys(PFN_MAPPED, offset) + 4u, address);
}

/* "A new instruction at INSTR_PC, nothing pending." */
static void new_instruction(Nd500Machine *m, Nd500Cpu *cpu)
{
    nd500_trap_clear();
    nd500_mmu_tlb_flush(cpu->machine->share, cpu->tlb);
    nd500_set_in_trap_handler(cpu, false);
    cpu->trap_dispatch_pending = 0;
    cpu->instr_aborted = 0;
    cpu->PC = INSTR_PC;
    cpu->cur_instr_pc = INSTR_PC;
    cpu->THA = 0;
    m->run_flag = 1;
    m->stop_reason = STOP_NONE;
    sink_calls = 0;
    sink_last_trap = 0xFFFFu;
}

static void make_fi(Nd500FetchedInstruction *fi, uint8_t operand_count)
{
    memset(fi, 0, sizeof(*fi));
    fi->address = INSTR_PC;
    fi->operand_count = operand_count;
    fi->data_type = ND500_DTYPE_BYTE;
    fi->target_register = 1;
}

static bool flag_set(const Nd500Cpu *cpu, uint32_t flag)
{
    return (cpu->ST1 & flag) != 0u;
}

/* ---- SMOVE --------------------------------------------------------------- */
static void test_smove(Nd500Machine *m, Nd500Cpu *cpu)
{
    static const char NAME[] = "DDBTABLES-E     :VTM";
    const uint32_t count = 20u;
    Nd500FetchedInstruction fi;

    printf("SMOVE: source page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SMOVE, OFF_IN_FAULT));
    put_descriptor(m, OFF_DESC_B, count, seg_addr(SEG_MAPPED, OFF_DEST));
    fill_bytes(m, phys(PFN_MAPPED, OFF_DEST), MARKER, count);
    make_fi(&fi, 2);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    fi.operands[1].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_B);

    new_instruction(m, cpu);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    nd500_set_flag(cpu, ND500_FLAG_K);
    nd500_set_flag(cpu, ND500_FLAG_Z);
    uint32_t st1_before = cpu->ST1;
    nd500_instr_Smove(cpu, &fi);
    printf("  faulted: sink_calls=%d trap=%u I1=%u I2=%u ST1=0x%08X (before 0x%08X)\n",
           sink_calls, (unsigned)sink_last_trap, (unsigned)cpu->I[0], (unsigned)cpu->I[1],
           (unsigned)cpu->ST1, (unsigned)st1_before);
    CHECK(sink_calls == 1 && sink_last_trap == TRAPN_PGF, "the fault is reported once, trap 46B");
    CHECK(cpu->I[0] == 0u && cpu->I[1] == 0u, "I1 and I2 are left at 0");
    CHECK(cpu->ST1 == st1_before, "the status flags are left alone");
    CHECK(bytes_all(m, phys(PFN_MAPPED, OFF_DEST), MARKER, count), "the destination is untouched");

    /* Page-in, then the restart. */
    put_bytes(m, phys(PFN_SMOVE, OFF_IN_FAULT), NAME, count);
    set_pst(m, PSN_SMOVE, PS_AZI, PFN_SMOVE);
    new_instruction(m, cpu);
    nd500_instr_Smove(cpu, &fi);
    printf("  restart: sink_calls=%d I1=%u I2=%u K=%d Z=%d\n", sink_calls,
           (unsigned)cpu->I[0], (unsigned)cpu->I[1],
           (int)flag_set(cpu, ND500_FLAG_K), (int)flag_set(cpu, ND500_FLAG_Z));
    CHECK(sink_calls == 0, "the restart does not fault");
    CHECK(bytes_equal(m, phys(PFN_MAPPED, OFF_DEST), NAME, count),
          "the restart copies all 20 bytes");
    CHECK(cpu->I[0] == count && cpu->I[1] == count, "I1 and I2 end at 20");
    CHECK(!flag_set(cpu, ND500_FLAG_K) && !flag_set(cpu, ND500_FLAG_Z),
          "source exhausted: K=0, Z=0");
}

/* ---- SFILL --------------------------------------------------------------- */
static void test_sfill(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 12u;
    const uint8_t fill = 0x41u;
    Nd500FetchedInstruction fi;

    printf("SFILL: destination page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SFILL, OFF_IN_FAULT));
    make_fi(&fi, 1);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);

    new_instruction(m, cpu);
    cpu->I[0] = fill;      /* by sfill with register 1: the fill value */
    cpu->I[1] = 0;
    nd500_clear_flag(cpu, ND500_FLAG_K);
    nd500_set_flag(cpu, ND500_FLAG_Z);
    uint32_t st1_before = cpu->ST1;
    nd500_instr_Sfill(cpu, &fi);
    printf("  faulted: sink_calls=%d trap=%u I2=%u ST1=0x%08X (before 0x%08X)\n", sink_calls,
           (unsigned)sink_last_trap, (unsigned)cpu->I[1], (unsigned)cpu->ST1,
           (unsigned)st1_before);
    CHECK(sink_calls == 1 && sink_last_trap == TRAPN_PGF, "the fault is reported once, trap 46B");
    CHECK(cpu->I[1] == 0u, "I2 is left at 0");
    CHECK(cpu->ST1 == st1_before, "the status flags are left alone");

    fill_bytes(m, phys(PFN_SFILL, OFF_IN_FAULT), MARKER, count);
    set_pst(m, PSN_SFILL, PS_AZI, PFN_SFILL);
    new_instruction(m, cpu);
    nd500_instr_Sfill(cpu, &fi);
    printf("  restart: sink_calls=%d I2=%u K=%d\n", sink_calls, (unsigned)cpu->I[1],
           (int)flag_set(cpu, ND500_FLAG_K));
    CHECK(sink_calls == 0, "the restart does not fault");
    CHECK(bytes_all(m, phys(PFN_SFILL, OFF_IN_FAULT), fill, count),
          "the restart fills all 12 bytes");
    CHECK(cpu->I[1] == count, "I2 ends at 12");
    CHECK(flag_set(cpu, ND500_FLAG_K), "destination full: K=1");
}

/* ---- SMATCH -------------------------------------------------------------- */
static void test_smatch(Nd500Machine *m, Nd500Cpu *cpu)
{
    static const char TEXT[] = "xxABxxxx";
    const uint32_t count = 8u;
    Nd500FetchedInstruction fi;

    printf("SMATCH: searched string's page not present\n");
    put_bytes(m, phys(PFN_MAPPED, OFF_SUBSTR), "AB", 2u);
    put_descriptor(m, OFF_DESC_A, 2u, seg_addr(SEG_MAPPED, OFF_SUBSTR));
    put_descriptor(m, OFF_DESC_B, count, seg_addr(SEG_SMATCH, OFF_IN_FAULT));
    make_fi(&fi, 2);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    fi.operands[1].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_B);

    new_instruction(m, cpu);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    nd500_set_flag(cpu, ND500_FLAG_K);
    nd500_set_flag(cpu, ND500_FLAG_Z);
    uint32_t st1_before = cpu->ST1;
    nd500_instr_Smatch(cpu, &fi);
    printf("  faulted: sink_calls=%d trap=%u I2=%u ST1=0x%08X (before 0x%08X)\n", sink_calls,
           (unsigned)sink_last_trap, (unsigned)cpu->I[1], (unsigned)cpu->ST1,
           (unsigned)st1_before);
    CHECK(sink_calls == 1 && sink_last_trap == TRAPN_PGF, "the fault is reported once, trap 46B");
    CHECK(cpu->I[1] == 0u, "I2 is left at 0, not moved to the end of the string");
    CHECK(cpu->ST1 == st1_before, "the status flags are left alone");

    put_bytes(m, phys(PFN_SMATCH, OFF_IN_FAULT), TEXT, count);
    set_pst(m, PSN_SMATCH, PS_AZI, PFN_SMATCH);
    new_instruction(m, cpu);
    nd500_instr_Smatch(cpu, &fi);
    printf("  restart: sink_calls=%d I2=%u Z=%d\n", sink_calls, (unsigned)cpu->I[1],
           (int)flag_set(cpu, ND500_FLAG_Z));
    CHECK(sink_calls == 0, "the restart does not fault");
    CHECK(cpu->I[1] == 2u && flag_set(cpu, ND500_FLAG_Z), "the restart finds AB at index 2, Z=1");
}

/* ---- SCOTR --------------------------------------------------------------- */
static void test_scotr(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 3u;
    Nd500FetchedInstruction fi;

    printf("SCOTR: second string's page not present\n");
    for (uint32_t i = 0; i < 256u; i++)
    {
        nd500_bus_write8(m, phys(PFN_MAPPED, OFF_TABLE) + i, (uint8_t)i);   /* identity */
    }
    put_bytes(m, phys(PFN_MAPPED, OFF_SOURCE1), "ABC", count);
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_MAPPED, OFF_SOURCE1));
    put_descriptor(m, OFF_DESC_B, count, seg_addr(SEG_SCOTR, OFF_IN_FAULT));
    make_fi(&fi, 3);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    fi.operands[1].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_B);
    fi.operands[2].effective_address = seg_addr(SEG_MAPPED, OFF_TABLE);

    new_instruction(m, cpu);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    nd500_clear_flag(cpu, ND500_FLAG_K);
    nd500_set_flag(cpu, ND500_FLAG_Z);
    uint32_t st1_before = cpu->ST1;
    nd500_instr_Scotr(cpu, &fi);
    printf("  faulted: sink_calls=%d trap=%u I1=%u I2=%u ST1=0x%08X (before 0x%08X)\n",
           sink_calls, (unsigned)sink_last_trap, (unsigned)cpu->I[0], (unsigned)cpu->I[1],
           (unsigned)cpu->ST1, (unsigned)st1_before);
    CHECK(sink_calls == 1 && sink_last_trap == TRAPN_PGF, "the fault is reported once, trap 46B");
    CHECK(cpu->I[0] == 0u && cpu->I[1] == 0u, "I1 and I2 are left at 0");
    CHECK(cpu->ST1 == st1_before, "the status flags are left alone (no false 'different')");

    put_bytes(m, phys(PFN_SCOTR, OFF_IN_FAULT), "ABC", count);
    set_pst(m, PSN_SCOTR, PS_AZI, PFN_SCOTR);
    new_instruction(m, cpu);
    nd500_instr_Scotr(cpu, &fi);
    printf("  restart: sink_calls=%d I1=%u I2=%u K=%d Z=%d\n", sink_calls,
           (unsigned)cpu->I[0], (unsigned)cpu->I[1],
           (int)flag_set(cpu, ND500_FLAG_K), (int)flag_set(cpu, ND500_FLAG_Z));
    CHECK(sink_calls == 0, "the restart does not fault");
    CHECK(cpu->I[0] == count && cpu->I[1] == count, "I1 and I2 end at 3");
    CHECK(!flag_set(cpu, ND500_FLAG_K) && flag_set(cpu, ND500_FLAG_Z),
          "equal strings: K=0, Z=1");
}

/* ---- SLOCA --------------------------------------------------------------- */
/* SLOCA's one result is I1. ND-05.009.4 section 4 (trap timing "During", the page
 * fault row): an instruction with one destination operand has not stored a result
 * when it traps, and a string instruction is restarted after the page-in. Measured
 * failure this pins: COBOL-85 K01's run-time looks for LF (12B) in a record read
 * from a file connected as a segment, "by sloca b.210B,$12B" at 0x08001EE5 of CIO1
 * (nd-lang BUGS.md P15). On SINTRAN III (nd100x) the segment's page was not in memory:
 * the first attempt ran on over 49 unreadable bytes and set I1 = 49, the restart
 * found nothing, and the whole file came back as one record. */
static void test_sloca(Nd500Machine *m, Nd500Cpu *cpu)
{
    static const char TEXT[] = "\r\nFIRST LINE\r\n";
    const uint32_t count = 14u;
    Nd500FetchedInstruction fi;

    printf("SLOCA: searched string's page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SLOCA, OFF_IN_FAULT));
    make_fi(&fi, 2);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    fi.operands[1].mode = ND500_ADDR_CONSTANT_SHORT;   /* $12B, as in the program */
    fi.operands[1].address_code = 0x0Au;                /* LF, 12B */

    new_instruction(m, cpu);
    cpu->I[0] = 0;
    nd500_set_flag(cpu, ND500_FLAG_Z);
    uint32_t st1_before = cpu->ST1;
    nd500_instr_Sloca(cpu, &fi);
    printf("  faulted: sink_calls=%d trap=%u I1=%u ST1=0x%08X (before 0x%08X)\n", sink_calls,
           (unsigned)sink_last_trap, (unsigned)cpu->I[0], (unsigned)cpu->ST1,
           (unsigned)st1_before);
    CHECK(sink_calls == 1 && sink_last_trap == TRAPN_PGF, "the fault is reported once, trap 46B");
    CHECK(cpu->I[0] == 0u, "I1 is left at 0, not moved to the end of the string");
    CHECK(cpu->ST1 == st1_before, "the status flags are left alone");

    put_bytes(m, phys(PFN_SLOCA, OFF_IN_FAULT), TEXT, count);
    set_pst(m, PSN_SLOCA, PS_AZI, PFN_SLOCA);
    new_instruction(m, cpu);
    nd500_instr_Sloca(cpu, &fi);
    printf("  restart: sink_calls=%d I1=%u Z=%d\n", sink_calls, (unsigned)cpu->I[0],
           (int)flag_set(cpu, ND500_FLAG_Z));
    CHECK(sink_calls == 0, "the restart does not fault");
    CHECK(cpu->I[0] == 1u && flag_set(cpu, ND500_FLAG_Z), "the restart finds LF at index 1, Z=1");
}

/* ---- nd-lang BUGS.md P16: SSKIP .. SFILLN ------------------------------- */
/* ND-05.009.4 section 4, trap timing "During" (page fault): string instructions
 * are partly executed when they trap and are restarted; an instruction with one
 * destination has not stored its result, and "if the instruction is to be
 * restarted, the trap handler should not modify the saved register block". The
 * emulator has no part-done state (PD bit and microprogram scratch registers), so
 * the restart runs the instruction again from the I1/I2 it started with; for
 * that, the first attempt must leave I1, I2 and the status flags as they were.
 * Each case is set up so that, without the guard, the loop runs on over the
 * failed reads (they read as 0) and moves I1/I2 or changes the flags. */

typedef void (*instr_fn)(Nd500Cpu *cpu, const Nd500FetchedInstruction *fi);

static void set_const(Nd500OperandDecoded *op, int value)
{
    op->mode = ND500_ADDR_CONSTANT_SHORT;   /* 6-bit signed: -32 .. 31 */
    op->address_code = (uint8_t)((unsigned)value & 0x3Fu);
}

/* Runs fi with the page missing and checks that nothing was stored. */
static void fault_phase(Nd500Machine *m, Nd500Cpu *cpu, instr_fn fn,
                        const Nd500FetchedInstruction *fi, uint32_t set_flags)
{
    new_instruction(m, cpu);
    cpu->ST1 &= ~(uint32_t)(ND500_FLAG_K | ND500_FLAG_Z | ND500_FLAG_S);
    cpu->ST1 |= set_flags;
    uint32_t i1 = cpu->I[0];
    uint32_t i2 = cpu->I[1];
    uint32_t st1_before = cpu->ST1;
    fn(cpu, fi);
    printf("  faulted: sink_calls=%d trap=%u I1=%u I2=%u ST1=0x%08X (before 0x%08X)\n",
           sink_calls, (unsigned)sink_last_trap, (unsigned)cpu->I[0], (unsigned)cpu->I[1],
           (unsigned)cpu->ST1, (unsigned)st1_before);
    CHECK(sink_calls == 1 && sink_last_trap == TRAPN_PGF, "the fault is reported once, trap 46B");
    CHECK(cpu->I[0] == i1 && cpu->I[1] == i2, "I1 and I2 are left as they were");
    CHECK(cpu->ST1 == st1_before, "the status flags are left alone");
}

/* Maps the page and runs fi again: the restart. */
static void restart_phase(Nd500Machine *m, Nd500Cpu *cpu, instr_fn fn,
                          const Nd500FetchedInstruction *fi, uint32_t psn, uint32_t pfn)
{
    set_pst(m, psn, PS_AZI, pfn);
    new_instruction(m, cpu);
    fn(cpu, fi);
    printf("  restart: sink_calls=%d I1=%u I2=%u K=%d Z=%d S=%d\n", sink_calls,
           (unsigned)cpu->I[0], (unsigned)cpu->I[1], (int)flag_set(cpu, ND500_FLAG_K),
           (int)flag_set(cpu, ND500_FLAG_Z), (int)flag_set(cpu, ND500_FLAG_S));
    CHECK(sink_calls == 0, "the restart does not fault");
}

static void identity_table(Nd500Machine *m)
{
    for (uint32_t i = 0; i < 256u; i++)
    {
        nd500_bus_write8(m, phys(PFN_MAPPED, OFF_TABLE) + i, (uint8_t)i);
    }
}

/* SSKIP (14.14): skips bytes equal to <test>. Test 0: the failed reads (0) all
 * match and, without the guard, I1 ends at the element count. */
static void test_sskip(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 6u;
    Nd500FetchedInstruction fi;

    printf("SSKIP: source page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SSKIP, OFF_IN_FAULT));
    make_fi(&fi, 2);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    set_const(&fi.operands[1], 0);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Sskip, &fi, ND500_FLAG_K);

    put_bytes(m, phys(PFN_SSKIP, OFF_IN_FAULT), "\0\0\0ABC", count);
    restart_phase(m, cpu, nd500_instr_Sskip, &fi, PSN_SSKIP, PFN_SSKIP);
    CHECK(cpu->I[0] == 3u, "the restart stops at the first byte that is not 0, index 3");
}

/* SSCAN (14.16): scans while tr(byte) AND mask = 0. Identity table, mask 0E0H:
 * the failed reads give 0 and, without the guard, I1 ends at the count. */
static void test_sscan(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 5u;
    Nd500FetchedInstruction fi;

    printf("SSCAN: source page not present\n");
    identity_table(m);
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SSCAN, OFF_IN_FAULT));
    make_fi(&fi, 3);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    set_const(&fi.operands[1], -32);   /* 0E0H */
    fi.operands[2].effective_address = seg_addr(SEG_MAPPED, OFF_TABLE);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Sscan, &fi, ND500_FLAG_K | ND500_FLAG_S);

    put_bytes(m, phys(PFN_SSCAN, OFF_IN_FAULT), "\x01\x02\x80\x03\x04", count);
    restart_phase(m, cpu, nd500_instr_Sscan, &fi, PSN_SSCAN, PFN_SSCAN);
    CHECK(cpu->I[0] == 2u && !flag_set(cpu, ND500_FLAG_Z),
          "the restart finds 80H at index 2, Z=0");
}

/* SSPAN (14.17): spans while tr(byte) AND mask is not 0. The table gives 0FFH for
 * every byte but 'X', so the failed reads (0) span and, without the guard, I1 ends
 * at the count. */
static void test_sspan(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 5u;
    Nd500FetchedInstruction fi;

    printf("SSPAN: source page not present\n");
    fill_bytes(m, phys(PFN_MAPPED, OFF_TABLE2), 0xFFu, 256u);
    nd500_bus_write8(m, phys(PFN_MAPPED, OFF_TABLE2) + (uint32_t)'X', 0u);
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SSPAN, OFF_IN_FAULT));
    make_fi(&fi, 3);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    set_const(&fi.operands[1], -1);    /* 0FFH */
    fi.operands[2].effective_address = seg_addr(SEG_MAPPED, OFF_TABLE2);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Sspan, &fi, ND500_FLAG_K);

    put_bytes(m, phys(PFN_SSPAN, OFF_IN_FAULT), "abXcd", count);
    restart_phase(m, cpu, nd500_instr_Sspan, &fi, PSN_SSPAN, PFN_SSPAN);
    CHECK(cpu->I[0] == 2u && flag_set(cpu, ND500_FLAG_Z), "the restart stops at 'X', index 2, Z=1");
}

/* SSPAR (14.19): sets bit 7 of every byte from I1 to the end, K=1. */
static void test_sspar(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 3u;
    Nd500FetchedInstruction fi;

    printf("SSPAR: string page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SSPAR, OFF_IN_FAULT));
    make_fi(&fi, 2);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    set_const(&fi.operands[1], 2);     /* even parity */
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Sspar, &fi, ND500_FLAG_Z);

    put_bytes(m, phys(PFN_SSPAR, OFF_IN_FAULT), "ABC", count);
    restart_phase(m, cpu, nd500_instr_Sspar, &fi, PSN_SSPAR, PFN_SSPAR);
    /* 'A' 41H and 'B' 42H have two 1-bits (bit 7 stays 0), 'C' 43H three (0C3H). */
    CHECK(bytes_equal(m, phys(PFN_SSPAR, OFF_IN_FAULT), "AB\xC3", count),
          "the restart sets even parity in all 3 bytes");
    CHECK(cpu->I[0] == count && flag_set(cpu, ND500_FLAG_K), "I1 ends at 3, K=1");
}

/* SCHPAR (14.20): mode 0, bit 7 must be clear. The failed reads (0) pass and,
 * without the guard, I1 ends at the count. */
static void test_schpar(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 4u;
    Nd500FetchedInstruction fi;

    printf("SCHPAR: string page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SCHPAR, OFF_IN_FAULT));
    make_fi(&fi, 2);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    set_const(&fi.operands[1], 0);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Schpar, &fi, ND500_FLAG_Z | ND500_FLAG_K);

    put_bytes(m, phys(PFN_SCHPAR, OFF_IN_FAULT), "AB\xC1" "D", count);
    restart_phase(m, cpu, nd500_instr_Schpar, &fi, PSN_SCHPAR, PFN_SCHPAR);
    CHECK(cpu->I[0] == 2u && flag_set(cpu, ND500_FLAG_Z),
          "the restart stops at the byte with bit 7 set, index 2, Z=1");
}

/* SCOPA (14.12): source-1 three zero bytes (mapped), source-2 in the missing
 * page. The failed reads (0) compare equal and, without the guard, I1 and I2
 * end at 3 with Z=1. */
static void test_scopa(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 3u;
    Nd500FetchedInstruction fi;

    printf("SCOPA: second string's page not present\n");
    fill_bytes(m, phys(PFN_MAPPED, OFF_SOURCE1), 0u, count);
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_MAPPED, OFF_SOURCE1));
    put_descriptor(m, OFF_DESC_B, count, seg_addr(SEG_SCOPA, OFF_IN_FAULT));
    make_fi(&fi, 3);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    fi.operands[1].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_B);
    set_const(&fi.operands[2], 31);    /* pad 37B; a 6-bit constant is -32 .. 31 */
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Scopa, &fi, ND500_FLAG_K);

    put_bytes(m, phys(PFN_SCOPA, OFF_IN_FAULT), "\0\0X", count);
    restart_phase(m, cpu, nd500_instr_Scopa, &fi, PSN_SCOPA, PFN_SCOPA);
    CHECK(cpu->I[0] == 2u && cpu->I[1] == 2u, "the restart stops at the differing bytes, index 2");
    CHECK(flag_set(cpu, ND500_FLAG_K) && !flag_set(cpu, ND500_FLAG_Z) && flag_set(cpu, ND500_FLAG_S),
          "smaller byte in source-1: K=1 Z=0 S=1");
}

/* SCOPT (14.13): as SCOPA, through the identity table. */
static void test_scopt(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 3u;
    Nd500FetchedInstruction fi;

    printf("SCOPT: second string's page not present\n");
    identity_table(m);
    fill_bytes(m, phys(PFN_MAPPED, OFF_SOURCE1), 0u, count);
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_MAPPED, OFF_SOURCE1));
    put_descriptor(m, OFF_DESC_B, count, seg_addr(SEG_SCOPT, OFF_IN_FAULT));
    make_fi(&fi, 4);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    fi.operands[1].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_B);
    fi.operands[2].effective_address = seg_addr(SEG_MAPPED, OFF_TABLE);
    set_const(&fi.operands[3], 31);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Scopt, &fi, ND500_FLAG_K);

    put_bytes(m, phys(PFN_SCOPT, OFF_IN_FAULT), "\0\0X", count);
    restart_phase(m, cpu, nd500_instr_Scopt, &fi, PSN_SCOPT, PFN_SCOPT);
    CHECK(cpu->I[0] == 2u && cpu->I[1] == 2u, "the restart stops at the differing bytes, index 2");
    CHECK(flag_set(cpu, ND500_FLAG_K) && !flag_set(cpu, ND500_FLAG_Z) && flag_set(cpu, ND500_FLAG_S),
          "smaller byte in source-1: K=1 Z=0 S=1");
}

/* SMOVN (14.7): 5 of 8 bytes from the missing page to a mapped destination.
 * Without the guard the failed reads are stored as zeros in the destination
 * and I1, I2 end at 5. */
static void test_smovn(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 8u;
    Nd500FetchedInstruction fi;

    printf("SMOVN: source page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SMOVN, OFF_IN_FAULT));
    put_descriptor(m, OFF_DESC_B, count, seg_addr(SEG_MAPPED, OFF_DEST));
    fill_bytes(m, phys(PFN_MAPPED, OFF_DEST), MARKER, count);
    make_fi(&fi, 3);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    fi.operands[1].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_B);
    set_const(&fi.operands[2], 5);
    cpu->I[0] = 0;
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Smovn, &fi, ND500_FLAG_K);
    CHECK(bytes_all(m, phys(PFN_MAPPED, OFF_DEST), MARKER, count), "the destination is untouched");

    put_bytes(m, phys(PFN_SMOVN, OFF_IN_FAULT), "HELLOxyz", count);
    restart_phase(m, cpu, nd500_instr_Smovn, &fi, PSN_SMOVN, PFN_SMOVN);
    CHECK(bytes_equal(m, phys(PFN_MAPPED, OFF_DEST), "HELLO", 5u) &&
              bytes_all(m, phys(PFN_MAPPED, OFF_DEST) + 5u, MARKER, 3u),
          "the restart moves exactly 5 bytes");
    CHECK(cpu->I[0] == 5u && cpu->I[1] == 5u, "I1 and I2 end at 5");
    CHECK(!flag_set(cpu, ND500_FLAG_K) && flag_set(cpu, ND500_FLAG_Z), "m items moved: K=0 Z=1");
}

/* SFILLN (14.9): fill 5 of 12 bytes in the missing page. Without the guard I2
 * ends at 5 and the flags are set as for "m elements filled". */
static void test_sfilln(Nd500Machine *m, Nd500Cpu *cpu)
{
    const uint32_t count = 12u;
    const uint8_t fill = 0x41u;
    Nd500FetchedInstruction fi;

    printf("SFILLN: destination page not present\n");
    put_descriptor(m, OFF_DESC_A, count, seg_addr(SEG_SFILLN, OFF_IN_FAULT));
    make_fi(&fi, 2);
    fi.operands[0].effective_address = seg_addr(SEG_MAPPED, OFF_DESC_A);
    set_const(&fi.operands[1], 5);
    cpu->I[0] = fill;      /* by1 sfilln: register 1 holds the fill value */
    cpu->I[1] = 0;
    fault_phase(m, cpu, nd500_instr_Sfilln, &fi, ND500_FLAG_K | ND500_FLAG_S);

    fill_bytes(m, phys(PFN_SFILLN, OFF_IN_FAULT), MARKER, count);
    restart_phase(m, cpu, nd500_instr_Sfilln, &fi, PSN_SFILLN, PFN_SFILLN);
    CHECK(bytes_all(m, phys(PFN_SFILLN, OFF_IN_FAULT), fill, 5u) &&
              bytes_all(m, phys(PFN_SFILLN, OFF_IN_FAULT) + 5u, MARKER, 7u),
          "the restart fills exactly 5 bytes");
    CHECK(cpu->I[1] == 5u, "I2 ends at 5");
    CHECK(!flag_set(cpu, ND500_FLAG_K) && flag_set(cpu, ND500_FLAG_Z), "m elements filled: K=0 Z=1");
}

int main(void)
{
    Nd500Machine m;
    Nd500Cpu cpu;

    printf("=== string instruction abort ===\n");

    memset(&m, 0, sizeof(m));
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    nd500_cpu_reset(&cpu);
    m.cpu = &cpu;

    cpu.PSTP = PSTP_AT;
    cpu.DITBASE = DITBASE_AT;
    cpu.dit_configured = 1;
    cpu.CED = 0;
    cpu.CAD = 0;

    set_data_cap(&m, SEG_MAPPED, DC_WRP | PSN_MAPPED);
    set_pst(&m, PSN_MAPPED, PS_AZI, PFN_MAPPED);

    set_data_cap(&m, SEG_SMOVE, DC_WRP | PSN_SMOVE);
    set_data_cap(&m, SEG_SFILL, DC_WRP | PSN_SFILL);
    set_data_cap(&m, SEG_SMATCH, DC_WRP | PSN_SMATCH);
    set_data_cap(&m, SEG_SCOTR, DC_WRP | PSN_SCOTR);
    set_data_cap(&m, SEG_SLOCA, DC_WRP | PSN_SLOCA);
    set_pst(&m, PSN_SMOVE, PS_AZI, 0u);     /* zero entry: page fault */
    set_pst(&m, PSN_SFILL, PS_AZI, 0u);
    set_pst(&m, PSN_SMATCH, PS_AZI, 0u);
    set_pst(&m, PSN_SCOTR, PS_AZI, 0u);
    set_pst(&m, PSN_SLOCA, PS_AZI, 0u);
    {
        static const int segs[] = {SEG_SSKIP, SEG_SSCAN, SEG_SSPAN, SEG_SSPAR, SEG_SCHPAR,
                                   SEG_SCOPA, SEG_SCOPT, SEG_SMOVN, SEG_SFILLN};
        static const uint32_t psns[] = {PSN_SSKIP, PSN_SSCAN, PSN_SSPAN, PSN_SSPAR, PSN_SCHPAR,
                                        PSN_SCOPA, PSN_SCOPT, PSN_SMOVN, PSN_SFILLN};
        for (size_t i = 0; i < sizeof(segs) / sizeof(segs[0]); i++)
        {
            set_data_cap(&m, segs[i], DC_WRP | psns[i]);
            set_pst(&m, psns[i], PS_AZI, 0u);   /* zero entry: page fault */
        }
    }

    /* Allocate the CPU's own table storage, the way the other MMU tests do. */
    nd500_mmu_set_pst_entry(&cpu, 100, PS_AZI, 0x1234);

    nd500_mmu_enable(&cpu);
    m.mmu_enabled = 1;

    (void)nd500_cpu_set_trap_sink(&cpu, recording_sink, NULL);

    test_smove(&m, &cpu);
    test_sfill(&m, &cpu);
    test_smatch(&m, &cpu);
    test_scotr(&m, &cpu);
    test_sloca(&m, &cpu);
    test_sskip(&m, &cpu);
    test_sscan(&m, &cpu);
    test_sspan(&m, &cpu);
    test_sspar(&m, &cpu);
    test_schpar(&m, &cpu);
    test_scopa(&m, &cpu);
    test_scopt(&m, &cpu);
    test_smovn(&m, &cpu);
    test_sfilln(&m, &cpu);

    (void)nd500_cpu_set_trap_sink(&cpu, NULL, NULL);
    printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    nd500_machine_free(&m);
    return tests_failed == 0 ? 0 : 1;
}
