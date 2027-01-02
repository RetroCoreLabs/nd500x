/*
 * Shl.c - ND-500 Shl instruction (SHIFT class)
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
 * Shl instruction - SHIFT class
 *
 * Shift Left (bidirectional). Positive shift count shifts left, negative shifts right.
 *
 * Variants: 3 (by data type: BY, H, W; no BI/F/D variants exist)
 * Mnemonics: BY SHL, H SHL, W SHL
 * Operands: 2 (value to shift, shift count)
 *
 * Opcodes (manual 10.24: 176250B-176252B):
 *   0xFCA8 (BY SHL) - Byte shift
 *   0xFCA9 (H SHL)  - Halfword shift
 *   0xFCAA (W SHL)  - Word shift
 *
 * Operation:
 *   If shift_count >= 0: operand << shift_count -> operand
 *   If shift_count < 0:  operand >> abs(shift_count) -> operand
 *
 * Description:
 *   Shifts operand left (positive count) or right (negative count).
 *   Bits shifted out are lost. Bits shifted in are zeros.
 *   Shift count is a signed byte (-127 to +127).
 *
 * Flags: Z (zero), S (sign)
 *   Z = 1 if result is zero
 *   S = 1 if result sign bit is set
 *
 * Trap conditions:
 *   - IOV (Illegal Operand Value) if abs(shift_count) >= data_width_in_bits
 *
 * Reference: ND-500 Reference Manual, Chapter 10.24
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/SHIFT/Shl.cs
 */
void nd500_instr_Shl(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Validate operand count */
    if (fi->operand_count != 2) {
        printf("[ERROR] SHL at PC=0x%08X: Expected 2 operands, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Read operands (like C# lines 19-20) */
    uint64_t value = nd500_read_operand_value(cpu, &fi->operands[0], fi->data_type);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }
    int8_t raw_shift = (int8_t)nd500_read_operand_byte(cpu, &fi->operands[1]); /* Signed byte */
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Calculate bit width from data type (like C# line 21) */
    uint32_t bits;
    switch (fi->data_type) {
        case ND500_DTYPE_BYTE:      bits = 8; break;
        case ND500_DTYPE_HALFWORD:  bits = 16; break;
        case ND500_DTYPE_WORD:      bits = 32; break;
        case ND500_DTYPE_DOUBLEWORD: bits = 64; break;
        default:                    bits = 32; break;
    }

    /* Get absolute shift count (like C# line 23) */
    int32_t abs_shift = (raw_shift >= 0) ? raw_shift : -raw_shift;

    /* Validate shift count - IOV is an IGNORABLE trap per ND-500 Reference Manual 6.5.3.1
     * "On the IOV trap condition the destination field is not changed".
     * The microprogram decides what is left behind: the count becomes 0 and the
     * instruction runs to its end, so the operand is written back as it was and
     * Z and S are set from it (ND-500 001455B, 001456B and 001452B; the ND-5000
     * 003265B). IOV is raised after that. */
    bool outside = abs_shift >= (int32_t)bits;
    if (outside) {
        /* TRAP_IOV, not trap_invalid_operation()'s TRAP_IVO: the value is outside
         * its range, the operation itself is legal. */
        raw_shift = 0;
        abs_shift = 0;
    }

    /* Perform shift (like C# line 30) */
    uint64_t result;
    if (raw_shift >= 0) {
        result = value << abs_shift;  /* Shift left */
    } else {
        result = value >> abs_shift;  /* Shift right (logical) */
    }

    /* Mask to data type (like C# line 31) */
    uint32_t masked_result = nd500_mask_to_datatype(result, fi->data_type);

    /* Write back to operand (like C# line 32) */
    /* On the ND-500 the bit of IOV is on before the store, so the handler of an illegal operand
     * specifier (a constant to be shifted) finds it in the saved status. The ND-5000 refuses the
     * constant first. (Norsk Data's test program, TRAP-N-4, has both machines.) */
    if (outside && cpu->generation == ND500_GENERATION_ND500) cpu->ST1 |= (uint32_t)TRAP_IOV;
    nd500_write_operand_value(cpu, &fi->operands[0], masked_result, fi->data_type);
    if (nd500_trap_occurred() || cpu->instr_aborted) return;   /* not stored: the status stays */

    /* Update status flags: Z and S (like C# line 33) */
    nd500_set_flags_zs(cpu, masked_result, fi->data_type);

    /* IOV is an After trap: the handler runs when the instruction is finished. */
    if (outside) {
        raise_trap(cpu, TRAP_IOV, fi->address, 0);
    }
}
