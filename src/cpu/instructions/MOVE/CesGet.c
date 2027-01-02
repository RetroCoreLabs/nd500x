/*
 * CesGet.c - ND-500 ces=: instruction (MOVE class)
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
 * CesGet instruction - MOVE class
 *
 * Mnemonic: ces=:
 * Operands: 1 (<dest/w/W>)
 * Opcode: 0xFE56
 *
 * Stores the number of the segment the program runs in.
 *
 * The instruction is not in ND-05.009.4: its list of special register instructions (16.8) ends
 * at CAD=: FE55. The microprogram of the ND-500 (10611) has it:
 *   - 000511B takes P into a work register and goes to 012560B (FE56 and FE57 have the same
 *     word, at 000511B and 000512B);
 *   - 012560B shifts the work register with the short argument 177745B, which is minus 27:
 *     27 places to the right, zeros coming in. What is left is bits 27 to 31 of P;
 *   - 012561B stores that as a word in the operand and saves its status (Z and S).
 *
 * The ND-5000 has it too (MICRO-5800-A30, 001146B): P is turned until its top five bits are lowest
 * and masked with 31 (011260B to 011262B), and the word is stored with its status (011257B).
 * Norsk Data's test program uses FE56 with the machine set to ND-5000 (N500-VERIFY, LOADADDR-1).
 */
void nd500_instr_CesGet(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (fi->operand_count != 1) {
        printf("[ERROR] CesGet at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    uint32_t value = fi->address >> 27;
    nd500_write_operand_word(cpu, &fi->operands[0], value);
    if (nd500_trap_occurred() || cpu->instr_aborted) return;   /* not stored: the status stays */
    nd500_set_flags_zs(cpu, value, ND500_DTYPE_WORD);
}
