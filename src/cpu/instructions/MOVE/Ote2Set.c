/*
 * Ote2Set.c - ND-500 Ote2Set instruction (MOVE class)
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
 * Ote2Set instruction - MOVE class
 *
 * Load OTE2 Register: <source> -> OTE2
 *
 * Variants: 1
 * Mnemonics: ote2:=
 * Operands: 1 (<source/r/t>)
 *
 * Opcode: 0xFDBC
 *
 * Operation: <source> -> regs.OTE2
 *
 * Description:
 *   Reads the source operand as a word (32-bit) and stores it to the OTE2
 *   (Object Table Entry 2) register. Updates Z and S flags based on the value.
 *
 *   The OTE registers contain object table entry information used for
 *   object-oriented programming support and descriptor management.
 *
 * Flags: Z (zero), S (sign)
 *   Z = 1 if value is zero
 *   S = 1 if bit 31 is set (word sign bit)
 *
 * Trap conditions:
 *   - Addressing traps
 *
 * Reference: ND-500 Reference Manual, Chapter 10
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/MOVE/Ote2Set.cs
 */
void nd500_instr_Ote2Set(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 1) {
        printf("[ERROR] Ote2Set at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    uint32_t value = nd500_read_operand_word(cpu, &fi->operands[0]);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* A value that changes a protected bit is refused with an illegal operand value trap,
     * and Z and S are then those of the register that stayed, with C and O off. The manual says
     * otherwise: 6.5.3.1, "If the IOV trap condition is ignored the instruction will be
     * terminated (act as a NOOP instruction)", and NOOP leaves the data status bits
     * "Unaffected" (15.10). This is right after both microprograms (ND-500 012525B, ND-5000
     * 012137B) and Norsk Data's test program N500-VERIFY, module SPEC-REG, on all three
     * machines. */
    nd500_take_trap_enable_mask(cpu);
    if (nd500_temm_allows_change(value ^ *nd500_own_trap_enable_word(cpu, 2), cpu->TEMM2)) {
        nd500_set_flags_zs(cpu, value, ND500_DTYPE_WORD);
    } else {
        nd500_set_flags_zs(cpu, *nd500_own_trap_enable_word(cpu, 2), ND500_DTYPE_WORD);
        cpu->replaced_status = 0;   /* the status is saved: the old bits do not come back */
    }
    (void)nd500_load_own_trap_enable(cpu, fi->address, 2, value);
}
