/*
 * Schpar.c - ND-500 SCHPAR instruction (STRING class)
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
 * SCHPAR instruction - STRING class
 *
 * SCHPAR - Check parity in string (ND-500 Reference Manual Section 14.20)
 *
 * Format: BY SCHPAR <string/r/BY/I1=>, <mode/r/BY>
 *
 * Assembly:
 *   BY SCHPAR (check parity in string)  Hex 0xFDB5
 *
 * Operation:
 *   0 -> Z
 *   while not end of string
 *       and bit 7 of S(I1) = parity according to <mode> do
 *           I1 + 1 -> I1
 *       enddo
 *   if bit 7 of S(I1) != parity according to <mode> then
 *       1 -> Z
 *   endif
 *
 * Mode values:
 *   0 - clear parity (bit 7 should be 0)
 *   1 - set parity (bit 7 should be 1)
 *   2 - even parity (bit 7 should make total 1-bits even)
 *   3 - odd parity (bit 7 should make total 1-bits odd)
 *
 * Terminating conditions:
 *   - outside string: K=0 Z=0 I1 unmodified, DR trap condition
 *   - string empty: K=0 Z=0 I1 -> next element
 *   - parity error found: K=0 Z=1 I1 -> element with wrong parity
 *
 * Reference: ND-500 Reference Manual, Chapter 14.20
 */
void nd500_instr_Schpar(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 2) {
        printf("[ERROR] SCHPAR at PC=0x%08X: Expected 2 operands, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* First operand: string descriptor address
     * Can be ABSOLUTE (effective_address is the address) or
     * CONSTANT (value is the descriptor address, effective_address is 0)
     */
    uint32_t string_desc_addr;
    if (fi->operands[0].mode == ND500_ADDR_CONSTANT ||
        fi->operands[0].mode == ND500_ADDR_CONSTANT_SHORT) {
        /* For constant addressing, the descriptor address IS the constant value */
        string_desc_addr = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_WORD);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
    return;
    }
    } else {
        string_desc_addr = fi->operands[0].effective_address;
    }

    /* Second operand: mode value (0-3) */
    uint8_t mode = nd500_read_operand_byte(cpu, &fi->operands[1]);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Load string descriptor */
    Nd500StringDescriptor string_desc;
    if (!nd500_load_string_descriptor(cpu, string_desc_addr, &string_desc)) {
        return;
    }

    /* Get starting index from I1 */
    uint32_t index = cpu->I[0];

    /* The manual's "0 -> Z" at the start is not done here: every ending below
     * sets Z itself, and clearing it before the loop would change the flags of
     * an attempt that page-faults (see the guard in the loop). */

    /* Check if starting index is outside string */
    /* ND-05.009.4 14.1 and 14.20: outside string K=0 Z=0, I1 unmodified, DR.
     * S is not named there; 14.1 DATA STATUS BITS leave it zero. */
    if (nd500_string_examine_outside(cpu, fi->address, index >= string_desc.element_count,
                                     false, false)) {
        return;
    }

    /* The mode is looked at after the pointer (ND-500 004700B to 004702B, ND-5000 010343B
     * to 010347B). "Any other value will cause an illegal operand value trap condition"
     * (14.20): IOV, bit 16. */
    if (mode > 3) {
        ND500X_TRAPLOG("[TRAP] SCHPAR at PC=0x%08X: Invalid mode %u (must be 0-3)\n",
               fi->address, mode);
        nd500_clear_flag(cpu, ND500_FLAG_K);
        nd500_clear_flag(cpu, ND500_FLAG_Z);
        nd500_string_clear_unused_flags(cpu);
        raise_trap(cpu, TRAP_IOV, fi->address, 0);
        return;
    }

    /* Helper to check if parity is correct for a byte */
    bool parity_ok;
    while (index < string_desc.element_count) {
        uint32_t addr = string_desc.base_address + index;
        uint8_t byte_val = nd500_read_memory_8(cpu, addr);
        /* A page fault on the read aborts the instruction with nothing stored: I1
         * and the status flags stay as they were, and the restart after the
         * page-in checks again from the same I1. ND-05.009.4 section 4, trap
         * timing "During" (page fault): an instruction with one destination
         * operand has not stored a result; SCHPAR's one result is I1. Without this
         * a failed read (0) passed or failed the check as data (nd-lang BUGS.md
         * P16). */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        uint8_t bit7 = (byte_val >> 7) & 1;

        switch (mode) {
            case 0:  /* Clear parity - bit 7 should be 0 */
                parity_ok = (bit7 == 0);
                break;
            case 1:  /* Set parity - bit 7 should be 1 */
                parity_ok = (bit7 == 1);
                break;
            case 2:  /* Even parity - count of 1-bits should be even */
            case 3:  /* Odd parity - count of 1-bits should be odd */
            {
                /* Count 1-bits in lower 7 bits */
                int count = 0;
                for (int i = 0; i < 7; i++) {
                    if (byte_val & (1 << i)) count++;
                }
                /* For even parity: bit 7 should make total even */
                /* For odd parity: bit 7 should make total odd */
                int total_ones = count + bit7;
                bool is_even = (total_ones % 2) == 0;
                parity_ok = (mode == 2) ? is_even : !is_even;
                break;
            }
            default:
                parity_ok = true;  /* Should not reach here */
                break;
        }

        if (!parity_ok) {
            /* Parity error found - set Z, I1 points to bad element */
            nd500_set_flag(cpu, ND500_FLAG_Z);
            cpu->I[0] = index;
            nd500_clear_flag(cpu, ND500_FLAG_K);
            nd500_clear_flag(cpu, ND500_FLAG_S);
            return;
        }

        index++;
    }

    /* All bytes passed parity check */
    cpu->I[0] = index;  /* I1 points past last element */
    nd500_clear_flag(cpu, ND500_FLAG_K);
    nd500_clear_flag(cpu, ND500_FLAG_Z);  /* No error */
    nd500_clear_flag(cpu, ND500_FLAG_S);
}
