/*
 * Smvun.c - ND-500 SMVUN instruction (STRING class)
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
 * SMVUN instruction - STRING class
 *
 * SMVUN - String move until
 *
 * Format: BY SMVUN <source/r/BY/I1=>, <dest/w/BY/I2=>, <mask/r/BY>, <test/r/BY>
 *
 * Assembly:
 *   BY SMVUN (byte string move until)  Hex 0xFD73
 *
 * Operation:
 *   while not end of strings and S(I1) AND <mask> <> <test> do
 *     S(I1) -> D(I2), I1 + 1 -> I1, I2 + 1 -> I2
 *   enddo
 *
 * Description:
 *   Bytes are moved from <source> to <dest> until source is empty, dest is full,
 *   or (element AND mask) == test. The byte satisfying the until-condition
 *   is not moved.
 *
 * Terminating conditions:
 *   - byte found: K=0 Z=1
 *   - source empty: K=0 Z=0
 *   - dest full: K=1 Z=0
 *
 * Reference: ND-500 Reference Manual, Chapter 14.4
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/STRING/Smvun.cs
 */
void nd500_instr_Smvun(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 4) {
        printf("[ERROR] SMVUN at PC=0x%08X: Expected 4 operands, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Get descriptor addresses and mask/test values */
    uint32_t source_desc_addr = fi->operands[0].effective_address;
    uint32_t dest_desc_addr = fi->operands[1].effective_address;
    uint32_t mask = (uint32_t)nd500_read_operand_value(cpu, &fi->operands[2], fi->data_type);
    uint32_t test = (uint32_t)nd500_read_operand_value(cpu, &fi->operands[3], fi->data_type);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Load string descriptors */
    Nd500StringDescriptor source_desc, dest_desc;
    if (!nd500_load_string_descriptor(cpu, source_desc_addr, &fi->operands[0], &source_desc)) {
        return;
    }
    if (!nd500_load_string_descriptor(cpu, dest_desc_addr, &fi->operands[1], &dest_desc)) {
        return;
    }

    /* Get starting indices */
    uint32_t src_index = cpu->I[0];
    uint32_t dest_index = cpu->I[1];

    /* ND-05.009.4 14.1 ADDRESSING OUTSIDE STRINGS; terminating conditions of 14.4:
     * outside source K=0, outside dest K=1, I1/I2 unmodified, DR trap condition. */
    if (nd500_string_outside_check(cpu, fi->address, src_index, source_desc.element_count,
                                   dest_index, dest_desc.element_count)) {
        return;
    }

    /* Copy until condition met, source empty, or dest full */
    bool byte_found = false;
    while (src_index < source_desc.element_count && dest_index < dest_desc.element_count) {
        /* Read source element */
        uint32_t src_addr = source_desc.base_address + src_index;
        uint8_t element = nd500_read_memory_8(cpu, src_addr);
        /* A page fault on this element ABORTS the instruction. The index
         * registers must name the elements actually COMPLETED so the restart
         * redoes exactly this one - advancing past a byte whose store never
         * committed loses it forever. That is how strcpy() (a single `smvun`)
         * dropped the FIRST character of every copy into a fresh page: the
         * destination's first touch faulted, the store was suppressed, yet
         * the indices moved on. Symptoms it caused: rindex("/etc",'/')
         * returning NULL (buf held "\0etc"), du ignoring its path argument,
         * ls -l truncating an entry, the first typed console character
         * disappearing. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            cpu->I[0] = src_index; cpu->I[1] = dest_index;
            return;
        }

        /* Check until condition: (element AND mask) == test */
        if ((element & mask) == test) {
            byte_found = true;
            break;
        }

        /* Move element to destination */
        uint32_t dest_addr = dest_desc.base_address + dest_index;
        nd500_write_memory_8(cpu, dest_addr, element);
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            cpu->I[0] = src_index; cpu->I[1] = dest_index;   /* NOT advanced */
            return;
        }

        src_index++;
        dest_index++;
    }

    /* Update index registers */
    cpu->I[0] = src_index;
    cpu->I[1] = dest_index;

    /* Set status flags */
    if (byte_found) {
        nd500_clear_flag(cpu, ND500_FLAG_K);
        nd500_set_flag(cpu, ND500_FLAG_Z);
    } else if (src_index >= source_desc.element_count) {
        /* Source empty */
        nd500_clear_flag(cpu, ND500_FLAG_K);
        nd500_clear_flag(cpu, ND500_FLAG_Z);
    } else if (dest_index >= dest_desc.element_count) {
        /* Dest full */
        nd500_set_flag(cpu, ND500_FLAG_K);
        nd500_clear_flag(cpu, ND500_FLAG_Z);
    }

    nd500_clear_flag(cpu, ND500_FLAG_S);
    nd500_clear_flag(cpu, ND500_FLAG_C);
    nd500_clear_flag(cpu, ND500_FLAG_O);
}
