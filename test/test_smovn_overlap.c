/**
 * ND500 SMOVN (string move m elements) with overlapping, separate and unequal
 * strings.
 *
 * ND-05.009.4 EN 14.7: "0 -> i; while not end of strings and i < m do
 * S(I1) -> D(I2); I1 + 1 -> I1, I2 + 1 -> I2; i + 1 -> i enddo ... Overlap is
 * taken care of." Terminating conditions: m items moved K=0 Z=1, source empty
 * K=0 Z=0, dest full K=1 Z=0, I1 and I2 at the next element. Page 244,
 * "OVERLAPPING STRINGS": when the lengths are known before the start, "the
 * microcode will take care of overlap; if necessary, by operating on the
 * string elements in the reverse order".
 *
 * The same cases are in RetroCore Emulated.Tests.ND500/Instructions/
 * TestND500_SmovnOverlap.cs.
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

/* Bytes "ABCDEFGH" at STR_ADDR. BY SMOVN B.100, B.200, m:S = FD 77 59 72 m
 * (0FD77H, 14.7; short constant 000H+m, 8.12); source descriptor at B.100,
 * destination descriptor at B.200 (element count, then address; 7.2.8). */
static void run_movn(const char *name, uint32_t src_count, uint32_t src, uint32_t dst_count,
                     uint32_t dst, uint8_t mcount, uint32_t i1, uint32_t i2, const char *expect,
                     uint32_t end_i1, uint32_t end_i2, bool end_k, bool end_z)
{
    const uint8_t code[] = {0xFD, 0x77, 0x59, 0x72, mcount};
    static const char init[] = "ABCDEFGH";
    Nd500Machine m;
    Nd500Cpu cpu;
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    for (uint32_t i = 0u; i < 8u; i++) {
        nd500_bus_write8(&m, STR_ADDR + i, (uint8_t)init[i]);
    }
    put_be32(&m, B_ADDR + 100u, src_count);
    put_be32(&m, B_ADDR + 104u, src);
    put_be32(&m, B_ADDR + 200u, dst_count);
    put_be32(&m, B_ADDR + 204u, dst);
    for (uint32_t i = 0u; i < sizeof(code); i++) {
        nd500_bus_write8(&m, CODE_ADDR + i, code[i]);
    }
    cpu.PC = CODE_ADDR;
    cpu.B = B_ADDR;
    cpu.I[0] = i1;
    cpu.I[1] = i2;
    m.run_flag = 1;
    nd500_cpu_step(&cpu);

    char got[9];
    for (uint32_t i = 0u; i < 8u; i++) {
        got[i] = (char)nd500_bus_read8(&m, STR_ADDR + i);
    }
    got[8] = 0;
    bool ok = true;
    for (uint32_t i = 0u; i < 8u; i++) {
        if (got[i] != expect[i]) ok = false;
    }
    bool k = nd500_test_flag(&cpu, ND500_FLAG_K);
    bool z = nd500_test_flag(&cpu, ND500_FLAG_Z);
    if (cpu.I[0] != end_i1 || cpu.I[1] != end_i2 || k != end_k || z != end_z) ok = false;
    if (ok) {
        printf("  [PASS] %s\n", name);
        tests_passed++;
    } else {
        printf("  [FAIL] %s: memory \"%s\", expected \"%s\"; I1=%u I2=%u K=%d Z=%d\n", name, got,
               expect, cpu.I[0], cpu.I[1], (int)k, (int)z);
        tests_failed++;
    }
    nd500_machine_free(&m);
}

int main(void)
{
    printf("ND500 SMOVN overlap tests\n");
    /* destination one byte above the source: needs the reverse order */
    run_movn("BY SMOVN 3 bytes one byte up", 4u, STR_ADDR, 4u, STR_ADDR + 1u, 3u, 0u, 0u,
             "AABCEFGH", 3u, 3u, false, true);
    /* destination one byte below the source: forward order */
    run_movn("BY SMOVN 3 bytes one byte down", 4u, STR_ADDR + 1u, 4u, STR_ADDR, 3u, 0u, 0u,
             "BCDDEFGH", 3u, 3u, false, true);
    /* element k is source[I1+k] -> dest[I2+k], not lined up at the strings' ends */
    run_movn("BY SMOVN 2 of 4 bytes, source above, no overlap", 4u, STR_ADDR + 4u, 4u, STR_ADDR,
             2u, 0u, 0u, "EFCDEFGH", 2u, 2u, false, true);
    run_movn("BY SMOVN 2 bytes, no overlap", 2u, STR_ADDR, 2u, STR_ADDR + 4u, 2u, 0u, 0u,
             "ABCDABGH", 2u, 2u, false, true);
    /* unequal lengths: the source runs out, then the destination fills */
    run_movn("BY SMOVN m=5, source of 2", 2u, STR_ADDR, 4u, STR_ADDR + 4u, 5u, 0u, 0u,
             "ABCDABGH", 2u, 2u, false, false);
    run_movn("BY SMOVN m=5, destination of 2", 4u, STR_ADDR, 2u, STR_ADDR + 5u, 5u, 0u, 0u,
             "ABCDEABH", 2u, 2u, true, false);
    /* one string, I1=1 I2=3: "BCD" to places 3..5 */
    run_movn("BY SMOVN 3 bytes inside one string, I1=1 I2=3", 8u, STR_ADDR, 8u, STR_ADDR, 3u, 1u,
             3u, "ABCBCDGH", 4u, 6u, false, true);
    printf("Passed: %d\nFailed: %d\n", tests_passed, tests_failed);
    return tests_failed > 0 ? 1 : 0;
}
