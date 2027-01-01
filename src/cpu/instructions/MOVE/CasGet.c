/*
 * CasGet.c - ND-500 cas=: instruction (MOVE class)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2027 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include "cpu_protos.h"
#include "instructions_protos.h"
#include "machine_protos.h"
#include "instruction_helpers.h"
#include <stdio.h>

/**
 * CasGet instruction - MOVE class
 *
 * Mnemonic: cas=:
 * Operands: 1 (<dest/w/W>)
 * Opcode: 0xFE57
 *
 * Stores the number of the segment the program runs in.
 *
 * The instruction is not in ND-05.009.4: its list of special register instructions (16.8) ends
 * at CAD=: FE55. The microprogram of the ND-500 (10611) has it:
 *   - 000512B takes P into a work register and goes to 012560B (FE56 and FE57 have the same
 *     word, at 000511B and 000512B);
 *   - 012560B shifts the work register with the short argument 177745B, which is minus 27:
 *     27 places to the right, zeros coming in. What is left is bits 27 to 31 of P;
 *   - 012561B stores that as a word in the operand and saves its status (Z and S).
 *
 * Only the ND-500 has this routine. On the ND-5000 setting the code is not decoded
 * (nd500_instr_in_machine) and gives the illegal instruction code trap.
 */
void nd500_instr_CasGet(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 1) {
        printf("[ERROR] CasGet at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    uint32_t value = fi->address >> 27;
    nd500_write_operand_word(cpu, &fi->operands[0], value);
    nd500_set_flags_zs(cpu, value, ND500_DTYPE_WORD);
}
