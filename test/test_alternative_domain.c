/*
 * The ALT prefix with two domains. Only the last access, to the data itself, goes to the alternative
 * domain; an indirect address and a descriptor come from the current one (ND-05.009.4, 8.14, 14.1).
 *
 * The current domain is 1 and the alternative one 3. Both have data segment 5, each on a page of
 * its own, so an access in the wrong domain finds other data. Instructions are fetched without
 * memory management. RetroCore has the same table for its ND-500 (TestND500_AlternativeDomain).
 */

#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/machine/machine_protos.h"

#define MEMORY_SIZE   (4u * 1024u * 1024u)
#define PROGRAM       0x5000u
#define SEGMENT       5u
#define START         (SEGMENT << 27)     /* logical address of the page, in both domains */
#define CURRENT_PAGE  0x100u
#define OTHER_PAGE    0x200u
#define CURRENT       (CURRENT_PAGE << 11)
#define OTHER         (OTHER_PAGE << 11)
#define MAX_CODE      12u
#define OLD_I1        0x0BAD0001u
#define PROTECT       36u

typedef struct {
    const char *name;
    uint32_t    length;                   /* of the code */
    uint8_t     code[MAX_CODE];
    uint32_t    i1_before;
    int         parameter_access;         /* bit 14 in the capability of the alternative domain */
    uint32_t    trap;                     /* 0 for none */
    uint32_t    i1;
    uint32_t    i3;
    uint32_t    place;                    /* the word looked at, in both domains */
    uint32_t    in_current;
    uint32_t    in_other;
} DomainCase;

/* B.8: a descriptor of three words at 40H; B.10H: the address of the second of them. In the other
 * domain both lead to 200H, where there is nothing. C8 is the prefix, F2 42 is DESC(B.8)(R3). */
static const DomainCase s_cases[] = {
    {"W1 := ALT(B.40H)", 4, {0x0C, 0xC8, 0xC1, 0x40}, OLD_I1, 1, 0, 0x11223344, 1, 0x40, 0x0C0C0C0C, 0x11223344},
    {"W1 := ALT(IND(B.10H))", 4, {0x0C, 0xC8, 0xC5, 0x10}, OLD_I1, 1, 0, 0x40800000, 1, 0x44, 0x0D0D0D0D, 0x40800000},
    {"W1 := ALT(DESC(B.8)(R3))", 4, {0x0C, 0xC8, 0xF2, 0x42}, OLD_I1, 1, 0, 0x40800000, 2, 0x44, 0x0D0D0D0D, 0x40800000},
    {"W1 =: ALT(B.40H)", 4, {0x20, 0xC8, 0xC1, 0x40}, OLD_I1, 1, 0, OLD_I1, 1, 0x40, 0x0C0C0C0C, OLD_I1},
    {"W1 =: ALT(IND(B.10H))", 4, {0x20, 0xC8, 0xC5, 0x10}, OLD_I1, 1, 0, OLD_I1, 1, 0x44, 0x0D0D0D0D, OLD_I1},
    {"W1 =: ALT(DESC(B.8)(R3))", 4, {0x20, 0xC8, 0xF2, 0x42}, OLD_I1, 1, 0, OLD_I1, 2, 0x44, 0x0D0D0D0D, OLD_I1},
    {"W INCR ALT(IND(B.10H))", 4, {0x4F, 0xC8, 0xC5, 0x10}, OLD_I1, 1, 0, OLD_I1, 1, 0x44, 0x0D0D0D0D, 0x40800001},
    {"ALT without parameter access: protect violation", 4, {0x0C, 0xC8, 0xC1, 0x40}, OLD_I1, 0, PROTECT,
     OLD_I1, 1, 0x40, 0x0C0C0C0C, 0x11223344},
    {"no prefix: parameter access is not asked for", 3, {0x0C, 0xC1, 0x40}, OLD_I1, 0, 0, 0x0C0C0C0C, 1, 0x40,
     0x0C0C0C0C, 0x11223344},
    {"BY SMOVE ALT(B.20H),B.28H", 7, {0xFD, 0x67, 0xC8, 0xC1, 0x20, 0xC1, 0x28}, 0, 1, 0, 4, 1, 0x80, 0x11223344, 0},
    {"BY SMOVE B.20H,ALT(B.28H)", 7, {0xFD, 0x67, 0xC1, 0x20, 0xC8, 0xC1, 0x28}, 0, 1, 0, 4, 1, 0x80, 0, 0x0C0C0C0C},
    {"BY SMOVE with both", 8, {0xFD, 0x67, 0xC8, 0xC1, 0x20, 0xC8, 0xC1, 0x28}, 0, 1, 0, 4, 1, 0x80, 0, 0x11223344},
    {"BY SMVTR with the table in the current domain", 9, {0xFD, 0x74, 0xC1, 0x30, 0xC1, 0x28, 0xC2, 0x01, 0x00}, 0, 1, 0,
     4, 1, 0x80, 0x41424344, 0},
    {"BY SMVTR with ALT on the table", 10, {0xFD, 0x74, 0xC1, 0x30, 0xC1, 0x28, 0xC8, 0xC2, 0x01, 0x00}, 0, 1, 0, 4, 1,
     0x80, 0x61626364, 0},
    {"BY BMOVE B.40H,ALT(B.80H),4", 8, {0xFD, 0x20, 0xC1, 0x40, 0xC8, 0xC1, 0x80, 0x04}, OLD_I1, 1, 0, OLD_I1, 1, 0x80,
     0, 0x0C0C0C0C},
    {"PADD ALT(B.60H),B.68H,B.70H: 11 + 22", 9, {0xFE, 0xB0, 0xC8, 0xC1, 0x60, 0xC1, 0x68, 0xC1, 0x70}, OLD_I1, 1, 0,
     OLD_I1, 1, 0x98, 0x033C0000, 0},
};

static void same(bool *all, const char *what, uint32_t got, uint32_t expected)
{
    if (got == expected) {
        return;
    }
    if (*all) {
        printf("\n");
    }
    *all = false;
    printf("        %s is %08X, expected %08X\n", what, got, expected);
}

static void fill_memory(Nd500Machine *machine)
{
    static const struct { uint32_t at; uint32_t current; uint32_t other; } words[] = {
        {0x08, 3, 3},                   {0x0C, START + 0x40, START + 0x200}, {0x10, START + 0x44, START + 0x200},
        {0x40, 0x0C0C0C0C, 0x11223344}, {0x44, 0x0D0D0D0D, 0x40800000},
        {0x20, 4, 0},                   {0x24, START + 0x40, 0},             /* strings of four bytes */
        {0x28, 4, 0},                   {0x2C, START + 0x80, 0},
        {0x30, 4, 0},                   {0x34, START + 0x38, 0},             {0x38, 0x00010203, 0},
        {0x100, 0x41424344, 0x61626364},                                     /* translation table */
        {0x60, 3, 0},                   {0x64, START + 0x90, 0},             /* numbers of three digits */
        {0x68, 3, 0},                   {0x6C, START + 0x94, 0},
        {0x70, 3, 0},                   {0x74, START + 0x98, 0},
        {0x90, 0x099C0000, 0x011C0000}, {0x94, 0x022C0000, 0},
    };
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        nd500_bus_write32(machine, CURRENT + words[i].at, words[i].current);
        nd500_bus_write32(machine, OTHER + words[i].at, words[i].other);
    }
}

static bool run_case(const DomainCase *c)
{
    static Nd500Machine machine;
    static Nd500Cpu cpu;
    memset(&machine, 0, sizeof machine);
    memset(&cpu, 0, sizeof cpu);
    nd500_machine_init(&machine, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &machine);
    nd500_trap_clear();

    nd500_mmu_init(&cpu);
    nd500_mmu_set_pst_entry(&cpu, 100, PS_AZI, CURRENT_PAGE);
    nd500_mmu_set_pst_entry(&cpu, 101, PS_AZI, OTHER_PAGE);
    nd500_mmu_set_data_capability(&cpu, 1, SEGMENT, 100 | DC_WRP);
    nd500_mmu_set_data_capability(&cpu, 3, SEGMENT, (uint16_t)(101 | DC_WRP | (c->parameter_access ? DC_PAC : 0)));
    cpu.CED = 1;
    cpu.CAD = 3;
    nd500_mmu_enable_data(&cpu);

    fill_memory(&machine);
    for (uint32_t i = 0; i < c->length; i++) {
        nd500_bus_write8(&machine, PROGRAM + i, c->code[i]);
    }
    cpu.PC = PROGRAM;
    cpu.B = START;
    cpu.I[0] = c->i1_before;
    cpu.I[1] = 0;
    cpu.I[2] = 1;
    machine.run_flag = 1;
    (void)nd500_cpu_step(&cpu);

    bool all = true;
    printf("  %s", c->name);
    same(&all, "a trap", nd500_trap_occurred() ? 1u : 0u, (c->trap != 0u) ? 1u : 0u);
    if (c->trap != 0u) {
        same(&all, "the reason in the fault record", cpu.trap_saved_info, MMW_ALTVIOL);
    } else {
        same(&all, "P", cpu.PC, PROGRAM + c->length);
    }
    same(&all, "I1", cpu.I[0], c->i1);
    same(&all, "I3", cpu.I[2], c->i3);
    same(&all, "the word in the current domain", nd500_bus_read32(&machine, CURRENT + c->place), c->in_current);
    same(&all, "the word in the other domain", nd500_bus_read32(&machine, OTHER + c->place), c->in_other);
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
