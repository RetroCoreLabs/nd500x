/*
 * Smove.c - ND-500 SMOVE instruction (STRING class)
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
 * SMOVE instruction - STRING class
 *
 * SMOVE - String move
 *
 * Format: t SMOVE <source/r/t/I1=>, <dest/w/t/I2=>
 *
 * Assembly:
 *   BI SMOVE (string move bits)        Hex 0xFD70
 *   BY SMOVE (string move bytes)       Hex 0xFD71
 *   H  SMOVE (string move halfwords)   Hex 0xFD72
 *   W  SMOVE (string move words)       Hex 0xFD73
 *   F  SMOVE (string move floats)      Hex 0xFD74
 *   D  SMOVE (string move doubles)     Hex 0xFD75
 *
 * Operation:
 *   while not end of strings do
 *     S(I1) -> D(I2)
 *     I1 + 1 -> I1, I2 + 1 -> I2
 *   enddo
 *
 * Description:
 *   Elements are moved from the <source> to the <dest> operand until
 *   the <source> operand is empty or the <dest> operand is full.
 *
 * Terminating conditions:
 *   - outside source: K=0 Z=0 I1,I2 unmodified, DR trap condition
 *   - outside dest: K=1 Z=0 I1,I2 unmodified, DR trap condition
 *   - source empty: K=0 Z=1 I1,I2 := next element
 *   - dest full: K=1 Z=0 I1,I2 := next element
 *
 * Reference: ND-500 Reference Manual, Chapter 14.2
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/STRING/Smove.cs
 */
void nd500_instr_Smove(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 2) {
        printf("[ERROR] SMOVE at PC=0x%08X: Expected 2 operands, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Get descriptor addresses */
    uint32_t source_desc_addr = fi->operands[0].effective_address;
    uint32_t dest_desc_addr = fi->operands[1].effective_address;

    /* Load string descriptors */
    Nd500StringDescriptor source_desc, dest_desc;
    if (!nd500_load_string_descriptor(cpu, source_desc_addr, &fi->operands[0], &source_desc)) {
        return;
    }
    if (!nd500_load_string_descriptor(cpu, dest_desc_addr, &fi->operands[1], &dest_desc)) {
        return;
    }

    /* Get starting indices from I1 and I2 */
    uint32_t src_index = cpu->I[0];   /* I1 */
    uint32_t dest_index = cpu->I[1];  /* I2 */

    /* ND-05.009.4 14.1 ADDRESSING OUTSIDE STRINGS; terminating conditions of 14.2:
     * outside source K=0, outside dest K=1, I1/I2 unmodified, DR trap condition. */
    if (nd500_string_outside_check(cpu, fi->address, src_index, source_desc.element_count,
                                   dest_index, dest_desc.element_count)) {
        return;
    }

    /* Overlap. ND-05.009.4 EN page 246 (14.2): SMOVE "Overlap is taken care
     * of." Page 244, OVERLAPPING STRINGS: when the string lengths are known
     * before the start, "the microcode will take care of overlap; if
     * necessary, by operating on the string elements in the reverse order".
     * The number of elements moved is known here: the shorter of what is left
     * of the source and of the destination. When the destination starts above
     * the source, move from the last element down, so no source element is
     * overwritten before it is read. Same rule as Smovn.c.
     * A forward-only copy gave " 111" for the real INTERF INTDIS(len 4, 123)
     * (nd-lang BUGS.md P41). */
    uint32_t n = source_desc.element_count - src_index;
    if (n > dest_desc.element_count - dest_index) n = dest_desc.element_count - dest_index;

    /* Compare start positions in bits, so BI strings (8 elements a byte) are
     * ordered the same way as the others. */
    uint64_t element_bits = (fi->data_type == ND500_DTYPE_BIT)
                                ? 1u : 8u * nd500_get_element_size(fi->data_type);
    uint64_t src_start = (uint64_t)source_desc.base_address * 8u + (uint64_t)src_index * element_bits;
    uint64_t dest_start = (uint64_t)dest_desc.base_address * 8u + (uint64_t)dest_index * element_bits;
    bool reverse = dest_start > src_start;

    /* A page fault on the element read or write ABORTS the instruction:
     * leave I1, I2 and the status flags as they were, so the restart after
     * page-in copies again from the original indices. Reference Smove.cs
     * returns at this point (its lines 109-110) before it commits either.
     * Without this the loop ran on with every read returning 0 and every
     * store dropped, I1 and I2 were committed at the element counts, and
     * the restarted instruction found nothing left to copy. Measured on
     * LED-CONV: by smove at 0x080308D7, 20 bytes, source page not present
     * - the file name "DDBTABLES-E" was never copied. The read is checked
     * before its write, so a failed read is never stored as data. The
     * emulator has no part-done state, so a restart moves every element
     * again; for a reverse (overlapping) move that is not the same as
     * continuing (the same open point as in Smovn.c). */
    for (uint32_t k = 0; k < n; k++) {
        uint32_t off = reverse ? (n - 1u - k) : k;
        uint64_t value = nd500_string_read_element(cpu, &source_desc, src_index + off, fi->data_type);
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        nd500_string_write_element(cpu, &dest_desc, dest_index + off, value, fi->data_type);
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
    }
    src_index += n;
    dest_index += n;

    /* Update index registers */
    cpu->I[0] = src_index;
    cpu->I[1] = dest_index;

    /* Set status flags */
    /* Z is left 0 on completion. The real B30 microcode terminator is ALU,A A,BM00 B,X1 ST,SAVA
       (A,BM00 = 1<<0 = 1) -> Z=0; the termination REASON is carried in K (SOUR_RANGE @003117 K,ZRO ->
       source exhausted K=0, DEST_RANGE @003122 K,ONE -> dest full K=1), never re-latching Z. The green
       SFILL follows this; setting Z=1 diverged from the microword on every completed move. */
    nd500_clear_flag(cpu, ND500_FLAG_Z);
    if (src_index >= source_desc.element_count) {
        /* Source exhausted -> K=0 */
        nd500_clear_flag(cpu, ND500_FLAG_K);
    } else if (dest_index >= dest_desc.element_count) {
        /* Destination full -> K=1 */
        nd500_set_flag(cpu, ND500_FLAG_K);
    }

    nd500_string_clear_unused_flags(cpu);  /* Clears S, C, O */
}
