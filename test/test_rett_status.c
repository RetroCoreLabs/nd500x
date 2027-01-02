/*
 * Which status a trap handler can give back with RETT (ND-05.009.4 6.4 and 13.11; ND-500
 * microprogram 011737B-012024B, ND-5000 014347B-014516B).
 *
 *  - ENTT writes the status in the frame, where the handler may change it, and once more outside
 *    the frame. Bits 5-17 and 19-29 come from the frame, the others and ST2 from the copy.
 *  - A trap bit that the handler sets in the frame is on after the return.
 *  - RETT does not ask whether a handler is active.
 *  - RETT loads THA from the frame, but not PS, CED, CAD, CTE, MTE and TEMM.
 *  - The frame has a copy of ten words of the program.
 *
 * The program runs through nd500_cpu_step(): a word addition that overflows, a handler that is
 * ENTT and RETT, and a change to the frame in between.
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
#define THA_BASE      0x6000u
#define FRAME         (THA_BASE + 256u)
#define HANDLER_AT    0x7000u
#define TABLE         0x40000u
#define NEG_W1        0x90u          /* one byte, no operands */
#define ENTT          0xBCu
#define RETT          0x83u
#define BIT(n)        (1u << (n))
#define ST1_IN_FRAME  (FRAME + 88u)
#define ST2_IN_FRAME  (FRAME + 92u)

static Nd500Machine m;
static Nd500Cpu cpu;
/* The machine the next enter_handler makes. */
static Nd500Generation machine_kind = ND500_GENERATION_ND500;
#define LOW_LIMIT     0x80000u
#define HIGH_LIMIT    0x80010u

/* The program has just trapped (overflow, enabled) and the handler's ENTT has run. */
static bool enter_handler(uint32_t status, bool with_table)
{
    memset(&m, 0, sizeof m);
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);
    cpu.generation = machine_kind;
    cpu.LL = LOW_LIMIT;
    cpu.HL = HIGH_LIMIT;
    nd500_trap_clear();
    nd500_bus_write8(&m, PROGRAM, NEG_W1);
    nd500_bus_write8(&m, PROGRAM + 1u, NEG_W1);
    for (uint32_t i = 2u; i < 44u; i++) nd500_bus_write8(&m, PROGRAM + i, (uint8_t)(i - 1u));
    nd500_bus_write32(&m, THA_BASE + 9u * 4u, HANDLER_AT);
    const uint8_t handler[] = { ENTT, 0xCD, 0x7F, 0xCD, 0x7F, RETT };
    for (uint32_t i = 0; i < sizeof handler; i++) nd500_bus_write8(&m, HANDLER_AT + i, handler[i]);
    cpu.PC = PROGRAM;
    cpu.THA = THA_BASE;
    cpu.OTE1 = BIT(9);
    cpu.TOS = 0x9000u;
    cpu.ST1 = status;
    cpu.ST2 = 0x40u;
    cpu.I[0] = 0x80000000u;          /* its negation overflows */
    if (with_table) { cpu.DITBASE = TABLE; cpu.dit_configured = true; }
    m.run_flag = 1;
    return nd500_cpu_step(&cpu) && cpu.PC == HANDLER_AT && nd500_cpu_step(&cpu) && cpu.B == FRAME;
}

static void change_the_frame(void)
{
    /* The handler takes privilege, turns PSD on, adds K, takes floating underflow away. */
    uint32_t st = nd500_bus_read32(&m, ST1_IN_FRAME);
    nd500_bus_write32(&m, ST1_IN_FRAME, (st | BIT(1) | BIT(4) | BIT(8)) & ~BIT(13));
    nd500_bus_write32(&m, ST2_IN_FRAME, 0x3Fu);
}

int main(void)
{
    for (int table = 0; table < 2; table++) {
        printf("=== %s ===\n", table ? "with a domain information table" : "without a table");
        CHECK(enter_handler(BIT(13), table != 0), "the handler is entered");
        change_the_frame();
        cpu.trap_saved_OTE1 = BIT(9);
        bool on = nd500_cpu_step(&cpu);
        printf("  after RETT: PC=0x%X ST1=0x%08X ST2=0x%X\n", cpu.PC, cpu.ST1, cpu.ST2);
        CHECK(on && cpu.PC == PROGRAM + 1u, "RETT goes on after the instruction that trapped");
        CHECK((cpu.ST1 & BIT(1)) == 0u, "privilege written in the frame is not taken");
        CHECK((cpu.ST1 & BIT(4)) == 0u, "process switch disabled written in the frame is not taken");
        CHECK((cpu.ST1 & BIT(8)) != 0u, "K written in the frame is taken");
        CHECK((cpu.ST1 & BIT(13)) == 0u, "a status bit taken away in the frame is away");
        CHECK(cpu.ST2 == 0x40u, "ST2 in the frame is not taken");
        nd500_machine_free(&m);
    }

    /* ENTT: the ND-500 switches the address limits off for the handler (HL := LL, 012540B-012543B);
     * the ND-5000 leaves them. RETT: bit 18 comes from the frame and bit 20 from the kept copy on
     * the ND-500 (011770B, 07773777740B); on the ND-5000 it is the other way round (014425B,
     * 07776777740B). Only bit 20 is looked at: bit 18 is the branch trap bit, which every
     * instruction sets or clears anew, so it is off again when RETT has ended. */
    for (int kind = 0; kind < 2; kind++) {
        machine_kind = kind == 0 ? ND500_GENERATION_ND500 : ND500_GENERATION_ND5000;
        printf("=== %s ===\n", kind == 0 ? "ND-500" : "ND-5000");
        CHECK(enter_handler(0u, false), "the handler is entered");
        CHECK(cpu.LL == LOW_LIMIT && cpu.HL == (kind == 0 ? LOW_LIMIT : HIGH_LIMIT),
              kind == 0 ? "ENTT makes HL equal to LL" : "ENTT leaves HL");
        uint32_t st = nd500_bus_read32(&m, ST1_IN_FRAME);
        nd500_bus_write32(&m, ST1_IN_FRAME, st | BIT(18) | BIT(20));
        cpu.trap_saved_OTE1 = BIT(9);
        bool on = nd500_cpu_step(&cpu);
        printf("  after RETT: PC=0x%X ST1=0x%08X\n", cpu.PC, cpu.ST1);
        CHECK(on && ((cpu.ST1 & BIT(20)) != 0u) == (kind == 1), "bit 20 of the frame is taken by the ND-5000 only");
        nd500_machine_free(&m);
    }
    machine_kind = ND500_GENERATION_ND500;

    printf("=== a trap bit set in the frame, its trap not enabled ===\n");
    CHECK(enter_handler(0u, false), "the handler is entered");
    nd500_bus_write32(&m, ST1_IN_FRAME, nd500_bus_read32(&m, ST1_IN_FRAME) | BIT(9));
    cpu.trap_saved_OTE1 = 0u;
    CHECK(nd500_cpu_step(&cpu) && (cpu.ST1 & BIT(9)) != 0u, "the bit is on after the return");
    nd500_machine_free(&m);

    printf("=== the same, its trap enabled ===\n");
    CHECK(enter_handler(0u, false), "the handler is entered");
    nd500_bus_write32(&m, ST1_IN_FRAME, nd500_bus_read32(&m, ST1_IN_FRAME) | BIT(9));
    CHECK(nd500_cpu_step(&cpu) && cpu.PC == HANDLER_AT, "the trap comes again at once");
    nd500_machine_free(&m);

    printf("=== RETT with no handler active ===\n");
    CHECK(enter_handler(0u, false), "a frame is made");
    nd500_set_in_trap_handler(&cpu, false);
    cpu.OTE1 = 0x1000u;
    CHECK(nd500_cpu_step(&cpu) && cpu.PC == PROGRAM + 1u && (cpu.ST2 & 8u) == 0u,
          "the registers are loaded, no trap");
    CHECK(cpu.OTE1 == 0x1000u, "the trap enables stay");
    nd500_machine_free(&m);

    /* The own trap enables inside a handler. Norsk Data's test program N500-VERIFY, module
     * ERBE-ENTT, loads one enable bit, causes the trap, stores OTE1 in the handler and compares it
     * with the bit it loaded. The ND-500 microprogram reads and writes the word of the process
     * with no test of the mark "inside a trap handler" (000500B, 012461B; 012506B, 012516B), and
     * RETT only takes the mark off (011756B, 011757B). */
    for (int kind = 0; kind < 2; kind++) {
        machine_kind = kind == 0 ? ND500_GENERATION_ND500 : ND500_GENERATION_ND5000;
        printf("=== own trap enables inside a handler, %s ===\n", kind == 0 ? "ND-500" : "ND-5000");
        CHECK(enter_handler(0u, false), "the handler is entered");
        /* OTE1 =: R2, OTE1 := R3, OTE1 =: R4, RETT */
        const uint8_t rest[] = { 0xFD, 0xC5, 0xD1, 0xFD, 0xBB, 0xD2, 0xFD, 0xC5, 0xD3, RETT };
        for (uint32_t i = 0; i < sizeof rest; i++) nd500_bus_write8(&m, HANDLER_AT + 5u + i, rest[i]);
        cpu.TEMM1 = 0xFFFFFFFFu;
        cpu.I[1] = 0xDEADBEEFu;
        cpu.I[2] = 0x1000u;
        cpu.I[3] = 0xDEADBEEFu;
        CHECK(nd500_cpu_step(&cpu) && cpu.I[1] == BIT(9), "OTE1 =: gives the bits from before the trap");
        CHECK(cpu.OTE1 == 0u, "own traps are off while the handler runs");
        CHECK(nd500_cpu_step(&cpu) && cpu.OTE1 == 0u, "own traps are still off after OTE1 :=");
        CHECK(nd500_cpu_step(&cpu) && cpu.I[3] == 0x1000u, "the loaded word is read back in the handler");
        CHECK(nd500_cpu_step(&cpu) && cpu.PC == PROGRAM + 1u, "RETT goes on after the instruction that trapped");
        CHECK(cpu.OTE1 == 0x1000u, "the value loaded in the handler is in force after the return");
        nd500_machine_free(&m);
    }
    machine_kind = ND500_GENERATION_ND500;

    printf("=== SETE and CLTE inside a handler ===\n");
    CHECK(enter_handler(0u, false), "the handler is entered");
    {
        /* SETE $12, CLTE $9, OTE1 =: R2 */
        const uint8_t rest[] = { 0xFD, 0x39, 0x0C, 0xFD, 0x3A, 0x09, 0xFD, 0xC5, 0xD1 };
        for (uint32_t i = 0; i < sizeof rest; i++) nd500_bus_write8(&m, HANDLER_AT + 5u + i, rest[i]);
        cpu.TEMM1 = 0xFFFFFFFFu;
        cpu.I[1] = 0xDEADBEEFu;
        CHECK(nd500_cpu_step(&cpu) && nd500_cpu_step(&cpu) && nd500_cpu_step(&cpu) && cpu.I[1] == BIT(12),
              "bit 12 on and bit 9 off in the kept word");
        CHECK(cpu.OTE1 == 0u, "own traps are off while the handler runs");
    }
    nd500_machine_free(&m);

    for (int kind = 0; kind < 2; kind++) {
        machine_kind = kind == 0 ? ND500_GENERATION_ND500 : ND500_GENERATION_ND5000;
        for (int table = 0; table < 2; table++) {
            printf("=== the rest of the frame, %s, %s ===\n", kind == 0 ? "ND-500" : "ND-5000",
                   table ? "with a domain information table" : "without a table");
            CHECK(enter_handler(0u, table != 0), "the handler is entered");
            CHECK(nd500_bus_read32(&m, FRAME + 112u) == THA_BASE, "THA is in the frame");
            CHECK(nd500_bus_read32(&m, FRAME + 180u) == ((uint32_t)NEG_W1 << 24 | (uint32_t)NEG_W1 << 16 | 0x0102u),
                  "the first word of the program");
            CHECK(nd500_bus_read32(&m, FRAME + 180u + 36u) == 0x23242526u, "the tenth word of the program");
            /* arg20, 25, 26 and 33 to 38 */
            static const uint32_t not_loaded[] = { 96u, 116u, 120u, 148u, 152u, 156u, 160u, 164u, 168u };
            for (uint32_t i = 0; i < sizeof not_loaded / sizeof not_loaded[0]; i++)
                nd500_bus_write32(&m, FRAME + not_loaded[i], 7u);
            cpu.THA = 0xFFFFFFFFu;
            cpu.ST1 |= BIT(29);
            CHECK(nd500_cpu_step(&cpu) && cpu.PC == PROGRAM + 1u, "RETT goes on after the instruction that trapped");
            CHECK(cpu.THA == THA_BASE, "THA comes from the frame");
            CHECK(cpu.PS == 0u && cpu.CED == 0u && cpu.CAD == 0u, "PS, CED and CAD do not");
            CHECK(cpu.CTE1 == 0u && cpu.CTE2 == 0u && cpu.MTE1 == 0u && cpu.MTE2 == 0u && cpu.TEMM1 == 0u && cpu.TEMM2 == 0u,
                  "CTE, MTE and TEMM do not");
            CHECK(((cpu.ST1 & BIT(29)) != 0u) == (kind == 1),
                  "a programmed trap of the handler is still on in the ND-5000 only");
            nd500_machine_free(&m);
        }
    }
    machine_kind = ND500_GENERATION_ND500;

    printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
