/**
 * test_mmu_map_command.c - the debugger commands "mmu identity" and "mmu map"
 *
 * Three faults are checked for: the page table was numbered from the start of the range and not from the
 * start of the segment, so a range that did not begin at a segment start went to the wrong pages; the
 * table of a second "mmu map" was written over the first one; and addresses past the 512 entries that a
 * single index table holds were promised without a word.
 */
#include <stdio.h>
#include <string.h>
#include "../src/machine/machine_protos.h"
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/debugger/commands.h"

static int failed = 0;
static Nd500Machine m;
static Nd500Cpu cpu;

#define NOT_MAPPED 0xFFFFFFFFu

static void expect(uint32_t vaddr, uint32_t want, const char* name) {
    const uint32_t got = nd500_mmu_peek_space(&cpu, vaddr, 0, 0);
    if (got == want) { printf("  PASS: %s\n", name); return; }
    printf("  FAIL: %s: %08X gives %08X, should be %08X\n", name, (unsigned)vaddr, (unsigned)got, (unsigned)want);
    failed++;
}

static void command(const char* text) {
    CmdContext ctx;
    memset(&ctx, 0, sizeof ctx);
    (void)nd500_cmd_execute(&m, text, &ctx);
}

int main(void) {
    nd500_machine_init(&m, 16u * 1024u * 1024u);
    nd500_cpu_init(&cpu, &m);
    nd500_cpu_reset(&cpu);
    command("mmu enable");

    command("mmu identity 0x00000800 0x00FFFFFF rwx");
    expect(0x00000810u, 0x00000810u, "identity: the first page of a range that starts at page 1");
    expect(0x000FF810u, 0x000FF810u, "identity: the last page of the table");
    expect(0x00000010u, NOT_MAPPED, "identity: the page below the range");

    command("mmu map 0x08000000 0x0800FFFF 0x00180800 rwx");
    command("mmu map 0x10001000 0x10001FFF 0x00080000 rw");
    expect(0x08000010u, 0x00180810u, "map: the first mapping stays when a second is made");
    expect(0x0800F810u, 0x00190010u, "map: its last page");
    expect(0x08010010u, NOT_MAPPED, "map: the page after it");
    expect(0x10001010u, 0x00080010u, "map: a range inside a segment");
    expect(0x10000010u, NOT_MAPPED, "map: the page below it");
    expect(0x10002010u, NOT_MAPPED, "map: the page above it");

    command("mmu map 0x10000000 0x10000FFF 0x00000000 rw");
    expect(0x10000010u, NOT_MAPPED, "map: physical page 0 cannot be mapped");
    expect(0x10000810u, 0x00000810u, "map: physical page 1 can");

    printf(failed ? "FAILED\n" : "ok\n");
    return failed ? 1 : 0;
}
