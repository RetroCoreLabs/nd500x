/*
 * ENTF writes nothing to the program's output unless the trace is on.
 *
 * The bug this catches: ENTF printed "[ENTF] Using fixed data area ..." on
 * standard output on every call. Standard output is the program's console,
 * so the line landed in the middle of what a PLANC program printed (nd-lang
 * tutorial program T1106, whose expected output held the line). The line is
 * a debug aid: it is printed only when the trace is switched on
 * (nd500_dbg_set_trace_mode, the monitor's "trace on").
 *
 * The frame ENTF builds is checked too, so the test shows the instruction
 * still ran when nothing was printed (ND-05.009.4, ENTF: PREVB, RETA, SP, N
 * and the argument addresses; L gets the return address).
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"

extern void nd500_instr_Entf(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi);

static int tests_passed = 0;
static int tests_failed = 0;
#define CHECK(cond, name) do { \
    if (cond) { printf("  PASS: %s\n", name); tests_passed++; } \
    else      { printf("  FAIL: %s\n", name); tests_failed++; } \
} while (0)

/* ENTF with its data area address in W1. */
static Nd500FetchedInstruction make_entf(void) {
    Nd500FetchedInstruction fi;
    memset(&fi, 0, sizeof(fi));
    fi.address = 0x2000;
    fi.opcode = 0x00DD;
    fi.operand_count = 1;
    fi.data_type = ND500_DTYPE_WORD;
    fi.operands[0].mode = ND500_ADDR_REGISTER;
    fi.operands[0].reg = 1;
    return fi;
}

/* Run one ENTF with standard output sent to a temporary file; return the
 * number of bytes ENTF wrote there. */
static long run_entf_captured(Nd500Cpu* cpu) {
    FILE* cap = tmpfile();
    if (cap == NULL) {
        return -1;
    }
    fflush(stdout);
    int saved = dup(1);
    dup2(fileno(cap), 1);

    cpu->ST1 = 0;
    nd500_trap_clear();
    cpu->B = 0x7000;
    nd500_write_memory_32(cpu, 0x7000 + 8, 0x7050);   /* old B.SP */
    cpu->pending_call_return_address = 0x1234;
    cpu->pending_call_arg_count = 1;
    cpu->pending_call_arg_addresses[0] = 0xAAAA;
    cpu->I[0] = 0x6000;                                /* W1: the data area */
    Nd500FetchedInstruction fi = make_entf();
    nd500_instr_Entf(cpu, &fi);

    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    long n = ftell(cap);
    fclose(cap);
    return n;
}

int main(void) {
    printf("ENTF output tests\n");

    Nd500Machine m;
    Nd500Cpu cpu;
    nd500_machine_init(&m, 0x100000);   /* 1 MB */
    nd500_cpu_init(&cpu, &m);
    nd500_cpu_reset(&cpu);

    printf("\nTest 1: trace off - ENTF prints nothing, frame built\n");
    nd500_dbg_set_trace_mode(0);
    long n = run_entf_captured(&cpu);
    CHECK(n == 0, "nothing written to standard output");
    CHECK(cpu.B == 0x6000, "B set to the data area");
    CHECK(cpu.L == 0x1234, "L loaded with the return address");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 0) == 0x7000, "frame PREVB = old B");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 8) == 0x7050, "frame SP = old B.SP");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 16) == 1, "frame N = 1");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 20) == 0xAAAA, "frame ARG1 written");

    printf("\nTest 2: trace on - ENTF prints its debug line\n");
    nd500_dbg_set_trace_mode(1);
    n = run_entf_captured(&cpu);
    nd500_dbg_set_trace_mode(0);
    CHECK(n > 0, "debug line written when the trace is on");

    nd500_machine_free(&m);
    printf("\nPassed: %d\nFailed: %d\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
