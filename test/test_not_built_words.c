/**
 * The five 1987 instruction words that PLANC-500 G writes and that nd500x does
 * not build: W NCPLC (FFFEH), BY WHOLE (FE9DH), BY RHOLE (FE9EH), FE9FH and
 * FE77H. Each must stop the machine with STOP_INSTRUCTION_NOT_BUILT, naming the
 * word, and must NOT raise the illegal instruction trap: the codes are listed in
 * ND-05.009.4, so the illegal instruction trap would be a made-up answer.
 *
 * Why they are not built (nd-lang docs/BUGS.md P33):
 * - PLANC-500 G writes each of them with three operands (its real object of
 *   nd-lang tests/oracle/pre/ASP51, run again 2026-12-10: opcode, then three
 *   operands of five bytes each).
 * - ND-05.009.4 gives NCPLC (15.16, page 269), RHOLE (16.26.1, page 301) and
 *   WHOLE (16.26.2, page 302) two operands and says nothing of a third.
 * - FE9FH is TOSSP in the manual (16.30, page 313, one operand); the compiler
 *   writes it as MHOLE with three operands.
 * - FE77H (SSMOV) is "reserved for future use" in the manual's code table
 *   (Appendix, octal 177167) and has no operation.
 *
 * The test puts the two opcode bytes at CODE_ADDR and takes one step.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/nd500_instructions.h"
#include "../src/machine/machine_protos.h"
#include "../src/cpu/instruction_helpers.h"

#define MEMORY_SIZE (1 << 20)
#define CODE_ADDR 0x1000u

static int tests_passed = 0;
static int tests_failed = 0;

static void run_word(const char *name, uint16_t opcode)
{
    Nd500Machine m;
    Nd500Cpu cpu;
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    nd500_bus_write8(&m, CODE_ADDR + 0u, (uint8_t)(opcode >> 8));
    nd500_bus_write8(&m, CODE_ADDR + 1u, (uint8_t)opcode);
    cpu.PC = CODE_ADDR;
    m.run_flag = 1;
    nd500_cpu_step(&cpu);

    bool ok = (m.stop_reason == STOP_INSTRUCTION_NOT_BUILT) && (m.run_flag == 0);
    if (ok) {
        printf("  [PASS] %s\n", name);
        tests_passed++;
    } else {
        printf("  [FAIL] %s: stop_reason %d (%s), run_flag %d\n", name, (int)m.stop_reason,
               nd500_stop_reason_str(m.stop_reason), (int)m.run_flag);
        tests_failed++;
    }
    nd500_machine_free(&m);
}

int main(void)
{
    printf("ND500 words PLANC-500 G writes that are not built\n");
    run_word("W NCPLC FFFE", 0xFFFEu);
    run_word("BY WHOLE FE9D", 0xFE9Du);
    run_word("BY RHOLE FE9E", 0xFE9Eu);
    run_word("FE9F (TOSSP in the manual, MHOLE in the compiler)", 0xFE9Fu);
    run_word("FE77 (SSMOV, reserved)", 0xFE77u);
    printf("Passed: %d\nFailed: %d\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
