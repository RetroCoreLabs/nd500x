/*
 * The two addresses a trap handler gets, for every trap that can reach one.
 *
 * ENTT stores the address of the instruction with the trap condition ("trapping P",
 * B+20) and the address to go on with ("P register", B+24); ND-05.009.4 6.4. They are
 * equal for a trap handled before or during the instruction. For one handled after it,
 * the second is the next instruction to run.
 *
 * Every case runs a real program through the fetch, decode and end-of-instruction code,
 * with a real handler: ENTT 10,20 ; W1 := 26 ; GO to itself. RetroCore has the same
 * table (TrapAddressesTests), where the ND-500 microprogram runs it.
 *
 * Which group a trap is in comes from the microprogram, CONT-STORE-10611 011050B and
 * 011062B (ND-5000: 012620B, 012624B). It differs from table 10 of the manual for
 * three: the illegal index (26) and the programmed trap (29) are handled after the
 * instruction, the error with the process switch disabled (31) before it.
 *
 * Inside a call - from the CALL until its entry instruction is done - the address is
 * that of the CALL (011075B, 011076B).
 */

#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"

#define MEMORY_SIZE   (4u * 1024u * 1024u)
#define PROGRAM       0x5000u
#define FIRST         (PROGRAM + 2u)      /* the instruction under test: after W4 := 5 */
#define TARGET        (PROGRAM + 0x20u)
#define LOCAL         0x2000u
#define DATA          (LOCAL + 8u)        /* B.8 */
#define TRAP_HANDLERS 0x3000u
#define FRAME         (TRAP_HANDLERS + 0x100u)
#define HANDLER       0x3400u
#define HANDLER_RAN   26u
#define MAX_CODE      12u
#define MAX_STEPS     400                 /* more than the time-out of SOLO needs */

typedef struct {
    int         number;
    const char *name;
    uint32_t    length;
    uint8_t     code[MAX_CODE];
    uint32_t    trapping;
    uint32_t    saved;
    uint32_t    low;
    uint32_t    high;
} TrapCase;

static const TrapCase s_cases[] = {
    /* After the instruction. */
    { 9, "overflow", 6, {0x54, 0xCF, 0x7F, 0xFF, 0xFF, 0xFF}, FIRST, FIRST + 6, 0, 0 },
    { 11, "invalid operation, F1 SQRT -1.0", 7, {0xFC, 0xD4, 0xCF, 0xC0, 0x40, 0, 0}, FIRST, FIRST + 7, 0, 0 },
    { 12, "divide by zero", 2, {0x78, 0x00}, FIRST, FIRST + 2, 0, 0 },
    { 13, "floating underflow", 12, {0x10, 0xCF, 0, 0x40, 0, 0, 0x70, 0xCF, 0, 0x40, 0, 0}, FIRST + 6, FIRST + 12, 0, 0 },
    { 14, "floating overflow", 12, {0x10, 0xCF, 0x7F, 0xC0, 0, 0, 0x70, 0xCF, 0x7F, 0xC0, 0, 0}, FIRST + 6, FIRST + 12, 0, 0 },
    { 16, "illegal operand value, W LOOP with step 0", 6, {0xFD, 0x2F, 0x42, 0x00, 0x05, 0x10}, FIRST, FIRST + 6, 0, 0 },
    { 17, "single instruction", 2, {0x0D, 0x05}, PROGRAM, FIRST, 0, 0 },
    { 18, "branch, GO", 2, {0xC0, 0x1E}, FIRST, TARGET, 0, 0 },
    { 19, "call", 6, {0xC3, 0, 0, 0x50, 0x20, 0}, FIRST, TARGET + 2, 0, 0 },
    { 21, "address trap fetch", 2, {0x0D, 0x05}, FIRST, FIRST + 2, FIRST - 1, FIRST + 1 },
    { 22, "address trap read", 2, {0x0C, 0x42}, FIRST, FIRST + 2, DATA - 1, DATA + 1 },
    { 23, "address trap write", 2, {0x20, 0x42}, FIRST, FIRST + 2, DATA - 1, DATA + 1 },
    { 24, "address zero", 6, {0x0C, 0xC4, 0, 0, 0, 0}, FIRST, FIRST + 6, 0, 0 },
    { 26, "illegal index, W1 LIND 11,0,10", 4, {0xAC, 0x0B, 0x00, 0x0A}, FIRST, FIRST + 4, 0, 0 },
    { 29, "programmed trap, ST1 := bit 29", 7, {0xFD, 0xB9, 0xCF, 0x20, 0, 0, 0}, FIRST, FIRST + 7, 0, 0 },
    { 30, "process switch disabled too long: SOLO ; GO to itself", 4, {0xFE, 0x00, 0xC0, 0x00}, FIRST + 2, FIRST + 2, 0, 0 },

    /* Before or during the instruction. */
    { 20, "breakpoint", 1, {0x02}, FIRST, FIRST, 0, 0 },
    { 25, "descriptor range", 3, {0x0C, 0xF2, 0x42}, FIRST, FIRST, 0, 0 },
    { 27, "stack overflow in ENTS", 6, {0xC3, 0, 0, 0x50, 0x20, 0}, FIRST, FIRST, 0, 0 },
    { 28, "stack underflow", 1, {0x80}, FIRST, FIRST, 0, 0 },
    { 31, "error with the process switch disabled", 2, {0x0D, 0x05}, PROGRAM, PROGRAM, 0, 0 },
    { 32, "index scaling", 3, {0x0C, 0xE2, 0x00}, FIRST, FIRST, 0, 0 },
    { 33, "illegal instruction code", 1, {0x00}, FIRST, FIRST, 0, 0 },
    { 33, "the highest number goes first: SOLO ; an illegal code, also 31", 3, {0xFE, 0x00, 0x00}, FIRST + 2, FIRST + 2, 0, 0 },
    { 34, "illegal operand specifier, W1 =: 5", 2, {0x20, 0x05}, FIRST, FIRST, 0, 0 },
    { 35, "instruction sequence, ENTS without a call", 2, {0xB8, 0x14}, FIRST, FIRST, 0, 0 },
    { 35, "instruction sequence, CALL to W4 := 5", 6, {0xC3, 0, 0, 0x50, 0x22, 0}, FIRST, FIRST, 0, 0 },
    { 35, "instruction sequence, CALLG to W4 := 5", 7, {0xB5, 0xCF, 0, 0, 0x50, 0x22, 0}, FIRST, FIRST, 0, 0 },
};

static void prepare(Nd500Machine *machine, Nd500Cpu *cpu, const TrapCase *c)
{
    static const uint8_t enter_small[] = {0xB8, 0x14};                          /* ENTS 20 */
    static const uint8_t enter_large[] = {0xB8, 0xCF, 0x00, 0x10, 0x00, 0x00};  /* ENTS, past TOS */
    const uint8_t *enter = (c->number == 27) ? enter_large : enter_small;
    const uint32_t enter_length = (c->number == 27) ? sizeof enter_large : sizeof enter_small;

    for (uint32_t i = 0; i < 0x40u; i += 2u) {
        nd500_bus_write8(machine, PROGRAM + i, 0x0F);                           /* W4 := 5 */
        nd500_bus_write8(machine, PROGRAM + i + 1u, 0x05);
    }
    for (uint32_t i = 0; i < c->length; i++) {
        nd500_bus_write8(machine, FIRST + i, c->code[i]);
    }
    for (uint32_t i = 0; i < enter_length; i++) {
        nd500_bus_write8(machine, TARGET + i, enter[i]);
    }

    nd500_bus_write32(machine, TRAP_HANDLERS + (uint32_t)c->number * 4u, HANDLER);
    nd500_bus_write32(machine, HANDLER, 0xBC10200Cu);                           /* ENTT 10,20 ; W1 := */
    nd500_bus_write32(machine, HANDLER + 4u, 0x1AC00000u);                      /* 26 ; GO to itself */
    nd500_bus_write32(machine, DATA, (c->number == 25) ? 2u : (c->number == 19) ? 0x6000u : 0u);
    nd500_bus_write32(machine, DATA + 4u, 0x2100u);

    cpu->PC = PROGRAM;
    cpu->B = LOCAL;
    cpu->TOS = 0x7000u;
    cpu->THA = TRAP_HANDLERS;
    cpu->LL = c->low;
    cpu->HL = c->high;
    cpu->I[0] = 0x7FFFFFFFu;
    cpu->I[2] = 0x40000000u;                                                    /* the index */
    if (c->number < 32) {
        cpu->OTE1 = 1u << c->number;
    } else {
        cpu->OTE2 = 1u << (c->number - 32);
    }
    if (c->number == 31) {
        cpu->ST1 |= (uint32_t)TRAP_DE;                                          /* on before the first instruction */
    }
}

/* Runs one case. Returns true when the handler ran and both addresses are right. */
static bool run_case(const TrapCase *c)
{
    static Nd500Machine machine;
    static Nd500Cpu cpu;
    memset(&machine, 0, sizeof machine);
    memset(&cpu, 0, sizeof cpu);
    nd500_machine_init(&machine, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &machine);
    nd500_trap_clear();
    prepare(&machine, &cpu, c);
    machine.run_flag = 1;

    for (int step = 0; step < MAX_STEPS && machine.run_flag != 0; step++) {
        if (!nd500_cpu_step(&cpu)) {
            break;
        }
    }

    const uint32_t trapping = nd500_bus_read32(&machine, FRAME + 20u);
    const uint32_t saved = nd500_bus_read32(&machine, FRAME + 24u);
    const bool right = (cpu.I[0] == HANDLER_RAN) && (trapping == c->trapping) && (saved == c->saved);
    printf("  %s: %2d %s", right ? "PASS" : "FAIL", c->number, c->name);
    if (!right) {
        printf(" - handler %s, trapping P %X (expected %X), saved P %X (expected %X)",
               (cpu.I[0] == HANDLER_RAN) ? "ran" : "did not run", trapping, c->trapping, saved, c->saved);
    }
    printf("\n");

    nd500_trap_clear();
    nd500_cpu_free(&cpu);
    nd500_machine_free(&machine);
    return right;
}

int main(void)
{
    const size_t count = sizeof s_cases / sizeof s_cases[0];
    size_t failed = 0;

    printf("=== The addresses a trap handler gets ===\n");
    for (size_t i = 0; i < count; i++) {
        if (!run_case(&s_cases[i])) {
            failed++;
        }
    }
    printf("\n%zu of %zu right\n", count - failed, count);
    return (failed == 0) ? 0 : 1;
}
