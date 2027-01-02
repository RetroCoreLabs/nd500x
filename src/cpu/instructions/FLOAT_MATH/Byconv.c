/*
 * Byconv.c - ND-500 Byconv instruction (FLOAT_MATH class)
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
#include <stdint.h>
#include <stdlib.h>   /* getenv - used below; GCC 14+ rejects the implicit decl */
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/**
 * Byconv instruction - FLOAT_MATH class
 *
 * Variants: 5
 * Mnemonics: byconv byconv byconv byconv byconv
 * Operands: 2
 *
 * Opcodes:
 *   0xFD44 (byconv) - BI BYCONV (bit to byte)
 *   0xFD4F (byconv) - H BYCONV (halfword to byte)
 *   0xFD54 (byconv) - W BYCONV (word to byte)
 *   0xFD59 (byconv) - F BYCONV (float to byte)
 *   0xFD5E (byconv) - D BYCONV (double to byte)
 *
 * Converts source operand to 8-bit signed byte (-128 to 127).
 * Integer overflow (O) if value outside byte range.
 */
void nd500_instr_Byconv(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 2) {
        printf("[ERROR] BYCONV expects 2 operands, got %u at PC=0x%08X\n",
               fi->operand_count, fi->address);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Determine source type from opcode */
    int64_t source_value = 0;
    bool overflow = false;

    /* Read source operand based on opcode */
    if (fi->opcode == 0xFD44) {
        /* BI BYCONV: Zero extension (bit to byte) */
        uint64_t bit_val = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_BIT);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        source_value = (bit_val & 1) ? 1 : 0;  /* Extract LSB */
    } else if (fi->opcode == 0xFD4F) {
        /* H BYCONV: Halfword to byte */
        uint64_t h_val = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_HALFWORD);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        int16_t signed_h = (int16_t)h_val;
        source_value = signed_h;
        if (signed_h < -128 || signed_h > 127) {
            overflow = true;
        }
    } else if (fi->opcode == 0xFD54) {
        /* W BYCONV: Word to byte */
        uint64_t w_val = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_WORD);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        int32_t signed_w = (int32_t)w_val;
        source_value = signed_w;
        if (signed_w < -128 || signed_w > 127) {
            overflow = true;
        }
    } else if (fi->opcode == 0xFD59) {
        /* F BYCONV: Float to byte (truncate toward zero).
         * Read as FLOAT so a register operand comes from A1-A4, not I1-I4. */
        uint32_t float_bits = nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_FLOAT);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        bool fits = true;
        source_value = nd500_real_to_integer(float_bits, false, false, 8, cpu->generation, &fits);
        overflow = !fits;
    } else if (fi->opcode == 0xFD5E) {
        /* D BYCONV: Double to byte (truncate toward zero) */
        uint64_t double_bits = nd500_read_operand_doubleword(cpu, &fi->operands[0]);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        bool fits = true;
        source_value = nd500_real_to_integer(double_bits, true, false, 8, cpu->generation, &fits);
        overflow = !fits;
    } else {
        printf("[ERROR] BYCONV at PC=0x%08X: Unknown opcode 0x%04X\n",
               fi->address, fi->opcode);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    if (overflow) {
        if (nd500_settings()->byconvdbg)
            ND500X_TRAPLOG("[TRAP] BYCONV at PC=0x%08X: Value %lld outside byte range (-128 to 127)\n",
                   fi->address, (long long)source_value);
        /* Conversion overflow is INTEGER OVERFLOW - O, bit 9. ND-05.009.4 15.2:
         * "Conversion of longer to shorter data types is by truncation of the
         * most significant bits and may cause integer overflow."
         *
         * This used to raise nothing at all, with the note that "the PCC
         * compiler emits BYCONV for ordinary char-narrowing which the kernel
         * expects to wrap silently (overflow-trap disabled)". That observation
         * was exactly right - NDIX leaves bit 9 clear - but the reason a trap
         * had to be suppressed here is that the sibling conversions (HCONV,
         * BYCONR, HCONR, WCONR) raised IOV, bit 16, which NDIX DOES arm. So
         * the workaround was treating the symptom of a wrong trap number.
         * With TRAP_O in place the honest thing is to raise it: NDIX ignores
         * it exactly as the comment described, and an ND-500 program under
         * SINTRAN that asked for SET-TRAP-CONDITION OVERFLOW now gets it. */
    }

    /* The low part is stored, Z and S are from what is stored, and a number that does
     * not fit is an integer overflow: O, bit 9 (manual 15.2).
     * ND-500 002705B to 002710B, 002714B to 002717B, 002726B.
     * ND-5000 003214B to 003223B, 027550B to 027552B. */
    nd500_store_converted_integer(cpu, fi, (uint32_t)source_value, ND500_DTYPE_BYTE, !overflow);
}
