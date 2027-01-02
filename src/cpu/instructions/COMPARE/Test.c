/*
 * Test.c - ND-500 Test instruction (COMPARE class)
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
 * Test instruction - COMPARE class
 *
 * Test operand against zero (compare with implicit zero).
 *
 * Variants: 6 (by data type)
 * Mnemonics: BI TEST, BY TEST, H TEST, W TEST, F TEST, D TEST
 * Operands: 1 (operand to test)
 *
 * Opcodes:
 *   0x0041 (BI TEST) - Bit test against zero
 *   0x0042 (BY TEST) - Byte test against zero
 *   0x0043 (H TEST) - Halfword test against zero
 *   0x0044 (W TEST) - Word test against zero
 *   0x0045 (F TEST) - Float test against zero
 *   0x0046 (D TEST) - Double test against zero
 *
 * Operation: operand - 0 (result discarded, flags updated)
 *
 * Description:
 *   This instruction is similar to comparing two operands, except that
 *   the second operand is implicitly zero. The operand is tested against
 *   zero and flags are updated accordingly.
 *
 * Flags: Z (zero), S (sign), C (carry)
 *   Z = 1 if operand is zero
 *   S = 1 if operand sign bit is set (no overflow for test against zero)
 *   C = 1 for integer TEST, BI too; float TEST no C
 *
 * Trap conditions: Addressing traps only
 *
 * Reference: ND-500 Reference Manual, Chapter 10.11
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/COMPARE/Test.cs
 */
void nd500_instr_Test(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Validate operand count */
    if (fi->operand_count != 1) {
        printf("[ERROR] TEST at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Read operand */
    uint64_t value = nd500_read_operand_value(cpu, &fi->operands[0], fi->data_type);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Test against zero (result = value - 0 = value).
     * Microcode F TEST @000252 / D TEST @000253 (ST,SAVC): Z = (operand == 0.0),
     * S = signbit(operand); float TEST does NOT set C. Integer TEST @000250
     * (ST,SAVC): Z = (operand == 0), S = signbit, C = 1 ALWAYS (subtracting 0
     * never borrows). O is not listed for either -> CLEARED (rule 4040). */
    if (fi->uses_float_registers) {
        /* result = operand - 0 is arithmetic, and an operand with exponent 0
         * "is treated as exactly zero, with no respect to the sign nor the
         * mantissa" (manual 7.2.5). So -0 (0x80000000) tests as Z=1 S=0,
         * which the B30 microword engine also gives (Test_F_NegZero). */
        bool is_double = (fi->data_type == ND500_DTYPE_DOUBLEWORD);
        uint64_t exponent = is_double ? ((value >> 54) & 0x1FF) : ((value >> 22) & 0x1FF);
        bool sign = is_double ? ((value >> 63) & 1) != 0 : ((value >> 31) & 1) != 0;
        cpu->ST1 &= ~(ND500_FLAG_Z | ND500_FLAG_S | ND500_FLAG_C | ND500_FLAG_O);
        /* A D value from a register goes through the adder once before the test, plus zero
         * (000037B, D,AM#20), and that word saves no status. The too small number comes out as
         * zero, so the test that follows (001141B) sees a zero: Z, and no FU. A D value from memory
         * (000036B, 001140B) and every F value (000035B, 001137B) reach the test as they are. */
        bool made_zero_on_the_way = is_double && fi->operands[0].mode == ND500_ADDR_REGISTER;
        if (cpu->generation == ND500_GENERATION_ND500 && !made_zero_on_the_way &&
            nd500_fx_has_bits_at_exponent_zero(value, is_double)) {
            /* The ND-500 tests with its adder too, and there such a number is too small and not
             * zero: see nd500_fx_adder_add, and the module FLOAT-CONR of Norsk Data's test
             * program N500-VERIFY. Not as the manual says. */
            nd500_float_compare_status(cpu, fi->address, sign ? (is_double ? 1ull << 63 : 1ull << 31) : 0u,
                                       ND500_FX_FU, is_double);
            return;
        }
        if (exponent == 0) {
            cpu->ST1 |= ND500_FLAG_Z;
        } else if (sign) {
            cpu->ST1 |= ND500_FLAG_S;
        }
    } else {
        nd500_set_flags_zs(cpu, value, fi->data_type);
        /* C is on for every integer type, BI too: "1 -> C (integer)" (10.11). The ND-5000 tests BI with
         * the word 003243B, SC5 - 400B at byte width; the low byte of 400B is zero, so nothing is
         * borrowed. Norsk Data's test program (SIARITH) wants C after BI TEST on all three machines.
         * Until 2027-01-02 C was off here on the ND-5000, from reading that word without its width. */
        nd500_set_flag(cpu, ND500_FLAG_C);
    }
    nd500_clear_flag(cpu, ND500_FLAG_O);
}
