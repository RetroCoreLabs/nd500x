/*
 * Ret.c - ND-500 Ret instruction (CALL class)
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
#include "nd500_mmu.h"   /* nd500_mmu_translate - the DOMRET-BOGUS dump uses it */
#include <stdio.h>
#include <stdlib.h>
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/**
 * Ret instruction - CALL class
 *
 * Return from subroutine - Unwind stack frame and return to caller.
 * This is the standard return instruction paired with ENTS/ENTF/etc.
 *
 * Mnemonic: RET
 * Operands: 0
 * Opcode: 0x0080
 *
 * Stack Frame Layout (read from current B):
 *   +0   PREVB    Previous B register value
 *   +4   RETA     Return address
 *   +8   SP       Stack pointer
 *   +12  AUX      Auxiliary field
 *   +16  N        Argument count
 *   +20  ARG1+    Argument addresses
 *
 * Operation:
 *   1. Clear K flag
 *   2. Read B.PREVB and B.RETA from current stack frame
 *   3. Check for domain boundary (deferred to Phase 4)
 *   4. Normal return: restore PC from RETA, B from PREVB, L from RETA
 *   5. Check for stack underflow (PREVB == 0)
 *
 * Traps:
 *   - STU (Stack Underflow) if PREVB is zero
 *
 * Note: Domain switching logic (checking CAD != CED) is deferred to Phase 4.
 *
 * Reference: ND-500 Reference Manual and docs/instructions/asm/ (authoritative).
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/CALL/Ret.cs
 */
void nd500_instr_Ret(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Stack frame field offsets */
    const uint32_t OFFSET_PREVB = 0;   /* Previous B */
    const uint32_t OFFSET_RETA  = 4;   /* Return address */

    /* Clear K flag (destination full flag) */
    nd500_clear_flag(cpu, ND500_FLAG_K);

    /* Read PREVB and RETA from current stack frame */
    uint32_t prev_b = nd500_read_memory_32(cpu, cpu->B + OFFSET_PREVB);
    uint32_t ret_addr = nd500_read_memory_32(cpu, cpu->B + OFFSET_RETA);

    /* Both reads come from the caller's frame, which lives on the USER STACK
     * and is therefore pageable. If either faults, raise_trap dispatches
     * synchronously - installing the handler PC and clearing the trap state -
     * and continuing would overwrite that handler PC (and B, and L) with
     * garbage read from an unmapped page. Same defect as JUMPG (dc2640c), and
     * RET is on one of the hottest paths in the machine.
     *
     * Aborting is restart-safe: RET re-reads the frame after the handler
     * RETTs, and it has committed nothing at this point - the only earlier
     * side effect is clearing the K flag, which RET does unconditionally on
     * every execution anyway. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Frame trace (env-gated) */
    if (nd500_settings()->framelog) {
        printf("[RET ] PC=0x%08X B=0x%08X read[B+0]=prevb=0x%08X read[B+4]=reta=0x%08X\n",
               fi->address, cpu->B, prev_b, ret_addr);
    }

    nd500_subroutine_return(cpu, fi, "RET", prev_b, ret_addr, prev_b == 0 || ret_addr == 0);
}
