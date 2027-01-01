/*
 * Sloca.c - ND-500 Sloca instruction (SYSTEM class)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include "cpu_protos.h"
#include "instructions_protos.h"
#include "machine_protos.h"
#include "instruction_helpers.h"
#include <stdio.h>

/**
 * Sloca instruction - SYSTEM class (STRING operation)
 *
 * SLOCA - String Locate Element
 *
 * Format: t SLOCA <source/r/t/I1=>, <test/r/BI,BY>
 *
 * Assembly:
 *   BI SLOCA (string locate bit)             Hex 0xFDAF
 *   BY SLOCA (string locate byte)            Hex 0xFDB0
 *
 * Operation:
 *   while not end of string and S(I1) <> <test> do
 *     I1 + 1 -> I1
 *   enddo
 *   if S(I1) >> <test> then 0 -> S else 1 -> S endif
 *
 * Description:
 *   Elements are skipped in the <source> string until an element
 *   equal to the <test> operand is found or the end of the string
 *   is reached. The S bit is set to 1 if the end of the string
 *   is reached, otherwise it is set to 0.
 *
 *   EMULATOR NOTE: String descriptor operations require string descriptor
 *   infrastructure. This is a basic implementation that treats the source
 *   as a simple memory buffer.
 *
 * Trap conditions: Addressing traps, Descriptor range (DR)
 *
 * Terminating conditions:
 *   - outside source: K=0 Z=0 I1 unmodified, DR trap condition
 *   - matching element: K=0 Z=1 I1 := matching element
 *   - source empty: K=0 Z=0 I1 := next element
 *
 * Reference: ND-500 Reference Manual, Chapter 14.15
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/SYSTEM/Sloca.cs
 */
void nd500_instr_Sloca(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Validate operand count (like C# lines 54-58) */
    if (fi->operand_count != 2) {
        printf("[ERROR] SLOCA at PC=0x%08X: Expected 2 operands, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Operand 0 IS the string descriptor, in place - its effective address is the
     * descriptor address, exactly as Smove/Sfill take it. This routine used to
     * read a VALUE from operand 0 (dereferencing the descriptor's first word) and
     * treat that as the descriptor address, which is wrong: with the descriptor
     * {count=7, base=0xB0001D3C} sitting in frame slot b.0x14, it took the count 7
     * as the descriptor address and read garbage. Operand 1 is the test value. */
    uint32_t desc_address = fi->operands[0].effective_address;
    uint32_t test_value = (uint32_t)nd500_read_operand_value(cpu, &fi->operands[1], fi->data_type);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Load string descriptor from memory.
     *
     * The field order is [element_count(32)] [base_address(32)] - word0 is the
     * COUNT, word1 is the BASE. This routine had it BACKWARDS (base first), so it
     * searched from the count value as if it were an address: with a real
     * descriptor {count=7, base=0xB0001D3C} it read base=7 and took a protect
     * violation at vaddr=0x00000007. Every other STRING instruction goes through
     * nd500_load_string_descriptor(); use it here too rather than re-deriving the
     * layout. It also gives the correct element size per data type instead of a
     * hard-coded 1. */
    Nd500StringDescriptor desc;
    if (!nd500_load_string_descriptor(cpu, desc_address, &fi->operands[0], &desc)) {
        return;
    }
    uint32_t element_count = desc.element_count;

    /* String operations use I1 as index register (like C# line 68) */
    uint32_t index = cpu->I[0];

    /* ND-05.009.4 14.1 and 14.15: outside source K=0, I1 unmodified, DR.
     * "Addressing a string of length zero will always be outside the string"
     * (14.1), so the empty string is the same row. The table in 14.15 says Z=1 here;
     * both microprograms save the status of the constant 1, which has Z off (ND-500
     * 004516B, ND-5000 010133B and 010153B), and the microprogram decides. */
    if (nd500_string_examine_outside(cpu, fi->address, index >= element_count, false, false)) {
        return;
    }

    /* Search for matching element (like C# lines 94-108) */
    bool found = false;
    while (index < element_count) {
        /* Read element from the string at the descriptor's data type (BI/BY/H/W),
         * honouring bit addressing for BI. */
        uint64_t element = nd500_string_read_element(cpu, &desc, index, fi->data_type);

        /* A page fault on the element read aborts the instruction with nothing
         * stored: I1 and the status flags stay as they were, and the restart after
         * the page-in searches again from the same I1. ND-05.009.4 section 4, trap
         * timing "During" (page fault): an instruction with one destination operand
         * has not stored a result; SLOCA's one result is I1. Without this the loop
         * ran on with every read failing, I1 was stored at the element count and
         * the restart found nothing: COBOL-85 K01's run-time looked for LF in a
         * record whose page was not in memory (SINTRAN III on nd100x), did not find
         * it, and read the whole file as one record (nd-lang BUGS.md P15). */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }

        if ((uint32_t)element == test_value) {
            /* Found matching element */
            found = true;
            break;
        }

        index++;
    }

    /* Update I1 register (like C# line 111) */
    cpu->I[0] = index;

    /* Set status flags based on result (like C# lines 114-127) */
    if (found) {
        /* Matching element: K=0 Z=1 I1 := matching element */
        cpu->ST1 &= ~ND500_FLAG_K;
        cpu->ST1 |= ND500_FLAG_Z;
        cpu->ST1 &= ~(ND500_FLAG_S | ND500_FLAG_C | ND500_FLAG_O);  /* C, O not named: reset (6.5.1) */  /* Match found (not end of string) */
    } else {
        /* End of string reached without match: K=0 Z=0 S=0 */
        cpu->ST1 &= ~ND500_FLAG_K;
        cpu->ST1 &= ~ND500_FLAG_Z;
        cpu->ST1 &= ~(ND500_FLAG_S | ND500_FLAG_C | ND500_FLAG_O);  /* C, O not named: reset (6.5.1) */  /* SLOCA always ends S=0 (microcode: match path F02 @010133 ST,SAVA A,BM00 positive -> Sgn=0; empty/range path via SOUR_RANGE also 0). Was |= FLAG_S = over-set (golden S=1 != microword S=0). */
    }
}
