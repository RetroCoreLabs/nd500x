/*
 * Sskip.c - ND-500 SSKIP instruction (STRING class)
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
#include <stdbool.h>

/**
 * SSKIP instruction - STRING class
 *
 * SSKIP - String skip
 *
 * Format: BY SSKIP <source/r/BY/I1=>, <test/r/BY>
 *
 * Assembly:
 *   BY SSKIP (string skip)  Hex 0xFDAE
 *
 * Operation:
 *   while not end of string and S(I1) = <test> do
 *     I1 + 1 -> I1
 *   enddo
 *
 * Description:
 *   Elements are skipped in the <source> string while elements
 *   equal to the <test> operand until a different element is found
 *   or the end of the string is reached.
 *
 *   if S(I1) > <test> then 0 -> S else 1 -> S endif
 *   The byte elements are unsigned.
 *
 * Terminating conditions (ND-05.009.4 14.14):
 *   - outside source: K=0 Z=1 S=0, I1 unmodified, DR trap condition
 *   - byte > <test>:  K=0 Z=0 S=0, I1 := differing element
 *   - byte < <test>:  K=0 Z=0 S=1, I1 := differing element
 *   - source empty:   K=0 Z=1 S=0, I1 := next element
 *
 * Reference: ND-500 Reference Manual ND-05.009.4, Chapter 14.14. It is the
 * only manual that gives SSKIP's status; the assembler manual ND-60.113.02
 * lists only the code 176656B.
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/STRING/Sskip.cs
 */
void nd500_instr_Sskip(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 2) {
        printf("[ERROR] SSKIP at PC=0x%08X: Expected 2 operands, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Get descriptor address and test value */
    uint32_t source_desc_addr = fi->operands[0].effective_address;
    uint32_t test_value = (uint32_t)nd500_read_operand_value(cpu, &fi->operands[1], fi->data_type);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Load string descriptor */
    Nd500StringDescriptor source_desc;
    if (!nd500_load_string_descriptor(cpu, source_desc_addr, &fi->operands[0], &source_desc)) {
        return;
    }

    /* Get starting index from I1 */
    uint32_t src_index = cpu->I[0];

    /* ND-05.009.4 14.1 and 14.14: outside source K=0 Z=1 S=0, I1 unmodified, DR. */
    if (nd500_string_examine_outside(cpu, fi->address, src_index >= source_desc.element_count,
                                     true, false)) {
        return;
    }

    /* Skip matching elements */
    bool found_different = false;
    uint8_t different = 0;
    while (src_index < source_desc.element_count) {
        uint32_t addr = source_desc.base_address + src_index;
        uint8_t element = nd500_read_memory_8(cpu, addr);

        /* A page fault on the element read aborts the instruction with nothing
         * stored: I1 and the status flags stay as they were, and the restart after
         * the page-in skips again from the same I1. ND-05.009.4 section 4, trap
         * timing "During" (page fault): an instruction with one destination operand
         * has not stored a result; SSKIP's one result is I1. Without this a failed
         * read (0) matched a <test> of 0 and I1 ran on to the end of the string
         * (nd-lang BUGS.md P16). */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }

        if (element != (test_value & 0xFF)) {
            found_different = true;
            different = element;
            break;
        }
        src_index++;
    }

    /* Update I1 register */
    cpu->I[0] = src_index;

    /* Status, ND-05.009.4 14.14 terminating conditions: a differing byte gives
     * Z=0 and S from the unsigned compare (S=0 byte > <test>, S=1 byte < <test>);
     * a source that runs out gives Z=1 S=0 (nd-lang BUGS.md P17). */
    if (found_different) {
        nd500_clear_flag(cpu, ND500_FLAG_Z);
        if (different > (uint8_t)(test_value & 0xFF)) {
            nd500_clear_flag(cpu, ND500_FLAG_S);
        } else {
            nd500_set_flag(cpu, ND500_FLAG_S);
        }
    } else {
        nd500_set_flag(cpu, ND500_FLAG_Z);
        nd500_clear_flag(cpu, ND500_FLAG_S);
    }
    nd500_clear_flag(cpu, ND500_FLAG_K);
    nd500_clear_flag(cpu, ND500_FLAG_C);
    nd500_clear_flag(cpu, ND500_FLAG_O);
}
/* Note: Sskip uses S flag for status, so can't use nd500_string_clear_unused_flags */
