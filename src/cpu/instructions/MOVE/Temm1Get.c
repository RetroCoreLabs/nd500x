/*
 * Temm1Get.c - ND-500 Temm1Get instruction (MOVE class)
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
 * Temm1Get instruction - MOVE class
 *
 * Store TEMM1 Register: TEMM1 -> <dest>
 *
 * Variants: 1
 * Mnemonics: temm1=:
 * Operands: 1 (<dest/w/t>)
 *
 * Opcode: 0xFE52
 *
 * Operation: regs.TEMM1 -> <dest>
 *
 * Description:
 *   Reads the TEMM1 (Table Entry Memory Management 1) register and stores it
 *   to the destination operand as a word (32-bit). Updates Z and S flags based
 *   on the value.
 *
 *   The TEMM registers are used for table entry memory management operations,
 *   providing support for virtual memory and segmentation.
 *
 * Flags: Z (zero), S (sign)
 *   Z = 1 if TEMM1 is zero
 *   S = 1 if bit 31 is set (word sign bit)
 *
 * Trap conditions:
 *   - Addressing traps
 *
 * Reference: ND-500 Reference Manual, Chapter 10
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/MOVE/Temm1Get.cs
 */
void nd500_instr_Temm1Get(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 1) {
        printf("[ERROR] Temm1Get at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    nd500_take_trap_enable_mask(cpu);
    uint32_t value = cpu->TEMM1;
    nd500_write_operand_word(cpu, &fi->operands[0], value);
    if (nd500_trap_occurred() || cpu->instr_aborted) return;   /* not stored: the status stays */

    /* Z and S from the value; C and O are reset (manual 6.5.1; the microcode's
     * ST,SAVA status save, e.g. READ_RFEND @012243, STOREA1 @001170). */
    nd500_set_flags_zs(cpu, value, ND500_DTYPE_WORD);
}
