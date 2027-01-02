/*
 * Fconv.c - ND-500 Fconv instruction (FLOAT_MATH class)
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
#include <stdint.h>

/**
 * Fconv instruction - FLOAT_MATH class
 *
 * Converts source operand to 32-bit ND-500 single precision float.
 *
 * Variants: 5
 * Mnemonics: fconv fconv fconv fconv fconv
 * Operands: 2
 *
 * Opcodes:
 *   0xFD47 (fconv) - BI FCONV (bit to float)
 *   0xFD4C (fconv) - BY FCONV (byte to float)
 *   0xFD51 (fconv) - H FCONV (halfword to float)
 *   0xFD56 (fconv) - W FCONV (word to float)
 *   0xFD61 (fconv) - D FCONV (double to float)
 */
void nd500_instr_Fconv(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 2) {
        printf("[ERROR] FCONV expects 2 operands, got %u at PC=0x%08X\n",
               fi->operand_count, fi->address);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    uint32_t float_result = 0;

    /* Read source operand based on opcode */
    if (fi->opcode == 0xFD47) {
        /* BI FCONV: Bit to float */
        uint64_t bit_val = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_BIT);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        int32_t int_val = (bit_val & 1) ? 1 : 0;
        float_result = nd500_float_from_int32(int_val);
    } else if (fi->opcode == 0xFD4C) {
        /* BY FCONV: Byte to float */
        uint64_t byte_val = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_BYTE);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        int32_t int_val = (int32_t)(int8_t)byte_val;  /* Sign extend */
        float_result = nd500_float_from_int32(int_val);
    } else if (fi->opcode == 0xFD51) {
        /* H FCONV: Halfword to float */
        uint64_t h_val = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_HALFWORD);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        int32_t int_val = (int32_t)(int16_t)h_val;  /* Sign extend */
        float_result = nd500_float_from_int32(int_val);
    } else if (fi->opcode == 0xFD56) {
        /* W FCONV: Word to float */
        uint64_t w_val = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_WORD);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        int32_t int_val = (int32_t)w_val;
        float_result = nd500_float_from_int32(int_val);
    } else if (fi->opcode == 0xFD61) {
        /* D FCONV: Double to float */
        uint64_t double_bits = nd500_read_operand_doubleword(cpu, &fi->operands[0]);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        /* The ND-500 adds 1 to the last bit first, unless the upper half is zero (microcode
         * 000431B, 002752B, 002756B, 002757B), and then cuts the lower half off. So a lower half of
         * all ones comes out one unit higher. */
        if (cpu->generation == ND500_GENERATION_ND500 && (double_bits >> 32) != 0) {
            double_bits++;
        }
        float_result = nd500_double_to_single(double_bits);
        /* Exponent 0 and other bits set: too small on the ND-500, not zero as in the manual
         * (7.2.5). The number goes through the adder (002754B) as in D FCONR, which Norsk Data's
         * test program N500-VERIFY has in the module FLOAT-CONR. */
        if (cpu->generation == ND500_GENERATION_ND500 &&
            nd500_fx_has_bits_at_exponent_zero(double_bits, true)) {
            float_result = (uint32_t)(double_bits >> 32) & 0x80000000u;
            nd500_write_operand_value(cpu, &fi->operands[1], float_result, ND500_DTYPE_FLOAT);
            if (nd500_trap_occurred() || cpu->instr_aborted) {
                return;
            }
            nd500_float_status(cpu, fi->address, float_result, ND500_FX_FU, false);
            return;
        }
    } else {
        printf("[ERROR] FCONV at PC=0x%08X: Unknown opcode 0x%04X\n",
               fi->address, fi->opcode);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Write result to destination operand as FLOAT so a register
     * destination goes to A1-A4, not I1-I4 */
    nd500_write_operand_value(cpu, &fi->operands[1], float_result, ND500_DTYPE_FLOAT);

    /* Set flags: Z (zero), S (sign) */
    if (nd500_float_is_zero(float_result)) {
        nd500_set_flag(cpu, ND500_FLAG_Z);
    } else {
        nd500_clear_flag(cpu, ND500_FLAG_Z);
    }

    if (nd500_float_is_negative(float_result)) {
        nd500_set_flag(cpu, ND500_FLAG_S);
    } else {
        nd500_clear_flag(cpu, ND500_FLAG_S);
    }

    /* O and C flags unaffected */
}
