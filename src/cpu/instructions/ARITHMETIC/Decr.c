/*
 * Decr.c - ND-500 Decr instruction (ARITHMETIC class)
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
#include "float_exact.h"
#include <stdio.h>

/**
 * Decr instruction - ARITHMETIC class
 *
 * Decrement operand by one. operand = operand - 1
 *
 * Variants: 5 (by data type)
 * Mnemonics: BY DECR, H DECR, W DECR, F DECR, D DECR
 * Operands: 1 (value to decrement, must be read-write)
 *
 * Opcodes (10.20, octal column 176214B to 176217B; its hex column is wrong):
 *   0xFC8C (BY DECR) - Byte decrement
 *   0xFC8D (H DECR) - Halfword decrement
 *   0x0051 (W DECR) - Word decrement
 *   0xFC8E (F DECR) - Float decrement
 *   0xFC8F (D DECR) - Double decrement
 *
 * Operation: operand <- operand - 1
 *
 * Description:
 *   The operand is decremented by one. The Carry bit is set if a borrow
 *   occurs (when decrementing 0), otherwise it is reset.
 *
 * Flags: Z (zero), S (sign), C (carry/borrow), O (overflow)
 *   Z = 1 if result is zero
 *   S = 1 if result sign bit is set
 *   C = 1 if NO borrow (value >= 1)
 *   O = 1 if signed overflow occurred (most negative value decremented)
 *
 * Traps: Addressing traps, Integer overflow (O)
 *
 * Reference: ND-500 Reference Manual and docs/instructions/asm/ (authoritative).
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/ARITHMETIC/Decr.cs
 */
void nd500_instr_Decr(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Validate operand count */
    if (fi->operand_count != 1) {
        printf("[ERROR] DECR at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Handle float/double variants */
    if (fi->uses_float_registers) {
        bool is_double = (fi->data_type == ND500_DTYPE_DOUBLEWORD);

        uint64_t value = is_double ? nd500_read_operand_doubleword(cpu, &fi->operands[0])
                                   : nd500_read_operand_value(cpu, &fi->operands[0], fi->data_type);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }

        /* <operand> - 1 (10.20): one floating add of -1, rounded by 7.2.7 in the
         * ND-500 format itself (000161B and 000163B EX,SUM), as in Incr.c. A host
         * double has 53 bits against the 55 of D, a host float rounds otherwise.
         * The exception word is not used: the largest value less 1 rounds back to
         * itself, and no operand less 1 underflows. */
        unsigned exc = 0;
        uint64_t result = nd500_fx_add(value, is_double ? 0xC040000000000000ull : 0xC0400000ull,
                                       is_double, &exc);
        (void)exc;
        if (is_double) {
            nd500_write_operand_value(cpu, &fi->operands[0], result, ND500_DTYPE_DOUBLEWORD);
        } else {
            nd500_write_operand_value(cpu, &fi->operands[0], (uint32_t)result, fi->data_type);
        }

        /* Z and S from the result, C and O off: 10.20 "C (integer)", and 6.5.1 "Integer
         * Overflow may be set only when performing integer arithmetic". */
        nd500_set_flags_zs_float(cpu, result, is_double);
        return;
    }

    /* Read operand value (like C# ReadOperandValue) */
    uint64_t value = nd500_read_operand_value(cpu, &fi->operands[0], fi->data_type);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Perform decrement */
    uint64_t result = value - 1;

    /* Detect carry and overflow before masking
     * ND-500 carry convention: C=1 means NO borrow (value >= 1)
     * Reference: ND-500 Reference Manual Page 2040 */
    bool carry = false;
    bool overflow = false;
    if (fi->data_type == ND500_DTYPE_BYTE) {
        carry = ((uint8_t)value >= 1);              /* No borrow when value >= 1 */
        overflow = ((int8_t)value == (int8_t)0x80); /* Overflow when most negative decremented */
    } else if (fi->data_type == ND500_DTYPE_HALFWORD) {
        carry = ((uint16_t)value >= 1);
        overflow = ((int16_t)value == (int16_t)0x8000);
    } else if (fi->data_type == ND500_DTYPE_WORD) {
        carry = ((uint32_t)value >= 1);
        overflow = ((int32_t)value == (int32_t)0x80000000);
    }

    /* Mask to data type (like C# MaskToDataType) */
    uint32_t masked_result = nd500_mask_to_datatype(result, fi->data_type);

    /* Write result back to operand (like C# WriteOperandValue) */
    nd500_write_operand_value(cpu, &fi->operands[0], masked_result, fi->data_type);

    /* Update status flags: Z, S, C, O */
    nd500_set_flags_zsco(cpu, masked_result, fi->data_type, carry, overflow);
}
