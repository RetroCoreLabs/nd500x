/**
 * ND500 SMOVE with overlapping source and destination strings.
 *
 * ND-05.009.4 EN page 244, "OVERLAPPING STRINGS": "In cases where the length
 * of the string operands can be determined prior to start of execution, the
 * microcode will take care of overlap; if necessary, by operating on the
 * string elements in the reverse order." Page 246, 14.2 String Move: SMOVE
 * "Overlap is taken care of."
 *
 * nd500x copied forward only, so a move one byte up repeated the first byte:
 * the real INTERF routine INTDIS (len 4, value 123) gave " 111" instead of
 * " 123" (nd-lang BUGS.md P41).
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
#define B_ADDR    0x2000u
#define STR_ADDR  0x4000u

static int tests_passed = 0;
static int tests_failed = 0;

static void put_be32(Nd500Machine *m, uint32_t addr, uint32_t v)
{
    nd500_bus_write8(m, addr + 0u, (uint8_t)(v >> 24));
    nd500_bus_write8(m, addr + 1u, (uint8_t)(v >> 16));
    nd500_bus_write8(m, addr + 2u, (uint8_t)(v >> 8));
    nd500_bus_write8(m, addr + 3u, (uint8_t)v);
}

/* Bytes "ABCDEF" at STR_ADDR. BY SMOVE B.100, B.200 (0FD67H, ND-05.009.4
 * page 246) with the source descriptor at B.100 and the destination one at
 * B.200 (descriptor: element count, then address; 7.2.8). */
static void run_move(const char *name, uint32_t count, uint32_t src, uint32_t dst,
                     const char *expect)
{
    static const uint8_t code[] = {0xFD, 0x67, 0x59, 0x72};
    static const char init[] = "ABCDEF";
    Nd500Machine m;
    Nd500Cpu cpu;
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    for (uint32_t i = 0u; i < 6u; i++) {
        nd500_bus_write8(&m, STR_ADDR + i, (uint8_t)init[i]);
    }
    put_be32(&m, B_ADDR + 100u, count);
    put_be32(&m, B_ADDR + 104u, src);
    put_be32(&m, B_ADDR + 200u, count);
    put_be32(&m, B_ADDR + 204u, dst);
    for (uint32_t i = 0u; i < sizeof(code); i++) {
        nd500_bus_write8(&m, CODE_ADDR + i, code[i]);
    }
    cpu.PC = CODE_ADDR;
    cpu.B = B_ADDR;
    cpu.I[0] = 0u;
    cpu.I[1] = 0u;
    m.run_flag = 1;
    nd500_cpu_step(&cpu);

    char got[7];
    for (uint32_t i = 0u; i < 6u; i++) {
        got[i] = (char)nd500_bus_read8(&m, STR_ADDR + i);
    }
    got[6] = 0;
    bool ok = true;
    for (uint32_t i = 0u; i < 6u; i++) {
        if (got[i] != expect[i]) ok = false;
    }
    if (cpu.I[0] != count || cpu.I[1] != count) ok = false;
    if (ok) {
        printf("  [PASS] %s\n", name);
        tests_passed++;
    } else {
        printf("  [FAIL] %s: memory \"%s\", expected \"%s\"; I1=%u I2=%u\n", name, got,
               expect, cpu.I[0], cpu.I[1]);
        tests_failed++;
    }
    nd500_machine_free(&m);
}

int main(void)
{
    printf("ND500 SMOVE overlap tests\n");
    /* destination one byte above the source: needs the reverse order */
    run_move("BY SMOVE 3 bytes one byte up", 3u, STR_ADDR, STR_ADDR + 1u, "AABCEF");
    /* destination one byte below the source: forward order */
    run_move("BY SMOVE 3 bytes one byte down", 3u, STR_ADDR + 1u, STR_ADDR, "BCDDEF");
    /* no overlap */
    run_move("BY SMOVE 2 bytes, no overlap", 2u, STR_ADDR, STR_ADDR + 4u, "ABCDAB");
    printf("Passed: %d\nFailed: %d\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
