/*
 * St1Set.c - ND-500 St1Set instruction (MOVE class)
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
 * St1Set instruction - MOVE class
 *
 * Load ST1 Register: <source> -> ST1
 *
 * Variants: 1
 * Mnemonics: st1:=
 * Operands: 1 (<source/r/t>)
 *
 * Opcode: 0xFDB9
 *
 * Operation: <source> -> regs.ST.ST1
 *
 * Description:
 *   Reads the source operand as a word (32-bit) and loads the bits a program may set into
 *   ST1. ND-05.009.4, 16.7: "The instruction ST1:= will load the data status bits from the
 *   operand. Setting status bits that are modified after each instruction is legal but
 *   meaningless, as they will be cleared before the next instruction."
 *
 *   The ST1 register contains CPU status flags including Z (zero), S (sign),
 *   C (carry), and O (overflow) flags. This instruction allows programs to
 *   restore a previously saved processor status.
 *
 * Flags: Z C S K O IVO DZ FU FO BO IOV and the other trap bits come from the operand
 *
 * Trap conditions:
 *   - Addressing traps
 *
 * Reference: ND-500 Reference Manual, Chapter 10
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/MOVE/St1Set.cs
 */
void nd500_instr_St1Set(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 1) {
        printf("[ERROR] St1Set at PC=0x%08X: Expected 1 operand, got %u\n",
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

    // ND-500 microprogram, CONT-STORE-10611 (ND-5000, MICRO-5800-B30, in brackets):
    //   002651B  operand AND 7771777740B: bits 5-18 and 21-29 (012052B: 7773777740B). Bits
    //            17-19 and 21 are not loaded here: every instruction sets or resets
    //            them (6.5.2, 6.5.3.1 ATF), so the next one would clear them
    //   002652B  DR, STO and STU (3200000000B) leave the operand when their trap is
    //            enabled, so that loading the bit does not trap
    //   002655B  the old status AND 30000000022B keeps PIA, PSD, DT and DE (012071B)
    // ST1:= writes Z, C, S and O too: ST,LOAD (012062B) loads the status of the ALU. An
    // earlier version left the four alone, because ST,LOAD was not known to do that.
    const uint32_t loaded_bits = 0x3FC1FFE0u;
    const uint32_t kept_bits = ND500_FLAG_PIA | ND500_FLAG_PSD | (uint32_t)TRAP_DT | (uint32_t)TRAP_DE;
    const uint64_t while_disabled[] = {TRAP_DR, TRAP_STO, TRAP_STU};
    uint32_t loaded = value & loaded_bits;
    /* In the ND-5000 ATR, ATW and AZ are off in the next ST1 =: also when nothing was read or
     * written in between: the tables of Norsk Data's test program have 3E01FFE0 where the ND-500
     * has 3FC1FFE0 (N500-VERIFY, module LOADWORD). */
    if (cpu->generation == ND500_GENERATION_ND5000) {
        loaded &= ~(uint32_t)(TRAP_ATR | TRAP_ATW | TRAP_AZ);
    }
    for (size_t i = 0; i < sizeof while_disabled / sizeof while_disabled[0]; i++) {
        if (nd500_ignorable_trap_enabled(cpu, while_disabled[i])) {
            loaded &= ~(uint32_t)while_disabled[i];
        }
    }
    cpu->ST1 = (cpu->ST1 & kept_bits) | loaded;
}
