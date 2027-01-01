/*
 * A call to a routine in another domain, the return from it, and what stops it (ND-05.009.4
 * 4.2.3.3 c, 4.2.5.2 and 13.10 ENTM; ND-5000 microprogram CALL_DOM 004020B-004071B, ENTM
 * 004102B-004143B, RET_DOM02 004440B-004465B, and the trap entry 012643B-012651B).
 *
 * Domain 2 calls routine 0 of its segment 5. That segment is indirect: domain 1, segment 1. Word 0
 * of that segment is the number of routines, word 1 the address of routine 0, an ENTM.
 */
#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/machine/machine_protos.h"

static int tests_passed = 0;
static int tests_failed = 0;
#define CHECK(cond, name) do { \
    if (cond) { printf("  PASS: %s\n", name); tests_passed++; } \
    else      { printf("  FAIL: %s\n", name); tests_failed++; } \
} while (0)

#define MEMORY_SIZE    (1024 * 1024)
#define PAGE_BYTES     0x800u
#define SEGMENTS       0x30000u           /* the physical segment table */
#define TABLE          0x38000u           /* the domain information tables */
#define CALLER         2u
#define CALLED         1u
#define ENTRY(d)       (TABLE + (d) * 256u)
#define AT(segment)    ((uint32_t)(segment) << SGSHIFT)

#define ROUTINE_PSN    9u                 /* each physical segment is one page */
#define PROGRAM_PSN    10u
#define DATA_PSN       11u
#define STACK_PSN      12u
#define PAGE_OF(psn)   (0x40u + (psn))
#define PHYS(psn, offset) (PAGE_OF(psn) * PAGE_BYTES + (offset))

#define CALL_AT        (AT(4) + 0x10u)
#define RETURN_AT      (CALL_AT + 6u)
#define ROUTINE        (AT(1) + 0x40u)
#define CALLER_B       (AT(6) + 0x100u)
#define STACK          (AT(2) + 0x200u)

/* The words of a table this test looks at. */
#define AT_CALLING     128u
#define AT_CALLING_ALT 129u
#define AT_CALL_P      131u
#define AT_CALL_B      135u
#define AT_OTE1        150u
#define AT_MTE1        166u
#define AT_MOTHER      186u
#define AT_TOS         188u
#define AT_LL          192u
#define AT_HL          196u

#define STACK_OVERFLOW 27u
#define SEQUENCE_ERROR 35u
#define PAGE_FAULT     38u

static Nd500Machine m;
static Nd500Cpu cpu;
static uint32_t reported_trap;
static uint32_t reported_p;
static uint32_t reports;

/* The ND-100: takes every trap nobody in the ND-500 handles. */
static int take_trap(void* ctx, uint16_t number, uint32_t p, uint32_t address)
{
    (void)ctx;
    (void)address;
    reported_trap = number;
    reported_p = p;
    reports++;
    return 1;
}

static void put(uint32_t at, const uint8_t* bytes, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) nd500_bus_write8(&m, at + i, bytes[i]);
}

static void capability(uint32_t domain, bool data, uint32_t segment, uint32_t value)
{
    const uint32_t at = ENTRY(domain) + (data ? 64u : 0u) + segment * 2u;
    nd500_bus_write8(&m, at, (uint8_t)(value >> 8));
    nd500_bus_write8(&m, at + 1u, (uint8_t)value);
}

/* The first use of a page is not in memory when absent. */
static void page(uint32_t psn, bool present)
{
    nd500_bus_write32(&m, SEGMENTS + psn * 4u,
                      present ? ((uint32_t)PS_AZI << 30) | PAGE_OF(psn) : 0u);
}

static void build(void)
{
    memset(&m, 0, sizeof m);
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    nd500_trap_clear();
    reports = reported_trap = reported_p = 0;

    cpu.PSTP = SEGMENTS;
    cpu.DITBASE = TABLE;
    cpu.dit_configured = true;
    nd500_mmu_set_pst_entry(&cpu, 100, PS_AZI, 0x1234);   /* makes the processor's own tables */
    nd500_mmu_enable(&cpu);
    m.mmu_enabled = 1;
    for (uint32_t psn = ROUTINE_PSN; psn <= STACK_PSN; psn++) page(psn, true);

    capability(CALLER, false, 4, PROGRAM_PSN);
    capability(CALLER, false, 5, PC_IND | (CALLED << 5) | 1u);
    capability(CALLER, true, 6, DC_WRP | DATA_PSN);
    capability(CALLED, false, 1, ROUTINE_PSN);
    capability(CALLED, true, 1, DC_WRP | ROUTINE_PSN);
    capability(CALLED, true, 2, DC_WRP | STACK_PSN);
    nd500_bus_write8(&m, ENTRY(CALLER) + AT_MOTHER, CALLER);
    nd500_bus_write8(&m, ENTRY(CALLED) + AT_MOTHER, CALLED);
    nd500_bus_write32(&m, ENTRY(CALLED) + AT_TOS, 0x11111111u);
    nd500_bus_write32(&m, ENTRY(CALLED) + AT_LL, 0x22222222u);
    nd500_bus_write32(&m, ENTRY(CALLED) + AT_HL, 0x33333333u);

    const uint8_t call[] = { 0xC3, 0x28, 0x00, 0x00, 0x00, 0x00, 0x90 };   /* CALL 5'0,0; W1 NEG */
    const uint8_t routine[] = { 0xDF, 0x10, 0x00, 0x02, 0x00, 0xCE, 0x00, 0x40, 0xCE, 0x01, 0x00,
                                0x80 };                          /* ENTM 2'1000B,100B,400B; RET */
    put(PHYS(PROGRAM_PSN, 0x10u), call, sizeof call);
    put(PHYS(ROUTINE_PSN, 0x40u), routine, sizeof routine);
    nd500_bus_write32(&m, PHYS(ROUTINE_PSN, 0u), 1u);
    nd500_bus_write32(&m, PHYS(ROUTINE_PSN, 4u), ROUTINE);
    nd500_bus_write32(&m, PHYS(DATA_PSN, 0x108u), AT(6) + 0x180u);          /* the caller's SP */
    nd500_bus_write32(&m, PHYS(DATA_PSN, 0x180u), 0xCAFECAFEu);             /* and what is there */

    cpu.CED = CALLER;
    cpu.CAD = CALLER;
    cpu.PC = CALL_AT;
    cpu.B = CALLER_B;
    cpu.L = 0x77777777u;
    cpu.TOS = 0x44444444u;
    cpu.LL = 0x55555555u;
    cpu.HL = 0x66666666u;
    (void)nd500_cpu_set_trap_sink(&cpu, take_trap, NULL);
    m.run_flag = 1;
}

static void step(void)
{
    m.run_flag = 1;
    m.stop_reason = STOP_NONE;
    nd500_trap_clear();
    nd500_cpu_step(&cpu);
}

static uint32_t table_word(uint32_t domain, uint32_t at)
{
    return nd500_bus_read32(&m, ENTRY(domain) + at);
}

static bool caller_untouched(void)
{
    return cpu.CED == CALLER && cpu.CAD == CALLER && cpu.B == CALLER_B && cpu.L == 0x77777777u &&
           cpu.TOS == 0x44444444u && cpu.LL == 0x55555555u && cpu.HL == 0x66666666u;
}

static bool save_area_free(void)
{
    return table_word(CALLED, AT_CALL_P) == 0u && table_word(CALLED, AT_CALL_B) == 0u;
}

static void check_entered(void)
{
    CHECK(cpu.CED == CALLED && cpu.CAD == CALLER, "the called domain executes, the caller is its alternative");
    CHECK(cpu.B == STACK && cpu.TOS == STACK + 0x100u, "B and TOS are those of the new stack");
    CHECK(cpu.L == 0u, "L is zero");
    CHECK(cpu.LL == 0x22222222u && cpu.HL == 0x33333333u, "LL and HL come from the table of the called domain");
    CHECK(nd500_bus_read32(&m, PHYS(STACK_PSN, 0x200u)) == 0u &&
          nd500_bus_read32(&m, PHYS(STACK_PSN, 0x204u)) == 0u, "PREVB and RETA are zero");
    CHECK(nd500_bus_read8(&m, ENTRY(CALLED) + AT_CALLING) == CALLER &&
          nd500_bus_read8(&m, ENTRY(CALLED) + AT_CALLING_ALT) == CALLER &&
          table_word(CALLED, AT_CALL_P) == RETURN_AT && table_word(CALLED, AT_CALL_B) == CALLER_B,
          "the save area holds the caller's domain, alternative domain, P and B");
    CHECK(table_word(CALLER, AT_TOS) == 0x44444444u && table_word(CALLER, AT_LL) == 0x55555555u &&
          table_word(CALLER, AT_HL) == 0x66666666u, "TOS, LL and HL are in the table of the caller");
    CHECK(nd500_bus_read32(&m, PHYS(DATA_PSN, 0x180u)) == 0xCAFECAFEu, "nothing on the stack of the caller");
}

static void test_call_and_return(void)
{
    printf("\nThe call and the return\n");
    build();
    step();
    CHECK(cpu.PC == ROUTINE && reports == 0u, "CALL goes to the routine the vector names");
    CHECK(save_area_free(), "the save area is not written before ENTM is done");
    step();
    CHECK(reports == 0u, "ENTM makes no trap");
    check_entered();
    step();
    CHECK(cpu.PC == RETURN_AT && reports == 0u, "RET goes on after the CALL");
    CHECK(cpu.CED == CALLER && cpu.CAD == CALLER && cpu.B == CALLER_B, "in the domain of the caller, with its B");
    CHECK(cpu.TOS == 0x44444444u && cpu.LL == 0x55555555u && cpu.HL == 0x66666666u, "with its TOS, LL and HL");
    CHECK(save_area_free(), "the domain may be called again");
}

/* The page of psn is away when the instruction after before_steps steps uses it. */
static void test_page_fault(uint32_t psn, uint32_t before_steps, const char* what)
{
    printf("\nA page fault: %s\n", what);
    build();
    page(psn, false);
    for (uint32_t i = 0; i < before_steps; i++) step();
    CHECK(reports == 0u, "no trap before it");
    step();
    CHECK(reports == 1u && reported_trap == PAGE_FAULT, "a page fault");
    CHECK(reported_p == CALL_AT, "it names the CALL");
    CHECK(caller_untouched(), "the process is in the domain of the caller, its registers as before the CALL");
    CHECK(save_area_free(), "the save area is free");

    page(psn, true);
    cpu.PC = reported_p;
    step();
    step();
    CHECK(reports == 1u, "done again, the CALL makes no trap");
    check_entered();
}

static void test_overflow(bool enabled)
{
    printf("\nENTM with a stack overflow, %s\n", enabled ? "the trap enabled by the caller" : "the trap not enabled");
    build();
    const uint8_t demand[] = { 0x01, 0x00 };
    put(PHYS(ROUTINE_PSN, 0x46u), demand, sizeof demand);            /* as much as the whole stack */
    /* The other domain enables it the other way round: that must not count. */
    nd500_bus_write32(&m, ENTRY(CALLED) + AT_MTE1, enabled ? 0u : 1u << STACK_OVERFLOW);
    if (enabled) cpu.OTE1 = 1u << STACK_OVERFLOW;
    step();
    step();
    if (enabled) {
        CHECK(reports == 1u && reported_trap == STACK_OVERFLOW && reported_p == CALL_AT, "the trap names the CALL");
        CHECK(caller_untouched(), "in the domain of the caller");
        CHECK(save_area_free(), "the save area is free");
    } else {
        CHECK(reports == 0u, "no trap");
        CHECK((cpu.ST1 & (1u << STACK_OVERFLOW)) != 0u, "the status bit is set");
        check_entered();
    }
}

static void expect_sequence_error(void)
{
    step();
    CHECK(reports == 1u && reported_trap == SEQUENCE_ERROR, "an instruction sequence error");
    CHECK(reported_p == CALL_AT, "it names the CALL");
    CHECK(caller_untouched(), "the process is in the domain of the caller");
}

static void test_refused(void)
{
    printf("\nThe domain is already called\n");
    build();
    nd500_bus_write32(&m, ENTRY(CALLED) + AT_CALL_P, 0x1234u);
    expect_sequence_error();

    printf("\nThe routine number is past the vector\n");
    build();
    nd500_bus_write8(&m, PHYS(PROGRAM_PSN, 0x14u), 1u);
    expect_sequence_error();

    printf("\nThe routine does not begin with ENTM\n");
    build();
    nd500_bus_write8(&m, PHYS(ROUTINE_PSN, 0x40u), 0xB8u);           /* ENTS */
    expect_sequence_error();
}

int main(void)
{
    printf("=== Calls into another domain ===\n");
    test_call_and_return();
    test_page_fault(ROUTINE_PSN, 0u, "the vector of the called segment");
    test_page_fault(STACK_PSN, 1u, "the new stack, in ENTM");
    test_overflow(false);
    test_overflow(true);
    test_refused();
    printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
