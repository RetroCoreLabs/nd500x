/*
 * Rett.c - ND-500 RETT instruction (CALL class)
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

/**
 * RETT instruction - CALL class
 *
 * Mnemonic: rett
 * Operands: 0
 * Opcode: 0xFD3B (hex) / 0176473 (octal) / 64827 (decimal)
 *
 * Operation: Return from Trap Handler (Restore context and return)
 *
 * Description:
 * RETT is the LAST instruction executed in every trap handler routine. It completes
 * trap handling by restoring the full CPU context that was saved by ENTT and
 * returning control to the interrupted program.
 *
 * ENTT/RETT Pair:
 * ENTT and RETT form a matched pair for trap handler entry/exit:
 * - **ENTT** (Enter Trap): First instruction in trap handler
 *   * Saves full CPU context to PCB
 *   * Clears OTE to prevent recursive traps
 *   * Marks domain as "inside trap handler"
 * - **RETT** (Return from Trap): Last instruction in trap handler
 *   * Restores full CPU context from PCB
 *   * Restores OTE to re-enable traps
 *   * Returns to interrupted program
 *
 * Trap Handler Structure:
 *   TRAP_HANDLER:
 *     ENTT                     ; Save context, clear OTE
 *     ; ... handler body ...
 *     RETT                     ; Restore context, return
 *
 * Context Restoration:
 * RETT restores the processor state from the trap handler's local data field:
 * - Register block (39 words):
 *   * Main registers: PC, B, L
 *   * Integer registers: I1-I4
 *   * Floating-point registers: A1-A4
 *   * Extended registers: E1-E4
 *   * Status registers: ST1, ST2
 *   * Trap enable registers: OTE1, OTE2, MTE1, MTE2
 *   * Stack registers: TOS, LL, HL, THA
 * - Trapping P (program counter where trap occurred)
 * - Domain information (if cross-domain trap)
 *
 * Return Behavior:
 * - **Ignorable traps**: PC points to NEXT instruction (trap was handled, continue)
 * - **Non-ignorable/fatal traps**: PC points to FAULTING instruction (retry after fix)
 * - **Corrected traps**: PC points to faulting instruction (e.g., page fault fixed)
 *
 * Operand Structure:
 * - No operands (zero-operand instruction)
 *
 * Operation Steps:
 * 1. Validate operand count (must be 0)
 * 2. Get current domain's PCB (Process Control Block)
 * 3. Verify inside trap handler (ISE trap if not)
 * 4. Get saved context from PCB (ISE trap if missing)
 * 5. Log operation
 * 6. Clear trap bit in ST register
 * 7. Restore trap enable registers (OTE1, OTE2, MTE1, MTE2)
 * 8. Restore main registers (B, I1-I4, A1-A4)
 * 9. Switch back to original domain (if cross-domain trap)
 * 10. Mark as no longer in trap handler
 * 11. Return to saved PC
 *
 * Flag Behavior:
 * - All flags restored from saved context (via ST register)
 *
 * Trap Conditions:
 * - Addressing traps: Invalid address, page fault, protection violation
 * - Instruction Sequence Error (ISE): Not inside trap handler
 * - Instruction Sequence Error (ISE): No saved context available
 *
 * Performance:
 * - Execution: ~40-50 cycles
 * - Variable depending on context restore size
 * - One-time cost per trap handler exit
 *
 * Key Characteristics:
 * - MUST be last instruction in trap handler
 * - Zero operands
 * - Restores full CPU context from PCB
 * - Restores OTE to re-enable traps
 * - Pairs with ENTT for context save
 * - Part of ND-500 trap system architecture
 * - Requires PCB (Process Control Block) infrastructure
 * - Requires domain support
 * - ISE trap if not inside trap handler
 *
 * Common Use Cases:
 * - Trap handler exit point (ALWAYS last instruction)
 * - Exception handler cleanup and return
 * - Interrupt handler return
 * - System call handler return
 * - Page fault handler return (after fixing page)
 *
 * Typical Usage:
 *   Example 1: Page fault handler
 *     PAGE_FAULT_HANDLER:
 *       ENTT                     ; Save context, clear OTE
 *       ; Fix page fault...
 *       RETT                     ; Restore context, retry faulting instruction
 *
 *   Example 2: Division by zero handler
 *     DIV_ZERO_HANDLER:
 *       ENTT                     ; Save context, clear OTE
 *       ; Log error, set result to 0...
 *       RETT                     ; Restore context, continue to next instruction
 *
 *   Example 3: System call handler
 *     SYSCALL_HANDLER:
 *       ENTT                     ; Save context, clear OTE
 *       ; Handle syscall, set return value...
 *       RETT                     ; Restore context, return to caller
 *
 * Warning:
 * RETT MUST only be executed inside a trap handler! Executing it elsewhere will
 * cause ISE trap. RETT MUST be paired with ENTT - executing RETT without prior
 * ENTT will cause ISE trap due to missing saved context.
 *
 * Notes:
 * - ENTT and RETT form a matched pair
 * - Always paired with ENTT at trap handler entry
 * - OTE restoration re-enables trap processing
 * - Saved context includes all processor state
 * - Context restore is atomic (cannot be interrupted)
 * - PCB structure varies by domain
 * - Cross-domain traps switch back to original domain
 * - Trap bit is cleared in ST register
 *
 * IMPLEMENTATION STATUS: STUB (Requires full trap system infrastructure)
 *
 * Current implementation:
 * - Validates operand count
 * - Logs trap handler return
 * - Full context restore REQUIRES:
 *   * PCB (Process Control Block) per domain
 *   * DomainContext structure
 *   * Trap enable registers (OTE1, OTE2, MTE1, MTE2)
 *   * Domain management infrastructure
 *   * Saved context tracking
 *   * InsideTrapHandler flag
 *
 * To implement RETT fully:
 * 1. Implement PCB structure and management
 * 2. Implement domain system (CAD, mother domain, etc.)
 * 3. Implement trap enable registers (OTE1, OTE2, MTE1, MTE2)
 * 4. Implement DomainContext save/restore
 * 5. Implement InsideTrapHandler flag tracking
 * 6. Integrate with trap dispatch mechanism
 * 7. Implement trap bit clearing in ST register
 *
 * Related Instructions:
 * - ENTT: Enter trap handler (saves context)
 * - TRAP: Explicit software trap
 * - WAIT: Wait for interrupt
 *
 * Reference: ND-500 Reference Manual, Chapter 6.4
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/CALL/Rett.cs
 */
void nd500_instr_Rett(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* ========================================================================
     * STEP 1: VALIDATE OPERAND COUNT
     * ======================================================================== */
    if (fi->operand_count != 0) {
        printf("[ERROR] RETT expects 0 operands, got %u at PC=0x%08X\n",
               fi->operand_count, fi->address);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* ========================================================================
     * RETT - Return from Trap Handler
     * ========================================================================
     *
     * RETT is the last instruction in every trap handler routine.
     * It restores the complete register block from the trap frame that
     * ENTT saved at THA + 256, then returns to the trapping instruction.
     *
     * From ND-500 Reference Manual Section 13.11:
     *   "The register block is loaded from B.arg2..B.arg40."
     *
     * Current B register points to trap handler local data field (THA + 256).
     * Register block layout in trap frame:
     *   B+20   arg1     Trapping P (PC of trapped instruction)
     *   B+24   arg2     P register (return PC)
     *   B+28   arg3     L register
     *   B+32   arg4     B register (pre-trap value)
     *   B+36   arg5     R register
     *   B+40   arg6     I1
     *   ... etc (see ENTT for full layout)
     *   B+140  arg31    OTE1
     *   B+144  arg32    OTE2
     * ======================================================================== */

    /* Verify we're in trap handler context */
    if (!nd500_is_in_trap_handler(cpu)) {
        /* WHOSE CONTEXT, AND WHAT THE DIT SAYS. lregbl is ruled out as the
         * thief - zero clears logged in a run that did reach this refusal - so
         * the remaining question is whether the C field was cleared or whether
         * this RETT is executing in a DIFFERENT context from the one that was
         * restored with the flag set. The DIT's own ITH byte (offset 187) is
         * the independent reading. */
        printf("[ERROR] RETT at PC=0x%08X: Not in trap handler "
               "(CED=%u PS=0x%X B=0x%08X THA=0x%08X DIT=0x%X dit_ITH=%d)\n",
               fi->address, cpu->CED, cpu->PS, cpu->B, cpu->THA,
               cpu->DITBASE, nd500_dit_read_ith(cpu, cpu->CED) ? 1 : 0);
        trap_instruction_sequence_error(cpu, fi->address);
        return;
    }

    /* B currently points to trap frame (THA + 256) */
    uint32_t trap_frame_base = cpu->B;

    /* ========================================================================
     * Read saved register values from trap frame
     * ======================================================================== */

    /* Read key registers from trap frame */
    uint32_t saved_PC = nd500_read_memory_32(cpu, trap_frame_base + 24);  /* arg2: return PC */
    uint32_t saved_L = nd500_read_memory_32(cpu, trap_frame_base + 28);   /* arg3: L */
    uint32_t saved_B = nd500_read_memory_32(cpu, trap_frame_base + 32);   /* arg4: B */
    uint32_t saved_R = nd500_read_memory_32(cpu, trap_frame_base + 36);   /* arg5: R */

    /* I1-I4 */
    uint32_t saved_I1 = nd500_read_memory_32(cpu, trap_frame_base + 40);
    uint32_t saved_I2 = nd500_read_memory_32(cpu, trap_frame_base + 44);
    uint32_t saved_I3 = nd500_read_memory_32(cpu, trap_frame_base + 48);
    uint32_t saved_I4 = nd500_read_memory_32(cpu, trap_frame_base + 52);

    /* A1-A4 */
    uint32_t saved_A1 = nd500_read_memory_32(cpu, trap_frame_base + 56);
    uint32_t saved_A2 = nd500_read_memory_32(cpu, trap_frame_base + 60);
    uint32_t saved_A3 = nd500_read_memory_32(cpu, trap_frame_base + 64);
    uint32_t saved_A4 = nd500_read_memory_32(cpu, trap_frame_base + 68);

    /* E1-E4 */
    uint32_t saved_E1 = nd500_read_memory_32(cpu, trap_frame_base + 72);
    uint32_t saved_E2 = nd500_read_memory_32(cpu, trap_frame_base + 76);
    uint32_t saved_E3 = nd500_read_memory_32(cpu, trap_frame_base + 80);
    uint32_t saved_E4 = nd500_read_memory_32(cpu, trap_frame_base + 84);

    /* ST1, ST2 */
    uint32_t saved_ST1 = nd500_read_memory_32(cpu, trap_frame_base + 88);
    uint32_t saved_ST2 = nd500_read_memory_32(cpu, trap_frame_base + 92);

    /* PS */
    uint32_t saved_PS = nd500_read_memory_32(cpu, trap_frame_base + 96);

    /* TOS, LL, HL */
    uint32_t saved_TOS = nd500_read_memory_32(cpu, trap_frame_base + 100);
    uint32_t saved_LL = nd500_read_memory_32(cpu, trap_frame_base + 104);
    uint32_t saved_HL = nd500_read_memory_32(cpu, trap_frame_base + 108);

    /* THA - don't restore, keep current */
    /* CED, CAD - restore for domain context */
    uint32_t saved_CED = nd500_read_memory_32(cpu, trap_frame_base + 116);
    uint32_t saved_CAD = nd500_read_memory_32(cpu, trap_frame_base + 120);

    /* OTE1, OTE2 - Per ND-500 manual, OTE should be loaded from DIT, not register block.
     * For now we use the OTE saved by invoke_trap_handler() before ENTT cleared them.
     * This preserves the pre-trap OTE which is the correct behavior. */
    uint32_t saved_OTE1 = cpu->trap_saved_OTE1;
    uint32_t saved_OTE2 = cpu->trap_saved_OTE2;

    /* CTE1, CTE2 */
    uint32_t saved_CTE1 = nd500_read_memory_32(cpu, trap_frame_base + 148);
    uint32_t saved_CTE2 = nd500_read_memory_32(cpu, trap_frame_base + 152);

    /* MTE1, MTE2 */
    uint32_t saved_MTE1 = nd500_read_memory_32(cpu, trap_frame_base + 156);
    uint32_t saved_MTE2 = nd500_read_memory_32(cpu, trap_frame_base + 160);

    /* TEMM1, TEMM2 */
    uint32_t saved_TEMM1 = nd500_read_memory_32(cpu, trap_frame_base + 164);
    uint32_t saved_TEMM2 = nd500_read_memory_32(cpu, trap_frame_base + 168);

    /* ========================================================================
     * Step 4: Clear the specific trap status bit before restoring
     * (ENTT already cleared it but we ensure it stays cleared)
     * ======================================================================== */
    uint64_t trapBit = 1ULL << cpu->trap_number;
    if (cpu->trap_number < 32) {
        saved_ST1 &= ~(uint32_t)(trapBit & 0xFFFFFFFF);
    } else {
        saved_ST2 &= ~(uint32_t)(trapBit >> 32);
    }

    /* NOTHING IS RESTORED IF A FRAME READ FAULTED. RetroCore guards exactly
     * here (Rett.cs, AbortGuardSite.Rett) and reads the frame with its
     * abort-aware ReadMemory; nd500x read it with raw bus reads through a
     * FAULTING translate and had no guard at all, so a page fault anywhere in
     * the frame restored registers from whatever the failed reads left behind. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    /* ========================================================================
     * Restore all registers
     * ======================================================================== */

    /* Core registers */
    cpu->L = saved_L;
    cpu->B = saved_B;
    cpu->R = saved_R;

    /* Integer registers */
    cpu->I[0] = saved_I1;
    cpu->I[1] = saved_I2;
    cpu->I[2] = saved_I3;
    cpu->I[3] = saved_I4;

    /* Float registers */
    cpu->A[0] = saved_A1;
    cpu->A[1] = saved_A2;
    cpu->A[2] = saved_A3;
    cpu->A[3] = saved_A4;

    /* Extension registers */
    cpu->E[0] = saved_E1;
    cpu->E[1] = saved_E2;
    cpu->E[2] = saved_E3;
    cpu->E[3] = saved_E4;

    /* Status registers (with trap bit cleared) */
    if ((saved_ST1 & ND500_FLAG_PSD) != 0u && (cpu->ST1 & ND500_FLAG_PSD) == 0u) {
        cpu->solo_start_icount = cpu->instruction_count;   /* the SOLO region is open again */
    }
    /* A programmed trap that was given to this process while it was in the handler stays on
     * (ND-5000 014432B-014467B). */
    cpu->ST1 = saved_ST1 | (cpu->ST1 & (uint32_t)TRAP_PRT);
    cpu->ST2 = saved_ST2;

    /* Process segment */
    cpu->PS = saved_PS;

    /* Stack registers */
    cpu->TOS = saved_TOS;
    cpu->LL = saved_LL;
    cpu->HL = saved_HL;

    /* Domain registers */
    cpu->CED = saved_CED;
    cpu->CAD = saved_CAD;

    /* Trap enable registers */
    cpu->OTE1 = saved_OTE1;
    cpu->OTE2 = saved_OTE2;
    cpu->CTE1 = saved_CTE1;
    cpu->CTE2 = saved_CTE2;
    cpu->MTE1 = saved_MTE1;
    cpu->MTE2 = saved_MTE2;
    cpu->TEMM1 = saved_TEMM1;
    cpu->TEMM2 = saved_TEMM2;

    /* BPT, DR, STO and STU that are enabled do not trap again: the instruction that finds them
     * sets them (ND-500 012001B-012024B, constant 3204000000B). The trace conditions do not come
     * for this instruction either. */
    cpu->ST1 &= ~((cpu->OTE1 | cpu->MTE1) & (uint32_t)TRAP_BEFORE_IGNORABLE);
    cpu->trace_skip = 1;

    /* ========================================================================
     * Return to saved PC (retry the trapping instruction)
     * ======================================================================== */
    cpu->PC = saved_PC;
    nd500_trap_trace_return(cpu, fi->address, saved_PC);

    /* Clear trap handler flag + cross-domain trap marker. For a cross-domain
     * (mother-domain) trap, CED/CAD were just restored from the register block
     * (arg25/26 = the trapping domain that ENTT recorded), so control returns to
     * the domain that faulted. */
    nd500_set_in_trap_handler(cpu, false);
    cpu->trap_cross_domain = 0;

    /* Restore the pending CALL/ENT* sequence-interlock state saved when this trap was
     * dispatched (invoke_trap_handler). Without this, a page fault during a callee's
     * entry instruction (ENTS/ENTM/...) would resume with the interlock cleared by the
     * kernel handler's own CALL/ENT* pairs, and the retried entry instruction would
     * raise a FALSE Instruction-Sequence-Error. The interlock is genuine hardware state
     * carried in the trap-saved IDU status (MICRO-5800-B30, C,SEQ via ENTT1 @014042).
     *
     * Keyed on trap_frame_base (THA+256), the address of the frame this RETT is
     * restoring from - the same value the matching ENTT computed and pushed under.
     * The key must NOT be the resume PC (frame arg2): the kernel legitimately
     * rewrites it, e.g. machine/trap.c:430 and :472 set ap->cx_p = &fuerror when
     * pagein() fails, so a PC-keyed lookup misses and the interlock is thrown away.
     * That is exactly how vi died on a false ISE - a page fault on the ENTS at
     * 0x0000FC15 resumed with pending_call_return_address == 0. */
    nd500_trap_seq_pop(cpu, trap_frame_base);

    /* Privilege follows the executing domain: re-derive PiA from the domain we
     * just returned into (CED restored from the reg block above), so a return to
     * a user domain drops privilege even though the saved ST1 carried the
     * handler-domain PiA. No-op without a DIT (single-domain SINTRAN). */
    nd500_apply_domain_pia(cpu, cpu->CED);
}
