/*
 * Fconr.c - ND-500 Fconr instruction (FLOAT_MATH class)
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
 * Fconr instruction - FLOAT_MATH class
 *
 * Variants: 2
 * Mnemonics: fconr fconr
 * Operands: 2
 *
 * Opcodes:
 *   0xFE83 (fconr) - W FCONR (word to float with rounding)
 *   0xFE84 (fconr) - D FCONR (double to float with rounding)
 *
 * Converts word/double source to float with rounding.
 */
void nd500_instr_Fconr(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 2) {
        printf("[ERROR] FCONR expects 2 operands, got %u at PC=0x%08X\n",
               fi->operand_count, fi->address);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Determine source type from opcode */
    bool is_double_source = (fi->opcode == 0xFE84);
    bool too_small = false;   /* exponent 0 and other bits set, on the ND-500 */
    uint32_t float_result = 0;
    unsigned round_exc = 0;   /* ND500_FX_FO when D FCONR rounds up out of the largest single */

    /* Read and convert source operand */
    if (is_double_source) {
        /* D FCONR: Double to float */
        uint64_t double_bits = nd500_read_operand_doubleword(cpu, &fi->operands[0]);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        /* The FPU's EX,DTOFR, rounded once by 7.2.7 (float_exact.h,
         * nd500_fx_d_to_f). This went through a host double and a host float
         * before: the host double keeps 53 of the 55 significant bits, and the
         * host float rounds at the 24th significant bit where the ND-500 keeps
         * 23, so a word whose 24th bit was 1 came out one unit too low or too
         * high (1.0E-3 and 1/3 printed one unit high in the 7th digit). */
        float_result = nd500_fx_d_to_f(double_bits, &round_exc);
        /* Exponent 0 and other bits set: too small on the ND-500, a zero with the sign, FU and no
         * Z. The manual calls it zero (7.2.5), but this is right after the microprogram (the adder,
         * 002767B) and Norsk Data's test program N500-VERIFY, module FLOAT-CONR (status 2000 in
         * the ND-500 table at DSEG 2DC0, 0020 in the ND-5000 table at 2E08). */
        too_small = cpu->generation == ND500_GENERATION_ND500 &&
                    nd500_fx_has_bits_at_exponent_zero(double_bits, true);
        if (too_small) {
            float_result = (uint32_t)(double_bits >> 32) & 0x80000000u;
            round_exc = ND500_FX_FU;
        }
    } else {
        /* W FCONR: Word to float */
        int32_t word_val = (int32_t)nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_WORD);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        /* A word has up to 31 significant bits and always fits in a double; the double is
         * then rounded once (15.3 "The result is rounded"), as the ND-5000 does it with
         * CTF in double and the conversion to single after it (002744B, 027627B). */
        float_result = nd500_fx_d_to_f(nd500_double_from_int64(word_val), &round_exc);
    }

    /* Write result to destination operand as FLOAT so a register
     * destination goes to A1-A4, not I1-I4 */
    nd500_write_operand_value(cpu, &fi->operands[1], (uint64_t)float_result, ND500_DTYPE_FLOAT);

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

    /* O and C flags cleared */
    nd500_clear_flag(cpu, ND500_FLAG_O);
    nd500_clear_flag(cpu, ND500_FLAG_C);

    /* The rounding overflowed (the largest single rounded up): the largest
     * value with the sign and FO, as every other rounding float op (6.5.1). */
    if ((round_exc & ND500_FX_FO) || too_small) {
        nd500_float_status(cpu, fi->address, float_result, round_exc, false);
    }
}
