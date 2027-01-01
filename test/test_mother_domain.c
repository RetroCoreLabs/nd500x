/*
 * The way of a trap to the mother domain in a machine with a domain information table
 * (ND-05.009.4 6.3; ND-5000 microprogram 013730B-014007B, RETT 014435B-014463B).
 *
 *  - The domain itself handles the trap when its own enable is on. Else its mother does, when her
 *    child enable (CTE) has the bit and she is not in a handler; else her mother in turn.
 *  - The handler table is the one in the table of the handling domain (word 266B).
 *  - RETT ends the handler in the domain that handled it.
 *
 * The program is a word negation that overflows, in domain 3. Its mother is 2, hers is 1, and 1 is
 * the top. Each domain has its own handler table and its own handler (ENTT, RETT).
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

#define MEMORY_SIZE   (1024 * 1024)
#define PROGRAM       0x2000u
#define TABLE         0x40000u
#define CHILD         3u
#define MOTHER        2u
#define TOP           1u
#define OVERFLOW_BIT  (1u << 9)
#define ENTRY(d)      (TABLE + (d) * 256u)
#define VECTORS(d)    (0x10000u + (d) * 0x1000u)
#define HANDLER(d)    (0x20000u + (d) * 0x100u)
#define AT_CTE1       158u
#define AT_MTE1       166u
#define AT_THA        182u
#define AT_MOTHER     186u
#define AT_IN_HANDLER 187u

static Nd500Machine m;
static Nd500Cpu cpu;

static void build(void)
{
    memset(&m, 0, sizeof m);
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    cpu.generation = ND500_GENERATION_ND5000;   /* the flag "in a handler" is in the table on this machine */
    nd500_trap_clear();
    const uint8_t handler[] = { 0xBC, 0xCD, 0x7F, 0xCD, 0x7F, 0x83 };   /* ENTT, RETT */
    for (uint32_t d = TOP; d <= CHILD; d++) {
        nd500_bus_write32(&m, VECTORS(d) + 9u * 4u, HANDLER(d));
        for (uint32_t i = 0; i < sizeof handler; i++) nd500_bus_write8(&m, HANDLER(d) + i, handler[i]);
        nd500_bus_write32(&m, ENTRY(d) + AT_THA, VECTORS(d));
        nd500_bus_write8(&m, ENTRY(d) + AT_MOTHER, (uint8_t)(d == TOP ? TOP : d - 1u));
    }
    nd500_bus_write8(&m, PROGRAM, 0x90u);                 /* W1 NEG */
    nd500_bus_write8(&m, PROGRAM + 1u, 0x90u);
    nd500_bus_write32(&m, ENTRY(CHILD) + AT_MTE1, OVERFLOW_BIT);   /* a mother takes it */
    cpu.DITBASE = TABLE;
    cpu.dit_configured = true;
    cpu.CED = CHILD;
    cpu.CAD = CHILD;
    cpu.THA = VECTORS(CHILD);
    cpu.TOS = 0x30000u;
    cpu.PC = PROGRAM;
    cpu.I[0] = 0x80000000u;                               /* its negation overflows */
}

static void test_mother(void)
{
    printf("\nThe mother takes it\n");
    build();
    nd500_bus_write32(&m, ENTRY(MOTHER) + AT_CTE1, OVERFLOW_BIT);
    nd500_bus_write32(&m, ENTRY(TOP) + AT_CTE1, OVERFLOW_BIT);
    nd500_cpu_step(&cpu);
    CHECK(cpu.CED == MOTHER && cpu.CAD == CHILD, "the mother executes, the child is the alternative domain");
    CHECK(cpu.PC == HANDLER(MOTHER), "through the handler table of HER table entry");
    CHECK(nd500_bus_read8(&m, ENTRY(MOTHER) + AT_IN_HANDLER) == 1u, "she is in a handler");
    nd500_cpu_step(&cpu);                                 /* ENTT */
    CHECK(cpu.B == VECTORS(MOTHER) + 256u, "the frame is hers");
    nd500_cpu_step(&cpu);                                 /* RETT */
    CHECK(cpu.CED == CHILD && cpu.PC == PROGRAM + 1u, "back in the child, after the instruction");
    CHECK(nd500_bus_read8(&m, ENTRY(MOTHER) + AT_IN_HANDLER) == 0u, "the mother is not in a handler any more");
    CHECK(cpu.THA == VECTORS(CHILD), "the child has its own handler table again");
}

static void test_grandmother(void)
{
    printf("\nThe mother has not the child enable, her mother has\n");
    build();
    nd500_bus_write32(&m, ENTRY(TOP) + AT_CTE1, OVERFLOW_BIT);
    nd500_cpu_step(&cpu);
    CHECK(cpu.CED == TOP && cpu.PC == HANDLER(TOP), "the next one up handles it");

    printf("\nThe mother is in a handler\n");
    build();
    nd500_bus_write32(&m, ENTRY(MOTHER) + AT_CTE1, OVERFLOW_BIT);
    nd500_bus_write8(&m, ENTRY(MOTHER) + AT_IN_HANDLER, 1u);
    nd500_bus_write32(&m, ENTRY(TOP) + AT_CTE1, OVERFLOW_BIT);
    nd500_cpu_step(&cpu);
    CHECK(cpu.CED == TOP && cpu.PC == HANDLER(TOP), "the next one up handles it");
}

static void test_own(void)
{
    printf("\nThe child has its own enable\n");
    build();
    nd500_bus_write32(&m, ENTRY(MOTHER) + AT_CTE1, OVERFLOW_BIT);
    cpu.OTE1 = OVERFLOW_BIT;
    nd500_cpu_step(&cpu);
    CHECK(cpu.CED == CHILD && cpu.PC == HANDLER(CHILD), "it handles the trap itself");
}

static uint32_t reported;
static int report(void* ctx, uint16_t trap, uint32_t pc, uint32_t address)
{
    (void)ctx; (void)pc; (void)address;
    reported = trap;
    return 1;
}

static void test_nobody(void)
{
    printf("\nNo domain up the chain has the child enable\n");
    build();
    reported = 0;
    cpu.trap_sink = report;
    nd500_cpu_step(&cpu);
    CHECK(reported == 9u && cpu.CED == CHILD, "it is reported to the ND-100");
}

int main(void)
{
    printf("=== Traps to the mother domain ===\n");
    test_mother();
    test_grandmother();
    test_own();
    test_nobody();
    printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}
