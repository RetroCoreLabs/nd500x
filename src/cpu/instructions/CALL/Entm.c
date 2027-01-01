/*
 * Entm.c - ND-500 ENTM instruction (CALL class)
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
 * ENTM instruction - CALL class
 *
 * Mnemonic: entm
 * Operands: 3
 * Opcode: 0x00DF (hex) / 0000337 (octal) / 223 (decimal)
 *
 * Operation: Enter Module (Initialize New Stack)
 *
 * Description:
 * ENTM is used for module initialization - starting a completely new independent
 * stack. It's the only entry point instruction that can be called cross-domain,
 * making it essential for OS kernel entry points and isolated program modules.
 *
 * A module is a major program component (like a segment, library, or subsystem)
 * that needs its own independent stack space separate from the calling code's stack.
 *
 * Key Difference from ENTS:
 * - ENTS: Extends current stack (new_b = old_b.SP, same TOS)
 * - ENTM: Starts NEW stack (new_b = <bottom of stack>, new TOS)
 *
 * Stack Independence:
 * ENTM creates a completely separate stack that can grow independently:
 * - Old stack: Continues at old TOS, preserves old TOS value
 * - New stack: Starts at <bottom of stack>, has its own TOS limit
 * - Old TOS saved on old stack (at old B.SP)
 * - New TOS set to <bottom of stack> + <total stack demand>
 *
 * Stack Layout Comparison:
 *   Before ENTM (old stack):
 *     [Frame 1] [Frame 2] [SP points here] ... [old TOS]
 *
 *   After ENTM (two stacks):
 *     Old stack: [Frame 1] [Frame 2] [saved old TOS] ... [old TOS]
 *     New stack: [new B] [SP points here] ... [new TOS = bottom + total]
 *
 * Same-Domain Operation:
 * When called within the same domain:
 * 1. Save old TOS value on the old stack (at old B.SP)
 * 2. Initialize new stack at <bottom of stack>
 * 3. Set new TOS = <bottom of stack> + <total stack demand>
 * 4. Create standard frame layout at new B
 * 5. Link back to old stack (B.PREVB = old B)
 *
 * Cross-Domain Operation (TODO):
 * When called across domains:
 * 1. Mark domain boundary (B.PREVB = 0, B.RETA = 0)
 * 2. Save old TOS, LL, HL, THA in domain information table
 * 3. Load new TOS, LL, HL, THA from new domain's DIT
 * 4. Initialize new stack in new domain
 *
 * Operand Structure:
 * - Operand[0]: Bottom of stack (read, word, DIRECT addressing)
 *   - Base address where new stack begins
 *   - Usually a static memory area allocated for the module
 *   - Addressing modes: DIRECT (not general operand)
 *   - Data type: Word (32-bit address)
 *
 * - Operand[1]: Stack demand main (read, word)
 *   - Initial stack pointer offset from bottom
 *   - How much stack space is immediately allocated
 *   - Addressing modes: CONSTANT, LOCAL, RECORD, etc.
 *   - Data type: Word (32-bit byte count)
 *
 * - Operand[2]: Total stack demand (read, word)
 *   - Maximum stack size (TOS limit)
 *   - Must be >= stack demand main
 *   - Addressing modes: CONSTANT, LOCAL, RECORD, etc.
 *   - Data type: Word (32-bit byte count)
 *
 * Stack Frame Layout (same as ENTS):
 *   Offset  Field    Description
 *   +0      PREVB    Previous B register (old B, or 0 for domain boundary)
 *   +4      RETA     Return address (or 0 for domain boundary)
 *   +8      SP       Stack pointer (bottom + stack_demand_main)
 *   +12     AUX      Auxiliary field (0 for ENTM)
 *   +16     N        Argument count
 *   +20     ARG1     First argument address
 *   +24     ARG2     Second argument address
 *   ...     ...      (additional arguments)
 *
 * Operation Steps:
 * 1. Validate operand count (must be 3)
 * 2. Validate pending call state (must be preceded by CALL/CALLG)
 * 3. Read operands: bottom of stack, stack demand main, total stack demand
 * 4. Validate stack demands (main < total, else STO trap)
 * 5. Save old TOS on old stack (at old B.SP)
 * 6. Initialize new stack frame at <bottom of stack>
 * 7. Set new B register to <bottom of stack>
 * 8. Set new TOS register to <bottom of stack> + <total stack demand>
 * 9. Copy argument addresses to new frame
 * 10. Clear pending call state
 *
 * Flag Behavior:
 * - All data status bits unaffected (S, Z, C, O, K)
 *
 * Trap Conditions:
 * - Addressing traps: Invalid address, page fault, protection violation
 * - Instruction Sequence Error (ISE): Not preceded by CALL/CALLG
 * - Stack Overflow (STO): bottom + main >= bottom + total (32-bit, unsigned);
 *   STO bit always set, trap only when enabled, else the frame is still built
 *
 * Performance:
 * - Execution: ~25-30 cycles
 * - Variable depending on number of arguments
 * - Slower than ENTS due to TOS save/restore
 *
 * Key Characteristics:
 * - Starts new independent stack
 * - Can be called cross-domain
 * - Saves old TOS on old stack
 * - Updates TOS register to new stack limit
 * - 3 operands (bottom, demand main, demand total)
 * - Must be preceded by CALL/CALLG
 * - ISE trap if no pending call
 * - STO trap if stack demands invalid
 * - Frame layout identical to ENTS
 *
 * Common Use Cases:
 * - Operating system kernel entry from user mode
 * - Dynamic library/module initialization
 * - Subsystem isolation (separate stacks for safety)
 * - Cross-domain calls (OS services)
 * - Independent task stacks
 *
 * Typical Usage:
 *   Example 1: Module initialization
 *     CALL MODULE_INIT, 0
 *   MODULE_INIT:
 *     ENTM MODULE_STACK, 1000H, 8000H    ; New stack at MODULE_STACK
 *     ; Stack can grow up to 8000H bytes from MODULE_STACK
 *     ; Initial SP at MODULE_STACK + 1000H
 *
 *   Example 2: OS kernel entry
 *     CALL KERNEL_ENTRY, 2, SYSCALL_NUM, ARG1
 *   KERNEL_ENTRY:
 *     ENTM KERNEL_STACK, 2000H, 10000H   ; Independent kernel stack
 *     ; Kernel stack isolated from user stack
 *
 *   Example 3: Dynamic module loading
 *     ; Allocate stack space for module
 *     W1 GETMEM 10000H               ; Allocate 64KB
 *     CALL MODULE_START, 1, CONFIG
 *   MODULE_START:
 *     ENTM W1, 2000H, 10000H         ; New stack in allocated memory
 *
 * Warning:
 * Executing the same ENTM twice will overwrite the old stack at the same
 * location, potentially destroying return addresses and causing crashes!
 * Each module should have its own unique stack area.
 *
 * Notes:
 * - ENTM is the ONLY entry point that can cross domain boundaries
 * - Old TOS must be saved before switching stacks
 * - New TOS defines maximum stack growth
 * - Return via standard RET* instructions
 * - Cross-domain ENTM marks PREVB=0, RETA=0 (domain boundary marker)
 *
 * IMPLEMENTATION STATUS: FUNCTIONAL
 *
 * Current implementation:
 * - Same-domain ENTM fully implemented
 * - Saves old TOS on old stack
 * - Initializes new stack frame
 * - Updates TOS register to new stack limit
 * - Cross-domain ENTM: see nd500_domain_entered in cpu.c and the notes at the end
 *
 * Related Instructions:
 * - CALL: Call subroutine with direct address
 * - CALLG: Call subroutine general (indirect)
 * - ENTS: Enter stack subroutine (extends current stack)
 * - ENTD: Enter domain subroutine (domain switch)
 * - RET: Return from subroutine
 *
 * Reference: ND-500 Reference Manual, Chapter 13.10, Chapter 3.2
 * Ported from (not authoritative): RetroCore/Emulated.HW/ND/CPU/ND500/Instructions/CALL/Entm.cs
 */
void nd500_instr_Entm(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    /* Check if trace mode is enabled for debug output */
    int do_trace = nd500_dbg_get_trace_mode();

    /* ========================================================================
     * STACK FRAME FIELD OFFSETS (identical to ENTS)
     * ======================================================================== */
    const uint32_t OFFSET_PREVB = 0;   /* Previous B register */
    const uint32_t OFFSET_RETA  = 4;   /* Return address */
    const uint32_t OFFSET_SP    = 8;   /* Stack pointer */
    /* offset 12: auxiliary field, not written by this instruction */
    const uint32_t OFFSET_N     = 16;  /* Argument count */
    const uint32_t OFFSET_ARG1  = 20;  /* First argument address */

    /* ========================================================================
     * STEP 1: VALIDATE OPERAND COUNT
     * ======================================================================== */
    if (fi->operand_count != 3) {
        printf("[ERROR] ENTM expects 3 operands, got %u at PC=0x%08X\n",
               fi->operand_count, fi->address);
        trap_illegal_operand(cpu, fi->address);
        return;
    }

    /* ========================================================================
     * STEP 2: VALIDATE INSTRUCTION SEQUENCE (must follow CALL/CALLG)
     * ======================================================================== */
    if (cpu->pending_call_return_address == 0) {
        ND500X_TRAPLOG("[TRAP] ENTM at PC=0x%08X: Must be preceded by CALL/CALLG\n",
               fi->address);
        trap_instruction_sequence_error(cpu, fi->address);
        return;
    }

    /* ========================================================================
     * STEP 3: READ OPERANDS
     * ======================================================================== */
    /* Operand 0: Bottom of stack (DIRECT addressing, base of new stack) */
    uint32_t bottom_of_stack = (uint32_t)nd500_read_operand_value(cpu, &fi->operands[0], ND500_DTYPE_WORD);

    /* Operand 1: Stack demand main (initial SP offset) */
    uint32_t stack_demand_main = (uint32_t)nd500_read_operand_value(cpu, &fi->operands[1], ND500_DTYPE_WORD);

    /* Operand 2: Total stack demand (maximum stack size, TOS limit) */
    uint32_t total_stack_demand = (uint32_t)nd500_read_operand_value(cpu, &fi->operands[2], ND500_DTYPE_WORD);
    /* A faulting operand read must abort the instruction: commit nothing,
     * and raise no second trap on top of the fault the kernel is already
     * about to service. See the ADD3 guard (commit a351296) for the panic
     * this prevents. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    if (do_trace) {
        printf("[ENTM] bottom=0x%08X, demand_main=0x%08X, total=0x%08X at PC=0x%08X\n",
               bottom_of_stack, stack_demand_main, total_stack_demand, fi->address);
    }

    /* ========================================================================
     * STEP 4: VALIDATE STACK DEMANDS
     * ======================================================================== */
    /* Stack overflow. What ND-05.009.4 says: 13.10 ENTM "A value of <stack demand of
     * main program> greater than or equal to <total system stack demand> will cause a
     * stack overflow trap condition" (6.5.3.1 says "greater than"); 6.5.3.1 "The STO
     * status bit is set/reset for each ... ENTM ..."; STO is Ignorable (Table 10) and
     * 6.1 "Ignorable trap conditions ... may be disabled and will have no effect on
     * program execution".
     * Kept by the owner's decision 2026-11-23: we believe the microcode carries
     * corrections the manual's text was never updated for (a belief, not a measurement).
     * NOT DOCUMENTED (open, nd-lang docs/BUGS.md P7): comparing the two 32-bit SUMS
     * instead of the demands (differs only when a sum passes 2**32), that the check
     * comes before the old-TOS save, and that with STO enabled nothing is written
     * (6.5.7 "During" allows enter instructions to be partially executed). Taken
     * from the control store CONT-STORE-10611 (ENTM entry 000322B, body
     * 002367B-002402B), which is not evidence:
     *   002371B  AM#32 := bottom + stack demand main    (32-bit, wraps)
     *   002372B  AL#30 := bottom + total stack demand   (32-bit, wraps), JSR 002362B
     *   002362B  AM#32 - AL#30, condition = carry        (carry: AM#32 >= AL#30, unsigned)
     *   002363B  S1 := S1 AND NOT bit 27 (STO)            no carry -> return to 002373B
     *   002364B  TE AND bit 27, condition = zero
     *   002365B  S1 := S1 OR bit 27 (STO)                 zero (STO not enabled) -> return,
     *                                                     enabled -> 000627B, the trap entry
     * The check runs before the old-TOS save at 002373B-002376B, so with STO enabled
     * nothing is written; with STO NOT enabled the STO status bit is set and the new
     * stack and frame are built anyway (ND-05.009.4 6.5.3). Same check INIT uses. */
    int overflowed = ((uint32_t)(bottom_of_stack + stack_demand_main) >=
                      (uint32_t)(bottom_of_stack + total_stack_demand));
    if (overflowed) {
        ND500X_TRAPLOG("[TRAP] ENTM at PC=0x%08X: Stack overflow - bottom+main 0x%08X >= bottom+total 0x%08X\n",
               fi->address, bottom_of_stack + stack_demand_main, bottom_of_stack + total_stack_demand);
        int enabled = nd500_ignorable_trap_enabled(cpu, TRAP_STO);
        /* Sets the STO status bit; dispatches only when enabled (002365B). */
        trap_stack_overflow(cpu, fi->address);
        if (enabled || nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }
    }

    /* ========================================================================
     * STEP 5: SAVE OLD TOS ON OLD STACK
     * ========================================================================
     *
     * CRITICAL: Must save old TOS BEFORE switching stacks!
     *
     * Old stack continues to exist with its own TOS value. We save it at
     * the old B.SP location so it can be restored when returning to the
     * old stack.
     * ======================================================================== */
    uint32_t old_b = cpu->B;
    uint32_t old_tos = cpu->TOS;

    /* "If ENTM is entered from another domain, TOS is not saved on the old stack, but is stored
     * in the domain information table" (13.10 ENTM): nd500_domain_entered below does it. */
    const bool from_other_domain = cpu->call_changed_domain != 0u;
    if (!from_other_domain) {
        /* Read old B.SP to know where to save old TOS */
        uint32_t old_sp = nd500_read_memory_32(cpu, old_b + OFFSET_SP);

        /* A fault on that read leaves the value garbage; abort before it is used. */
        if (nd500_trap_occurred() || cpu->instr_aborted) {
            return;
        }

        /* Save old TOS at old SP location */
        nd500_write_memory_32(cpu, old_sp, old_tos);

        if (do_trace) {
            printf("  ENTM saved old TOS=0x%08X at old SP=0x%08X\n", old_tos, old_sp);
        }
    }

    /* ========================================================================
     * STEP 6-8: INITIALIZE NEW STACK FRAME
     * ======================================================================== */
    uint32_t new_b = bottom_of_stack;

    /* The first write that faults ends the instruction. In a call from another domain the process
     * is then back in the domain of the caller, and a further write would go there. */

    /* B.PREVB = old B (link back to old stack), 0 after a change of domain */
    nd500_write_memory_32(cpu, new_b + OFFSET_PREVB, from_other_domain ? 0u : old_b);
    if (nd500_trap_occurred() || cpu->instr_aborted) return;

    /* B.RETA = return address; 0 after a change of domain, and so is L (MICRO-5800-B30 004130B) */
    uint32_t return_addr = cpu->pending_call_return_address;
    nd500_write_memory_32(cpu, new_b + OFFSET_RETA, from_other_domain ? 0u : return_addr);
    if (nd500_trap_occurred() || cpu->instr_aborted) return;

    /* Update L register with return address (standard calling convention) */

    /* B.SP = bottom of stack + stack demand main */
    nd500_write_memory_32(cpu, new_b + OFFSET_SP, bottom_of_stack + stack_demand_main);
    if (nd500_trap_occurred() || cpu->instr_aborted) return;

    /* B.AUX = 0 (not used for ENTM) */
    /* B.AUX (offset 12) is NOT written by the entry instruction: ND-05.009.4 lists PREVB, RETA/L,
       SP, N and the argument addresses only. AUX belongs to the language runtime and must survive
       a re-entry of the same frame - PLANC carries the ROUTINEERROR code there (measured 2026-09-26,
       CONVERT-DOM-A03 vs the CONT-STORE-10611 microcode; RetroCore B30). This used to write 0. */

    /* ========================================================================
     * STEP 9: SET NEW TOS REGISTER
     * ========================================================================
     *
     * This is KEY difference from ENTS!
     * New TOS defines maximum stack growth for the new independent stack.
     * ======================================================================== */
    /* TOS IS COMMITTED WITH B AND L, BELOW THE TERMINAL GUARD, NOT HERE.
     * Entm.cs puts an explicit third guard immediately before regs.TOS
     * (AbortGuardSite.Entm) for exactly this reason: nd500x set TOS between its
     * old-SP guard and its terminal guard, so a fault on any of the four frame
     * writes above committed a new TOS for a frame that was never built - the
     * frame half written and TOS claiming it whole. B and L were already safe. */

    /* ========================================================================
     * STEP 10: COPY ARGUMENTS TO NEW FRAME
     * ======================================================================== */
    /* B.N = argument count */
    uint32_t arg_count = cpu->pending_call_arg_count;
    nd500_write_memory_32(cpu, new_b + OFFSET_N, arg_count);
    if (nd500_trap_occurred() || cpu->instr_aborted) return;

    /* Copy argument addresses */
    for (uint32_t i = 0; i < arg_count && i < TRAP_SEQ_MAXARG; i++) {
        nd500_write_memory_32(cpu, new_b + OFFSET_ARG1 + (i * 4),
                             cpu->pending_call_arg_addresses[i]);
        if (nd500_trap_occurred() || cpu->instr_aborted) return;
    }

    /* ========================================================================
     * STEP 11: UPDATE B REGISTER
     * ======================================================================== */

    /* A memory fault on any access above must abort BEFORE the commit below: the
     * real machine loads L and releases the CALL/ENT* sequence interlock only in
     * the TERMINAL microword (MICRO-5800-B30 ENTS_END @004206 loads L via
     * D,DAC,REG05; ENTSN_3 @004254 asserts C,SEQ / INVSEQ), both alongside the
     * final WRITE and the exit to the next instruction. Earlier frame writes are
     * separate microwords, so a fault there leaves L and the interlock untouched
     * and the retried entry instruction still sees its CALL. Without this the
     * retry raises a FALSE ISE - the defect that killed vi through ENTS. */
    if (nd500_trap_occurred() || cpu->instr_aborted) {
        return;
    }

    if (from_other_domain) {
        nd500_domain_entered(cpu, return_addr);
        return_addr = 0;
    }
    cpu->B = new_b;

    /* STEP 10: TOS := bottom of stack + total demand - the new independent
     * stack's ceiling. This is the KEY difference from ENTS. */
    cpu->TOS = bottom_of_stack + total_stack_demand;

    if (do_trace) {
        printf("  ENTM new TOS=0x%08X (bottom + total)\n", cpu->TOS);
    }

    /* L is a terminal-microword effect - committed here, not at the RETA write. */
    cpu->L = return_addr;

    /* ========================================================================
     * STEP 12: CLEAR PENDING CALL STATE
     * ======================================================================== */
    cpu->pending_call_return_address = 0;
    cpu->pending_call_arg_count = 0;

    /* STO status bit is set/reset for each ENTS, ENTSN, ENTB, INIT, ENTM and
     * GETB (ND-500 Reference Manual, traps section). Successful completion
     * resets it - the bit must not stay stale after an earlier overflow. */
    if (!overflowed) {
        /* 002363B clears STO; 002365B sets it again on the overflow path. */
        cpu->ST1 &= ~(uint32_t)TRAP_STO;
    }

    if (do_trace) {
        printf("[ENTM] New stack initialized: B=0x%08X, TOS=0x%08X, args=%u\n",
               new_b, cpu->TOS, arg_count);
    }

    /* ========================================================================
     * NOTES ON CROSS-DOMAIN ENTM
     * ========================================================================
     *
     * For cross-domain calls, ENTM:
     * 1. Detects the domain change (call_changed_domain, set by the CALL)
     * 2. Marks the domain boundary: B.PREVB = 0, B.RETA = 0
     * 3. Saves old TOS, LL, HL in the domain information table (DIT); THA:= writes it at once
     * 4. Loads LL, HL from the new domain's DIT (THA at the CALL); TOS is the new one
     * 5. Initializes the new stack in the new domain
     *
     * Domain boundary markers (PREVB=0, RETA=0) prevent stack unwinding
     * across domain boundaries during exceptions.
     * ======================================================================== */

    /* No status bits affected */
}
