/*
 * A non-ignorable trap reaches the program's own handler only when it is
 * locally enabled. Otherwise it is reported to the host.
 *
 * Ported from RetroCore CpuND500.Trap.cs RaiseTrap, "THE LOCAL-TRAP-ENABLE
 * GATE", which reads the rule out of the control store (011034-011037 and
 * 011064): TE = OTE | MTE, bits 31 and 30 forced on, bits 8..0 forced off,
 * ANDed with the pending trap bit. Zero -> the trap is reported to the ND-100
 * and the handler vector is never read.
 *
 * Before the gate, nd500x dispatched on "THA != 0 and the slot is non-zero"
 * alone. MEASURED 05-OCT-2026 on the octobus lane (PLACE-DOMAIN CPU-STAT, RUN):
 * SINTRAN had written OTE = MTE = 0 for the domain process, the program then
 * installed a handler in THA[38], and its next page fault was dispatched to
 * that handler instead of being reported. The handler's ENTT faulted on its own
 * frame and the same park repeated 501 times.
 *
 * The gate applies only when a trap sink is attached. A free-running nd500x
 * (no ND-100 beside it) must keep its existing dispatch exactly, and the first
 * check below pins that - except inside a trap handler, where OTE is cleared
 * (the last two checks).
 */

#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"

static int tests_passed = 0;
static int tests_failed = 0;
#define CHECK(cond, name) do { \
    if (cond) { printf("  PASS: %s\n", name); tests_passed++; } \
    else      { printf("  FAIL: %s\n", name); tests_failed++; } \
} while (0)

#define MEMORY_SIZE   (4 * 1024 * 1024)
#define START_PC      0x2000u
#define THA_BASE      0x6000u
#define HANDLER_AT    0x7000u
#define FAULT_ADDR    0x12345u
#define ENTT_OPCODE   0xBCu
#define NEG_OPCODE    0x90u     /* one byte, no operands */
#define PGF_NUMBER    38u
#define PGF_OTE2_BIT  (1u << (PGF_NUMBER - 32u))

static int sink_calls = 0;
static uint16_t sink_last_trap = 0xFFFFu;
static uint32_t sink_last_pc = 0;

/* Accepts the trap, so raise_trap returns without stopping the machine. */
static int counting_sink(void *ctx, uint16_t trap_number,
                         uint32_t trapping_pc, uint32_t trap_address)
{
    (void)ctx;
    (void)trap_address;
    sink_last_pc = trapping_pc;
    sink_calls++;
    sink_last_trap = trap_number;
    return 1;
}

/* Put the CPU back to "about to raise a trap at START_PC, nothing pending". */
static void reset_case(Nd500Machine *m, Nd500Cpu *cpu)
{
    nd500_trap_clear();
    nd500_set_in_trap_handler(cpu, false);
    cpu->trap_dispatch_pending = 0;
    cpu->instr_aborted = 0;
    cpu->PC = START_PC;
    cpu->THA = THA_BASE;
    cpu->OTE1 = 0;
    cpu->OTE2 = 0;
    cpu->MTE1 = 0;
    cpu->MTE2 = 0;
    m->run_flag = 1;
    m->stop_reason = STOP_NONE;
    sink_calls = 0;
    sink_last_trap = 0xFFFFu;
}

int main(void)
{
    Nd500Machine m;
    Nd500Cpu cpu;

    printf("=== local trap enable gate (page fault, trap 38) ===\n");

    memset(&m, 0, sizeof(m));
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);

    /* A handler for trap 38 whose first instruction is ENTT. */
    nd500_bus_write32(&m, THA_BASE + (PGF_NUMBER * 4u), HANDLER_AT);
    nd500_bus_write8(&m, HANDLER_AT, ENTT_OPCODE);

    /* --- Control: NO sink. The gate must not apply, and the trap dispatches
     * to the installed handler with OTE = MTE = 0, exactly as before. This is
     * also the check that the fixture can dispatch at all: without it, the
     * "not dispatched" result below would pass on a broken fixture too. --- */
    (void)nd500_cpu_set_trap_sink(&cpu, NULL, NULL);
    reset_case(&m, &cpu);
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    printf("  no sink, OTE=0: PC=0x%X pending=%u\n", cpu.PC, cpu.trap_dispatch_pending);
    CHECK(cpu.PC == HANDLER_AT, "no sink: dispatched to the local handler, as before");
    CHECK(cpu.trap_dispatch_pending == 1u, "no sink: the dispatch is awaiting its ENTT");

    /* --- The gate: sink attached, OTE = MTE = 0. Not locally enabled, so the
     * trap is reported and the handler vector is not used. --- */
    (void)nd500_cpu_set_trap_sink(&cpu, counting_sink, NULL);
    reset_case(&m, &cpu);
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    printf("  sink, OTE=0: PC=0x%X pending=%u sink_calls=%d trap=%u\n",
           cpu.PC, cpu.trap_dispatch_pending, sink_calls, (unsigned)sink_last_trap);
    CHECK(sink_calls == 1, "sink, OTE=MTE=0: the trap is reported to the sink once");
    CHECK(sink_last_trap == PGF_NUMBER, "sink, OTE=MTE=0: reported as trap 38 (46B)");
    CHECK(cpu.PC == START_PC, "sink, OTE=MTE=0: P does not move to the handler");
    CHECK(cpu.trap_dispatch_pending == 0u, "sink, OTE=MTE=0: no dispatch is pending");

    /* --- Own-enabled: OTE2 bit 6 is trap 38. Now it dispatches locally. --- */
    reset_case(&m, &cpu);
    cpu.OTE2 = PGF_OTE2_BIT;
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    printf("  sink, OTE2 bit 6: PC=0x%X sink_calls=%d\n", cpu.PC, sink_calls);
    CHECK(cpu.PC == HANDLER_AT, "sink, OTE enables 38: dispatched to the local handler");
    CHECK(sink_calls == 0, "sink, OTE enables 38: nothing is reported to the sink");

    /* --- Mother-enabled: the reference ORs MTE into the same mask. --- */
    reset_case(&m, &cpu);
    cpu.MTE2 = PGF_OTE2_BIT;
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    printf("  sink, MTE2 bit 6: PC=0x%X sink_calls=%d\n", cpu.PC, sink_calls);
    CHECK(cpu.PC == HANDLER_AT, "sink, MTE enables 38: dispatched to the local handler");
    CHECK(sink_calls == 0, "sink, MTE enables 38: nothing is reported to the sink");

    /* --- A DIFFERENT enabled bit must not open the gate for trap 38. --- */
    reset_case(&m, &cpu);
    cpu.OTE1 = 0xFFFFFFFFu;                      /* every bit below 32 */
    cpu.OTE2 = (uint32_t)~PGF_OTE2_BIT & 0x3FFu;  /* 32..41 except 38 */
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    printf("  sink, every bit but 38: PC=0x%X sink_calls=%d\n", cpu.PC, sink_calls);
    CHECK(sink_calls == 1, "sink, every enable except 38: still reported to the sink");
    CHECK(cpu.PC == START_PC, "sink, every enable except 38: P does not move");

    /* --- A trap INSIDE a trap handler, no sink. ND-05.009.4 chapter 6: OTE is
     * cleared while a trap is handled, "forcing propagation to the mother
     * domain of any trap condition occurring during trap handler execution".
     * With no mother (no sink) the program stops; the handler is not entered a
     * second time over its own frame. Found with LED-NEW:DOM: a protect
     * violation inside the stack-underflow handler went to the PV handler, its
     * RETT then met "not in trap handler", and the 44B/43B pair repeated. --- */
    (void)nd500_cpu_set_trap_sink(&cpu, NULL, NULL);
    reset_case(&m, &cpu);
    nd500_set_in_trap_handler(&cpu, true);       /* OTE = 0, as after a dispatch */
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    printf("  no sink, inside a handler, OTE=0: PC=0x%X run=%d stop=%d\n",
           cpu.PC, m.run_flag, (int)m.stop_reason);
    CHECK(cpu.PC != HANDLER_AT, "no sink, inside a handler: not dispatched to the handler again");
    CHECK(m.run_flag == 0 && m.stop_reason != STOP_NONE,
          "no sink, inside a handler: the machine stops on the trap");

    /* --- The same inside a handler that has enabled the trap in OTE again
     * (OTE1:= and OTE2:= may run there): then it is the domain's own. --- */
    reset_case(&m, &cpu);
    nd500_set_in_trap_handler(&cpu, true);
    cpu.OTE2 = PGF_OTE2_BIT;
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    printf("  no sink, inside a handler, OTE2 bit 6: PC=0x%X\n", cpu.PC);
    CHECK(cpu.PC == HANDLER_AT, "no sink, inside a handler with OTE set: dispatched locally");

    /* --- P1, the trapping P. A machine with an ND-100 beside it starts the process again at
     * P1, so it must name the same instruction as the report. INSIDE A CALL that is the CALL:
     * the call has been taken back, and the entry instruction alone would give an instruction
     * sequence error (ND-500 011075B, 011076B, 011243B). Found with PLANC-500 under SINTRAN:
     * the page of an entry instruction was not in memory, and trap 35 followed. --- */
    (void)nd500_cpu_set_trap_sink(&cpu, counting_sink, NULL);
    reset_case(&m, &cpu);
    cpu.pending_call_return_address = START_PC + 6u;
    nd500_call_started(&cpu, START_PC, 0x111u);
    cpu.L = START_PC + 6u;
    cpu.cur_instr_pc = HANDLER_AT;               /* the entry instruction is being fetched */
    cpu.P1 = 0xDEADu;
    raise_trap(&cpu, TRAP_PGF, HANDLER_AT, HANDLER_AT);
    printf("  inside a call: reported P=0x%X P1=0x%X L=0x%X\n", sink_last_pc, cpu.P1, cpu.L);
    CHECK(sink_last_pc == START_PC, "fault of an entry instruction: reported against the CALL");
    CHECK(cpu.P1 == START_PC, "fault of an entry instruction: P1 is the CALL");
    CHECK(cpu.pending_call_return_address == 0u && cpu.L == 0x111u,
          "fault of an entry instruction: the call is taken back");

    /* --- A trap taken at the end of an instruction: P1 is that instruction, not one from an
     * earlier trap. Overflow enabled, no handler table, so it is reported. --- */
    reset_case(&m, &cpu);
    cpu.THA = 0;
    cpu.OTE1 = ND500_FLAG_O;
    cpu.ST1 |= ND500_FLAG_O;
    cpu.P1 = 0xDEADu;
    check_pending_traps(&cpu, START_PC);
    printf("  end of an instruction: reported P=0x%X P1=0x%X\n", sink_last_pc, cpu.P1);
    CHECK(sink_calls == 1 && sink_last_pc == START_PC, "trap at the end of an instruction: reported");
    CHECK(cpu.P1 == START_PC, "trap at the end of an instruction: P1 is that instruction");

    /* --- A machine with an ND-100 beside it never sets the run flag again after the first
     * reported trap. A status bit of a trap that is not taken must not stop the instruction.
     * Found with CPU-STAT under SINTRAN: its own handler for stack overflow was entered and
     * the processor stopped in front of the handler, with nothing reported. --- */
    reset_case(&m, &cpu);
    nd500_bus_write8(&m, START_PC, NEG_OPCODE);
    cpu.ST1 = (uint32_t)TRAP_STO;
    m.run_flag = 0;
    bool went_on = nd500_cpu_step(&cpu);
    printf("  run flag 0, stack overflow on, not enabled: went on=%d PC=0x%X\n", went_on, cpu.PC);
    CHECK(went_on && cpu.PC == START_PC + 1u, "run flag 0: a pending trap that is not taken does not stop");

    /* --- Where the process goes on after a reported trap. After a trap that is handled when the
     * instruction has ended it is the next instruction: the first is done, and doing it again
     * would count, add or send twice (ND-5000 012636B-012637B; ND-500 011243B). --- */
    reset_case(&m, &cpu);
    cpu.ST1 = 0;
    cpu.THA = 0;
    cpu.OTE1 = ND500_FLAG_O;
    cpu.I[0] = 0x80000000u;                       /* its negation overflows */
    (void)nd500_cpu_step(&cpu);
    printf("  overflow: reported P=0x%X, goes on at 0x%X\n", sink_last_pc, cpu.trap_report_restart_PC);
    CHECK(sink_calls == 1 && sink_last_trap == 9u && sink_last_pc == START_PC,
          "overflow: reported against its instruction");
    CHECK(cpu.trap_report_restart_PC == START_PC + 1u, "overflow: the process goes on after it");

    /* --- The same when the handler is missing (37): the instruction is done all the same. --- */
    reset_case(&m, &cpu);
    cpu.ST1 = 0;
    cpu.ST2 = 0;
    cpu.OTE1 = ND500_FLAG_O;
    cpu.I[0] = 0x80000000u;
    (void)nd500_cpu_step(&cpu);
    CHECK(sink_last_trap == 37u && sink_last_pc == START_PC, "missing handler: 37 is reported");
    CHECK(cpu.trap_report_restart_PC == START_PC + 1u, "missing handler: the process goes on after it");

    /* --- A page fault: the instruction itself, it is not done. --- */
    reset_case(&m, &cpu);
    cpu.ST1 = 0;
    cpu.cur_instr_pc = START_PC;
    cpu.PC = START_PC + 1u;
    raise_trap(&cpu, TRAP_PGF, START_PC, FAULT_ADDR);
    CHECK(sink_calls == 1 && cpu.trap_report_restart_PC == START_PC,
          "page fault: the process does the instruction again");

    printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    nd500_machine_free(&m);
    return tests_failed == 0 ? 0 : 1;
}
