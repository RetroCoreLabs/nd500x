/**
 * test_web_example.c - the example kernel of the web debugger runs
 *
 * Loads src/frontend/nd500wasm/web/demo/kernel the way the web page does (the a.out file first, then
 * its kernel.init) and runs it. Two faults of its set-up are checked for:
 *
 *  - it mapped physical page 0, which an ND-500 page table cannot name ("pointers in index tables will
 *    have zero value to indicate a page fault", ND-05.009.4, Physical Segment Table), so the first
 *    instruction already gave a page fault and the listing showed only ???;
 *  - its stack was laid over the kernel's own code.
 *
 * Arguments: the kernel file and the kernel.init file.
 */
#include <stdio.h>
#include <string.h>
#include "../src/machine/machine_protos.h"
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/ndlib/ndlib.h"
#include "../src/disasm/nd500_disasm.h"

int nd500_execute_init_script(Nd500Machine* m, const char* script_path);

static int failed = 0;
#define CHECK(cond, name) do { \
    if (cond) { printf("  PASS: %s\n", (name)); } \
    else      { printf("  FAIL: %s\n", (name)); failed++; } \
} while (0)

#define SCHEDULER   0x269u      /* _scheduler in kernel.map */
#define CLOCKREC    0x12FD4u    /* the cell that "w incr" counts up in _scheduler, a data address */

static uint32_t data_word(Nd500Cpu* cpu, uint32_t vaddr) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4u; i++) {
        const uint32_t pa = nd500_mmu_peek_space(cpu, vaddr + i, (uint8_t)cpu->CED, 0);
        if (pa >= cpu->machine->memory_size) return 0xFFFFFFFFu;
        v = (v << 8) | cpu->machine->memory[pa];
    }
    return v;
}

int main(int argc, char** argv) {
    static Nd500Machine m;
    static Nd500Cpu cpu;
    static char json[16384];
    uint32_t entry = 0, pc = 0, steps = 0;
    if (argc < 3) { printf("FAIL: usage: test_web_example <kernel> <kernel.init>\n"); return 1; }

    nd500_machine_init(&m, 16u * 1024u * 1024u);
    nd500_cpu_init(&cpu, &m);
    nd500_cpu_reset(&cpu);
    CHECK(ndlib_load_aout_with_debug(&m, argv[1], 0, &entry, &pc) == 0, "the kernel file loads");
    CHECK(nd500_execute_init_script(&m, argv[2]) == 0, "kernel.init runs");
    CHECK(cpu.PC == 4u, "it starts at address 4");

    (void)nd500_disasm_format_range_json(&m, 0x22, 6, json, sizeof json);
    CHECK(strstr(json, "\"mnemonic\":\"call\"") != NULL, "the listing shows the instructions");
    (void)nd500_disasm_format_range_json(&m, 0x20, 2, json, sizeof json);
    CHECK(strstr(json, "\"mnemonic\":\"w stz\"") != NULL, "a data type in front of the name has its space");

    /* a fault sets stop_reason; nothing else here does */
    while (cpu.PC != SCHEDULER && steps < 500000u && m.stop_reason == STOP_NONE) { nd500_cpu_step(&cpu); steps++; }
    printf("  %u instructions\n", (unsigned)steps);
    CHECK(m.stop_reason == STOP_NONE, "no fault on the way");
    CHECK(cpu.PC == SCHEDULER, "the kernel reaches its scheduler");

    const uint32_t before = data_word(&cpu, CLOCKREC);
    for (uint32_t i = 0; i < 20000u && m.stop_reason == STOP_NONE; i++) nd500_cpu_step(&cpu);
    const uint32_t after = data_word(&cpu, CLOCKREC);
    printf("  clock %u -> %u\n", (unsigned)before, (unsigned)after);
    CHECK(before == 0u && after > 0u && after < 20000u, "the scheduler counts the clock up");

    printf(failed ? "FAILED\n" : "ok\n");
    return failed ? 1 : 0;
}
