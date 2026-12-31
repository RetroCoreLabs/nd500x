/*
 * Descriptor addressing, DESC(<operand>)(Rn), and the type an operand is addressed at.
 *
 * ND-05.009.4 8.15: a descriptor is two words, the number of elements and the address of element 0.
 * The element Rn is addressed, a data access counts Rn, the last element sets K, and outside the
 * array K and the descriptor range bit (25) are set. Without the trap the access is carried out.
 * With it the instruction is not, and the handler gets the registers as they were before it
 * (CONT-STORE-10611 565B-616B, trap entry 627B).
 *
 * The expected values are worked out from the manual. RetroCore has the same table for the
 * microprogram of the ND-500 (DescriptorOperandTests).
 */

#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/machine/machine_protos.h"

#define MEMORY_SIZE (4u * 1024u * 1024u)
#define PROGRAM     0x5000u
#define LOCAL       0x2000u
#define ARRAY       (LOCAL + 0x40u)
#define TABLE       (LOCAL + 0x80u)       /* an array of descriptors */
#define VECTORS     0x3000u
#define HANDLER     0x3400u
#define MAX_CODE    12u
#define K_BIT       (1u << 8)
#define DR_BIT      (1u << 25)
#define NO_TRAP     0u
#define KEEP        0xFFFFFFFFu           /* I1: the value from before the instruction */
#define OLD_I1      0xCAFE0001u

typedef struct {
    const char *name;
    uint32_t    length;                   /* of the code */
    uint8_t     code[MAX_CODE];
    uint32_t    elements;                 /* in the array */
    uint32_t    index;                    /* I3 */
    uint32_t    status;                   /* K and bit 25 before */
    uint32_t    trap;                     /* the trap that is enabled and must come, or NO_TRAP */
    uint32_t    i1;                       /* after */
    uint32_t    i3;
    uint32_t    status_after;             /* K and bit 25 */
    uint32_t    changed;                  /* word of the array that changes, 0-3, or 4 */
    uint32_t    value;                    /* what it becomes */
} DescriptorCase;

/* The array: 01020304 82345678 40400000 44444444, with 55555555 in front.
 * F2 42 is DESC(B.8)(R3). */
static const DescriptorCase s_cases[] = {
    {"W1 := first of four", 3, {0x0C, 0xF2, 0x42}, 4, 0, 0, NO_TRAP, 0x01020304, 1, 0, 4, 0},
    {"W1 := last of four", 3, {0x0C, 0xF2, 0x42}, 4, 3, 0, NO_TRAP, 0x44444444, 4, K_BIT, 4, 0},
    {"W1 := the only one", 3, {0x0C, 0xF2, 0x42}, 1, 0, 0, NO_TRAP, 0x01020304, 1, K_BIT, 4, 0},
    {"W1 := one past the end", 3, {0x0C, 0xF2, 0x42}, 3, 3, 0, NO_TRAP, 0x44444444, 4, K_BIT | DR_BIT, 4, 0},
    {"W1 := far past the end", 3, {0x0C, 0xF2, 0x42}, 1, 3, 0, NO_TRAP, 0x44444444, 4, K_BIT | DR_BIT, 4, 0},
    {"W1 := of an empty array", 3, {0x0C, 0xF2, 0x42}, 0, 0, 0, NO_TRAP, 0x01020304, 1, K_BIT | DR_BIT, 4, 0},
    {"W1 := index -1", 3, {0x0C, 0xF2, 0x42}, 4, 0xFFFFFFFF, 0, NO_TRAP, 0x55555555, 0, K_BIT | DR_BIT, 4, 0},
    {"K stays, bit 25 is reset", 3, {0x0C, 0xF2, 0x42}, 4, 0, K_BIT | DR_BIT, NO_TRAP, 0x01020304, 1, K_BIT, 4, 0},
    {"BY1 := the fifth", 3, {0x04, 0xF2, 0x42}, 16, 4, 0, NO_TRAP, 0x82, 5, 0, 4, 0},
    {"H1 := the second", 3, {0x08, 0xF2, 0x42}, 16, 1, 0, NO_TRAP, 0x0304, 2, 0, 4, 0},
    {"BI1 := the eighth", 4, {0xFC, 0x04, 0xF2, 0x42}, 128, 7, 0, NO_TRAP, 1, 8, 0, 4, 0},
    {"BI1 := the seventh", 4, {0xFC, 0x04, 0xF2, 0x42}, 128, 6, 0, NO_TRAP, 0, 7, 0, 4, 0},
    {"BI1 := the 33rd", 4, {0xFC, 0x04, 0xF2, 0x42}, 128, 32, 0, NO_TRAP, 1, 33, 0, 4, 0},
    {"W1 =: the second", 3, {0x20, 0xF2, 0x42}, 4, 1, 0, NO_TRAP, KEEP, 2, 0, 1, 0xCAFE0001},
    {"BY1 =: the sixth", 3, {0x1C, 0xF2, 0x42}, 16, 5, 0, NO_TRAP, KEEP, 6, 0, 1, 0x82015678},
    {"BI1 =: the 32nd", 4, {0xFC, 0x0C, 0xF2, 0x42}, 128, 31, 0, NO_TRAP, KEEP, 32, 0, 0, 0x01020305},
    {"W INCR counts once", 3, {0x4F, 0xF2, 0x42}, 4, 1, 0, NO_TRAP, KEEP, 2, 0, 1, 0x82345679},
    {"W1 LADDR does not count", 4, {0xFD, 0x3C, 0xF2, 0x42}, 4, 2, 0, NO_TRAP, ARRAY + 8, 2, 0, 4, 0},
    {"W1 LADDR of the last one: K", 4, {0xFD, 0x3C, 0xF2, 0x42}, 3, 2, 0, NO_TRAP, ARRAY + 8, 2, K_BIT, 4, 0},
    {"DESC(B.128(R3))(R3): descriptor 1 of the table, element 1", 5, {0x0C, 0xF2, 0xDA, 0x00, 0x80}, 4, 1, 0,
     NO_TRAP, 0x82345678, 2, 0, 4, 0},
    {"DESC(R2.8)(R3): the inner register is its own", 4, {0x0C, 0xF2, 0xF5, 0x08}, 4, 1, 0, NO_TRAP, 0x82345678, 2, 0, 4, 0},
    {"ALT(DESC(B.8)(R3))", 4, {0x0C, 0xC8, 0xF2, 0x42}, 4, 1, 0, NO_TRAP, 0x82345678, 2, 0, 4, 0},
    {"W ADD2 DESC(B.8)(R3),DESC(B.8)(R3): the second uses the counted index", 5, {0x53, 0xF2, 0x42, 0xF2, 0x42}, 4, 0, 0,
     NO_TRAP, KEEP, 2, 0, 0, 0x8336597C},

    /* The descriptor range trap: nothing is loaded and no index is counted. */
    {"trap 25 at one past the end", 3, {0x0C, 0xF2, 0x42}, 3, 3, 0, 25, KEEP, 3, 0, 4, 0},
    {"trap 25 does not come inside", 3, {0x0C, 0xF2, 0x42}, 3, 1, 0, NO_TRAP, 0x82345678, 2, 0, 4, 0},
    {"trap 25 in the second operand takes the first count back", 5, {0x53, 0xF2, 0x42, 0xF2, 0x42}, 1, 0, 0, 25,
     KEEP, 0, 0, 4, 0},
    {"trap 25 in a store", 3, {0x20, 0xF2, 0x42}, 2, 2, 0, 25, KEEP, 2, 0, 4, 0},

    /* Illegal operand specifiers. */
    {"DESC of a register", 3, {0x0C, 0xF2, 0xD0}, 4, 0, 0, 34, KEEP, 0, 0, 4, 0},
    {"DESC of a constant", 3, {0x0C, 0xF2, 0x05}, 4, 0, 0, 34, KEEP, 0, 0, 4, 0},
    {"DESC of ALT", 4, {0x0C, 0xF2, 0xC8, 0x42}, 4, 0, 0, 34, KEEP, 0, 0, 4, 0},
    {"DESC of DESC", 4, {0x0C, 0xF2, 0xF2, 0x42}, 4, 0, 0, 34, KEEP, 0, 0, 4, 0},
    {"ALT of a register", 3, {0x0C, 0xC8, 0xD1}, 4, 0, 0, 34, KEEP, 0, 0, 4, 0},
    {"DESC in BY SMOVE, whose operands are descriptors", 5, {0xFD, 0x67, 0xF2, 0x42, 0x42}, 4, 0, 0, 34, KEEP, 0, 0, 4, 0},
    {"JUMPG ALT(B.8)", 3, {0xB4, 0xC8, 0x42}, 4, 0, 0, 34, KEEP, 0, 0, 4, 0},

    /* An operand with a type of its own: the post-index counts in that type (8.2.2). The shift
     * count is a byte, so B.66(R3) with R3 = 1 is the byte 04; four bytes further there is 56. */
    {"W SHL R1,B.66(R3): the shift count is a byte", 5, {0xFC, 0xAA, 0xD0, 0xD6, 0x42}, 4, 1, 0, NO_TRAP,
     0xAFE00010, 1, 0, 4, 0},
};

static bool right_or_say(bool *all, const char *what, uint32_t got, uint32_t expected)
{
    if (got == expected) {
        return true;
    }
    if (*all) {
        printf("\n");
    }
    *all = false;
    printf("        %s is %08X, expected %08X\n", what, got, expected);
    return false;
}

static bool run_case(const DescriptorCase *c)
{
    static const uint32_t array[4] = {0x01020304u, 0x82345678u, 0x40400000u, 0x44444444u};
    static Nd500Machine machine;
    static Nd500Cpu cpu;
    memset(&machine, 0, sizeof machine);
    memset(&cpu, 0, sizeof cpu);
    nd500_machine_init(&machine, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &machine);
    nd500_trap_clear();

    for (uint32_t i = 0; i < c->length; i++) {
        nd500_bus_write8(&machine, PROGRAM + i, c->code[i]);
    }
    nd500_bus_write32(&machine, LOCAL + 8u, c->elements);
    nd500_bus_write32(&machine, LOCAL + 12u, ARRAY);
    nd500_bus_write32(&machine, TABLE + 8u, c->elements);
    nd500_bus_write32(&machine, TABLE + 12u, ARRAY);
    nd500_bus_write32(&machine, ARRAY - 4u, 0x55555555u);
    for (uint32_t i = 0; i < 4u; i++) {
        nd500_bus_write32(&machine, ARRAY + 4u * i, array[i]);
    }
    if (c->trap != NO_TRAP) {
        nd500_bus_write32(&machine, VECTORS + c->trap * 4u, HANDLER);
        nd500_bus_write32(&machine, HANDLER, 0xBC10200Cu);                      /* ENTT 10,20 */
    }

    cpu.PC = PROGRAM;
    cpu.B = LOCAL;
    cpu.TOS = 0x7000u;
    cpu.THA = VECTORS;
    cpu.I[0] = OLD_I1;
    cpu.I[1] = LOCAL;
    cpu.I[2] = c->index;
    cpu.ST1 |= c->status;
    if (c->trap == 25u || strstr(c->name, "trap 25") != NULL) {
        cpu.OTE1 = 1u << 25;
    }
    machine.run_flag = 1;
    (void)nd500_cpu_step(&cpu);

    bool all = true;
    printf("  %s", c->name);
    (void)right_or_say(&all, "P", cpu.PC, (c->trap != NO_TRAP) ? HANDLER : PROGRAM + c->length);
    (void)right_or_say(&all, "I1", cpu.I[0], (c->i1 == KEEP) ? OLD_I1 : c->i1);
    (void)right_or_say(&all, "I3", cpu.I[2], c->i3);
    if (c->trap == NO_TRAP) {
        (void)right_or_say(&all, "K and bit 25", cpu.ST1 & (K_BIT | DR_BIT), c->status_after);
    }
    for (uint32_t i = 0; i < 4u; i++) {
        (void)right_or_say(&all, "the array", nd500_bus_read32(&machine, ARRAY + 4u * i),
                           (i == c->changed) ? c->value : array[i]);
    }
    printf("%s\n", all ? ": right" : "        WRONG");

    nd500_trap_clear();
    nd500_cpu_free(&cpu);
    nd500_machine_free(&machine);
    return all;
}

int main(void)
{
    const size_t count = sizeof s_cases / sizeof s_cases[0];
    size_t failed = 0;
    for (size_t i = 0; i < count; i++) {
        if (!run_case(&s_cases[i])) {
            failed++;
        }
    }
    printf("\n%zu of %zu right\n", count - failed, count);
    return (failed == 0) ? 0 : 1;
}
