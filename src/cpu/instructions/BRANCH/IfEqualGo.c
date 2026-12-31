/*
 * IfEqualGo.c - ND-500 IfEqualGo instruction (BRANCH class)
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
 * IfEqualGo instruction - BRANCH class
 *
 * Conditional jump if equal (Z flag set).
 *
 * Variants: 2 (by displacement size)
 * Mnemonics: IF = GO:B, IF = GO:H
 * Operands: 1 (signed displacement)
 *
 * Opcodes:
 *   0x00C4 (IF = GO:B) - Byte displacement
 *   0x00C5 (IF = GO:H) - Halfword displacement
 *
 * Operation: if Z = 1 then PC <- PC + displacement
 *
 * Description:
 *   A conditional jump causes transfer of control if and only if the Z
 *   (zero) flag is set. The sign-extended byte or halfword displacement
 *   is added to the program counter.
 *
 * Flags: Unaffected
 *
 * Traps: Addressing traps, Branch trap (BT)
 *
 * Reference: ND-500 Reference Manual and docs/instructions/asm/ (authoritative).
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/BRANCH/IfEqualGo.cs
 */
void nd500_instr_IfEqualGo(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Validate operand count */
    if (fi->operand_count != 1) {
        printf("[ERROR] IF=GO at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Check Z flag condition */
    if (nd500_test_flag(cpu, ND500_FLAG_Z)) {
        /* Read displacement value (like C# ReadOperandValue) */
        uint64_t value = nd500_read_operand_value(cpu, &fi->operands[0], fi->data_type);
        /* A faulting operand read must abort the instruction: commit nothing,
         * and raise no second trap on top of the fault the kernel is already
         * about to service. See the ADD3 guard (commit a351296) for the panic
         * this prevents. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }

        /* Sign-extend based on data type (using helper to avoid duplication) */
        int64_t displacement = nd500_sign_extend_by_dtype(value, fi->data_type);

        /* Update PC (relative branch from instruction start) */
        cpu->jumped = 1;
        cpu->PC = (uint32_t)(fi->address + displacement);
    }
    /* else: fall through to next instruction */
}
