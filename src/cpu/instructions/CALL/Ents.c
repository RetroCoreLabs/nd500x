/*
 * Ents.c - ND-500 Ents instruction (CALL class)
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
#include "nd500_mmu.h"
#include <stdio.h>
#include <stdlib.h>
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/**
 * Ents instruction - CALL class
 *
 * Enter Stack Subroutine - Standard entry point with stack frame allocation.
 * Creates a new stack frame linked to the previous frame.
 *
 * Mnemonic: ENTS
 * Operands: 1 (stack demand in BYTES - per ND-05.009.4 Section 13.10)
 * Opcode: 0x00B8
 *
 * Stack Frame Layout (offsets from B):
 *   +0   PREVB    Previous B register value
 *   +4   RETA     Return address
 *   +8   SP       Stack pointer (B + stack_demand)
 *   +12  AUX      Auxiliary field (0 for ENTS)
 *   +16  N        Argument count
 *   +20  ARG1     First argument address
 *   +24  ARG2     Second argument address
 *   ...  ...      (additional arguments)
 *
 * Operation:
 *   1. Validate CALL preceded this
 *   2. Read stack_demand operand
 *   3. Read B.SP from old frame to get new B
 *   4. Check stack overflow (newB + stack_demand >= TOS)
 *   5. Initialize new stack frame
 *   6. Update B register
 *   7. Clear pending call state
 *
 * Traps:
 *   - ISE (Instruction Sequence Error) if CALL did not precede
 *   - STO (Stack Overflow) if stack demand exceeds available space
 *
 * Reference: ND-500 Reference Manual and docs/instructions/asm/ (authoritative).
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/CALL/Ents.cs
 */
void nd500_instr_Ents(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Stack frame field offsets */
    const uint32_t OFFSET_PREVB = 0;   /* Previous B */
    const uint32_t OFFSET_RETA  = 4;   /* Return address */
    const uint32_t OFFSET_SP    = 8;   /* Stack pointer */
    /* offset 12: auxiliary field, not written by this instruction */
    const uint32_t OFFSET_N     = 16;  /* Argument count */
    const uint32_t OFFSET_ARG1  = 20;  /* First argument address */

    /* Validate that CALL preceded this instruction */
    if (cpu->pending_call_return_address == 0) {
        ND500X_TRAPLOG("[TRAP] ENTS at PC=0x%08X: Must be preceded by CALL/CALLG\n",
               fi->address);
        trap_instruction_sequence_error(cpu, fi->address);
        return;
    }

    /* Validate operand count */
    if (fi->operand_count != 1) {
        printf("[ERROR] ENTS at PC=0x%08X: Expected 1 operand, got %u\n",
               fi->address, fi->operand_count);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* Read stack demand operand (already in bytes per ND-05.009.4 Section 13.10) */
    uint32_t stack_demand = nd500_read_operand_word(cpu, &fi->operands[0]);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Read old B.SP to get new B */
    uint32_t old_b = cpu->B;
    uint32_t new_b = nd500_read_memory_32(cpu, old_b + OFFSET_SP);

    /* A fault on that read leaves new_b garbage; abort before it is used. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Frame trace (env-gated) - shows where new_b comes from */
    if (nd500_settings()->framelog) {
        printf("[ENTS] PC=0x%08X old_b=0x%08X read[old_b+8=0x%08X]=new_b=0x%08X L=0x%08X\n",
               fi->address, old_b, old_b + OFFSET_SP, new_b, cpu->L);
    }

    /* Stack overflow. What ND-05.009.4 says:
     *   13.10 ENTS: "There will be a stack overflow trap condition if B +
     *     <stack demand> is greater than or equal to TOS" (B is the new B, B.SP).
     *   6.5.3.1 STO: "The STO status bit is set/reset for each ENTS, ENTSN, ENTB,
     *     INIT, ENTM and GETB instruction."
     *   Table 10 / 6.5.7: STO is an Ignorable trap, timing D (during); 6.1:
     *     "Ignorable trap conditions ... may be disabled and will have no effect on
     *     program execution" - so with STO not enabled the frame is built.
     * NOT DOCUMENTED (open, see nd-lang docs/BUGS.md P7): that the compare is
     *   unsigned 32-bit, and that with STO enabled NOTHING is written before the
     *   trap. 6.5.7 "During" says the opposite risk: call and enter instructions
     *   may be "partially executed before the trap occurs" and destinations
     *   "have unpredictable values". The behaviour below was taken from the
     *   control store CONT-STORE-10611 (ENTS entry 000324B; ENTSN joins the same
     *   words at 002416B), which is not evidence (no working microcode CPU
     *   exists to confirm the reading):
     *   002420B  AM#34 := new B + stack demand
     *   002421B  AM#34 - TOS, condition = carry      (carry: AM#34 >= TOS, unsigned)
     *   002422B  S1 := S1 AND NOT bit 27 (STO)       no carry -> 002425B, build the frame
     *   002423B  TE AND bit 27, condition = zero
     *   002424B  S1 := S1 OR bit 27 (STO)            zero (STO not enabled) -> 002425B,
     *                                                enabled -> 000627B, the trap entry
     * So with STO enabled the instruction traps before it writes anything; with STO
     * NOT enabled the STO status bit is set and the frame is built anyway, past TOS
     * (ND-05.009.4 6.5.3: a disabled ignorable trap has no effect on program
     * execution). Skipping the frame here made a program that recurses past its
     * stack loop for ever in the caller's frame (nd-lang tutorial T1014). */
    int overflowed = (new_b + stack_demand >= cpu->TOS);
    if (overflowed) {
        ND500X_TRAPLOG("[TRAP] ENTS at PC=0x%08X: Stack overflow (newB=0x%08X, demand=0x%08X, TOS=0x%08X)\n",
               fi->address, new_b, stack_demand, cpu->TOS);
        int enabled = nd500_ignorable_trap_enabled(cpu, TRAP_STO);
        /* Sets the STO status bit; dispatches only when enabled (002424B). */
        trap_stack_overflow(cpu, fi->address);
        if (enabled || nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
    }

    /* Initialize new stack frame */
    /* B.PREVB = old B */
    nd500_write_memory_32(cpu, new_b + OFFSET_PREVB, old_b);

    /* B.RETA = return address */
    nd500_write_memory_32(cpu, new_b + OFFSET_RETA, cpu->pending_call_return_address);

    /* B.SP = new B + stack demand */
    nd500_write_memory_32(cpu, new_b + OFFSET_SP, new_b + stack_demand);

    /* B.AUX = 0 (not used for ENTS) */
    /* B.AUX (offset 12) is NOT written by the entry instruction: ND-05.009.4 lists PREVB, RETA/L,
       SP, N and the argument addresses only. AUX belongs to the language runtime and must survive
       a re-entry of the same frame - PLANC carries the ROUTINEERROR code there (measured 2026-09-26,
       CONVERT-DOM-A03 vs the CONT-STORE-10611 microcode; RetroCore B30). This used to write 0. */

    /* B.N = argument count */
    nd500_write_memory_32(cpu, new_b + OFFSET_N, cpu->pending_call_arg_count);

    /* Copy argument addresses */
    for (uint32_t i = 0; i < cpu->pending_call_arg_count && i < TRAP_SEQ_MAXARG; i++) {
        nd500_write_memory_32(cpu, new_b + OFFSET_ARG1 + (i * 4),
                             cpu->pending_call_arg_addresses[i]);
    }

    /* A memory fault on ANY of the frame writes above must abort the instruction
     * BEFORE the commit below - it must not load L and must not release the
     * CALL/ENT* sequence interlock.
     *
     * MICRO-5800-B30 puts both of those in the TERMINAL microword, together with
     * the final WRITE and the exit to the next instruction:
     *   ENTS_END  @004206  ... D,DAC,REG05 ... WRITE ... ADDR=GET_NEXT
     *   ENTSN_3   @004254  ... C,SEQ ... F,RETURN INVSEQ ... WRITE ...
     * The earlier frame writes are separate microwords (ENTS_N1 @004176,
     * ENTS_3 @004216), so a fault on one of those traps out before the machine
     * ever loads L or asserts INVSEQ, and the retried ENTS still sees its CALL.
     *
     * Running on regardless is what killed vi: the ENTS at 0x0000FC15 faulted on
     * a frame write, fell through to set L = 0x0000F9EE and clear the interlock,
     * and the retry after pagein raised a false ISE ("Memory fault - core
     * dumped"). Same defect class as the Call.c entry-fetch guard. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* Update B register to new stack frame */
    cpu->B = new_b;

    /* STKDBG: report each time the stack reaches a NEW high-water mark. If frames
     * were properly reused (alloc/dealloc balanced), the HWM would settle; a HWM
     * that keeps climbing pinpoints the call sites whose frames leak. Env-gated. */
    {
        static uint32_t hwm = 0;
        static _Atomic int stkdbg = -1;
        if (stkdbg < 0) stkdbg = nd500_settings()->stkdbg;
        if (stkdbg && new_b > hwm) {
            hwm = new_b;
            fprintf(stderr, "[STKDBG] stack HWM new_b=0x%08X depth=0x%X at PC=0x%08X (old_b=0x%08X)\n",
                    new_b, new_b - 0xE8000F00u, fi->address, old_b);
        }
    }

    /* Update L register with return address */
    cpu->L = cpu->pending_call_return_address;

    /* Clear pending call state */
    cpu->pending_call_return_address = 0;
    cpu->pending_call_arg_count = 0;

    /* STO status bit is set/reset for each ENTS, ENTSN, ENTB, INIT, ENTM and
     * GETB (ND-500 Reference Manual, traps section). Successful completion
     * resets it - the bit must not stay stale after an earlier overflow. */
    if (!overflowed) {
        /* 002422B clears STO; 002424B sets it again on the overflow path. */
        cpu->ST1 &= ~(uint32_t)TRAP_STO;
    }

    /* PC already advanced by cpu_step() */
}
