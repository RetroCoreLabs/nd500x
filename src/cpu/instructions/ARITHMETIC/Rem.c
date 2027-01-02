/*
 * Rem.c - ND-500 Rem instruction (ARITHMETIC class)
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
 * Rem instruction - ARITHMETIC class
 *
 * Floating Point Remainder (float divide with remainder)
 *
 * Format: tn REM <x/r/t>,<y/r/t>,<q/w/t>
 *
 * Variants: 8 (F and D only - REM has NO integer variants)
 * Mnemonics: Fn REM, Dn REM
 * Operands: 3 (<x/r/t>, <y/r/t>, <q/w/t>)
 *
 * Opcodes (manual 10.33: 177130B-177137B):
 *   0xFE58-0xFE5B (Fn REM) - float, remainder to A1-A4
 *   0xFE5C-0xFE5F (Dn REM) - double, remainder to D1-D4 (An:En pair)
 *
 * Operation (manual 10.33):
 *   <q> = int(<x>/<y>)          integer part of quotient, in float format
 *   Rn  = <x> - <q>*<y>         remainder, in float format, to register n
 *
 * Description:
 *   The <x> operand is divided by the <y> operand. The integer part of the
 *   quotient (in float format) is stored in <q>. The remainder is loaded
 *   into float register n (A-register for F, A:E pair for D), where n is
 *   encoded in the low 2 bits of the opcode.
 *
 *   Note (manual): precision may be lost in the subtraction if the quotient
 *   is large; if the binary point falls outside the floating format then
 *   int(x/y) = x/y and Rn becomes zero.
 *
 * Flags (manual 10.33):
 *   Z  = 1 if remainder is zero
 *   S  = remainder sign bit
 *   FU = floating underflow
 *   FO = floating overflow
 *   DZ = 1 if <y> is zero
 *
 * Trap conditions:
 *   Addressing traps, Floating overflow (FO), Floating underflow (FU),
 *   Divide by zero (DZ)
 *
 * Reference: ND-500 Reference Manual, section 10.33 (Floating point remainder)
 *            docs/instructions/asm/rem.md
 */
/* The integer part of an F or D value as a value of the same type: the
 * mantissa bits below the units place are cleared (cut off towards zero,
 * 10.34). Value = 2**(e - 256) * 0.1mmm (7.2.5), so the units place is
 * (mb + 1) - (e - 256) bits up from the bottom. A magnitude below 1 gives 0. */
static uint64_t integer_part_of(uint64_t bits, int mb) {
    int e = (int)((bits >> mb) & 0x1FF);
    int fraction_bits = (mb + 1) - (e - 256);
    if (e == 0 || fraction_bits > mb) {
        return 0;
    }
    if (fraction_bits <= 0) {
        return bits;
    }
    return bits & ~((((uint64_t)1) << fraction_bits) - 1);
}

void nd500_instr_Rem(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    // Validate operand count and target register (n from opcode low bits)
    if (!nd500_validate_operand_count(cpu, fi, 3, INSTR_REM)) return;
    if (!nd500_validate_target_register(cpu, fi, INSTR_REM)) return;

    bool is_double = (fi->data_type == ND500_DTYPE_DOUBLEWORD);
    uint8_t reg_num = fi->target_register;

    // Read <x> and <y> as ND-format bits. The arithmetic below is done in the
    // ND-500 format itself (float_exact.c), never through a host float or
    // double: those hold 24 and 53 bits against F's 23 and D's 55.
    uint64_t x, y;
    if (is_double) {
        x = nd500_read_operand_doubleword(cpu, &fi->operands[0]);
        y = nd500_read_operand_doubleword(cpu, &fi->operands[1]);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
    return;
    }
    } else {
        x = nd500_read_operand_value(cpu, &fi->operands[0], fi->data_type) & 0xFFFFFFFFull;
        y = nd500_read_operand_value(cpu, &fi->operands[1], fi->data_type) & 0xFFFFFFFFull;
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
    }

    // <y> = 0 -> DZ (manual 10.33); an exponent field of 0 is exactly zero (7.2.5 / 7.2.6)
    int mb = is_double ? 54 : 22;
    if (nd500_quotient_refused(cpu, &fi->operands[2], ((y >> mb) & 0x1FF) == 0)) return;
    if (((y >> mb) & 0x1FF) == 0) {
        /* The quotient is stored as 6.5.1 has it for every division with zero:
         * "A division with zero will leave the largest possible value in the
         * destination with the sign of the dividend, unless the dividend is also
         * zero. Zero divided by zero gives a result of zero." The manual does not
         * say what the register gets. The microprogram of the ND-500 puts zero in
         * it and saves the status of that zero, so Z is set and S is not
         * (F: 002071B and 002072B, D: 002110B to 002112B), and then adds DZ
         * (005221B).
         * Zero divided by zero: the ND-500 stores the largest value there too,
         * with the sign bit of the dividend. That is not what the manual says,
         * but it is what the microprogram does: its test for a zero divisor
         * comes first and nothing looks at the dividend (F: 002073B and 002074B,
         * D: 002113B). The ND-5000 does as the manual says (023216B, 023540B).
         * Same as RetroCore Rem.cs. */
        bool x_zero = ((x >> mb) & 0x1FF) == 0;
        bool x_negative = ((x >> (is_double ? 63 : 31)) & 1) != 0;
        uint64_t largest = is_double ? 0x7FFFFFFFFFFFFFFFull : 0x7FFFFFFFull;
        if (x_negative) {
            largest |= is_double ? 0x8000000000000000ull : 0x80000000ull;
        }
        nd500_write_operand_value(cpu, &fi->operands[2],
                                  x_zero && cpu->generation != ND500_GENERATION_ND500 ? 0 : largest, fi->data_type);
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
        if (is_double) {
            nd500_write_double_register(cpu, reg_num, 0);
        } else {
            nd500_write_float_register(cpu, reg_num, 0);
        }
        nd500_float_divide_by_zero(cpu, fi->address, 0, is_double);
        return;
    }
    cpu->ST1 &= ~ND500_FLAG_DZ;

    // 10.33 "Algorithms used: <q> = int(<x>/<y>), Rn = <x> - <q>*<y>", each a
    // floating operation rounded by 7.2.7. The Note settles that the steps are
    // done in the float format: "Some precision may be lost in the subtraction
    // if the quotient <x>/<y> is large. If it is so large that the binary
    // point is outside the floating format, then int(<x>/<y>) = <x>/<y>, and
    // Rn will be zero." int() cuts off the fraction (10.34 INT, "No rounding is
    // performed"), which is exact in the format. Same as RetroCore Rem.cs.
    unsigned div_exc = 0, mul_exc = 0, sub_exc = 0;
    uint64_t quotient = nd500_fx_div(x, y, is_double, &div_exc);
    uint64_t q = integer_part_of(quotient, mb);
    uint64_t product = nd500_fx_mul(q, y, is_double, &mul_exc);
    uint64_t remainder = nd500_fx_sub(x, product, is_double, &sub_exc);

    // A quotient that is too large is stored as the largest value with its sign
    // (6.5.1, FO: "The largest possible floating point value will be stored in
    // the destination"), and the steps go on with that value, as the Note of
    // 10.33 has it for a large quotient. FO and FU of the list in 10.33 are set
    // below, after the values are stored.

    // Convert results back to ND-500 format and store:
    // integer part of quotient -> <q> operand, remainder -> register n
    uint64_t rem_bits = remainder;

    // The ND-500 saves the status of the subtraction and of nothing else (F: 002101B,
    // D: 002124B, ST,SAVA with EX,DIFF): a quotient that was too large or too small
    // leaves no FO or FU. The manual has both in its list (10.33), so the two differ.
    // The ND-5000 looks at the status of the division: after FO the remainder is zero
    // and FO stays on (025533B to 025535B, D 025557B to 025561B).
    unsigned status_exc = div_exc | mul_exc | sub_exc;
    if (cpu->generation == ND500_GENERATION_ND500) {
        status_exc = sub_exc;
    } else if ((div_exc & ND500_FX_FO) != 0) {
        rem_bits = 0;
        status_exc = div_exc;
    }
    if (is_double) {
        nd500_write_operand_value(cpu, &fi->operands[2], q, fi->data_type);
        nd500_write_double_register(cpu, reg_num, rem_bits);
    } else {
        nd500_write_operand_value(cpu, &fi->operands[2], q, fi->data_type);
        nd500_write_float_register(cpu, reg_num, (uint32_t)rem_bits);
    }

    // Data status bits: remainder = 0 -> Z, remainder sign -> S, and FO or FU
    // of the steps chosen above with its trap (10.33: "floating underflow -> FU",
    // "floating overflow -> FO").
    nd500_float_status(cpu, fi->address, rem_bits, status_exc, is_double);
}
