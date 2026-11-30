/*
 * MON 422B GetScratchSegment and 412B FileAsSegment with logical segment 0 ("the system
 * picks"): which segment each gets, as SINTRAN III VSX/500 L gave them on the ND-5000
 * (nd-lang probes G42A, G42B, G42C, lane 2; docs/measurements/nc-hello-2026-11-30.md there):
 *   - 422B takes the lowest free segment from 0 on, whatever the size;
 *   - 412B takes the lowest free segment from 1 on (it passed a free segment 0).
 * The ND Linker B01 maps the new :DOM with 412B and writes pointers into it to the file; with
 * both starting at 2 it wrote 18xxxxxxH where SINTRAN III gave 08xxxxxxH.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/machine/machine_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/cpu/nd500_domain.h"

#define MEMSZ (16u * 1024u * 1024u)

static int failures = 0;
static void check(int ok, const char* what) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* A fresh CPU with no segment in use in the current domain. */
static void fresh(Nd500Machine* m, Nd500Cpu* c) {
    nd500_machine_init(m, MEMSZ);
    nd500_cpu_init(c, m);
    nd500_cpu_reset(c);
    nd500_mmu_init(c);
    nd500_domain_init(c);
    nd500_mmu_enable_data(c);
}

int main(void) {
    char path[] = "/tmp/nd500x-segauto-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) { perror("mkstemp"); return 2; }
    if (write(fd, "SEGMENT", 7) != 7) { close(fd); unlink(path); return 2; }
    close(fd);

    Nd500Machine m; Nd500Cpu c;
    uint32_t s = 99;

    /* G42C order: 422B, 422B, 412B */
    fresh(&m, &c);
    check(nd500_mon_allocate_segment(&c, &m, 0xFF, 0, 0404001u, &s) == 0 && s == 0,
          "422B with segment 0 in an empty domain gets segment 0");
    check(nd500_mon_allocate_segment(&c, &m, 0xFF, 0, 02000000u, &s) == 0 && s == 1,
          "a second 422B gets the next free one, 1");
    check(nd500_mon_connect_file_as_segment(&c, &m, 0xFF, 0, 1, 1, path, 0, &s) == 0 && s == 2,
          "412B after them gets 2");
    nd500_machine_free(&m);

    /* G42B order: 412B first passes segment 0 */
    fresh(&m, &c);
    check(nd500_mon_connect_file_as_segment(&c, &m, 0xFF, 0, 1, 1, path, 0, &s) == 0 && s == 1,
          "412B first in an empty domain gets 1, not 0 (LINKER-B01: the :DOM in segment 1)");
    check(nd500_mon_allocate_segment(&c, &m, 0xFF, 0, 02000000u, &s) == 0 && s == 0,
          "422B after it gets 0");
    nd500_machine_free(&m);

    unlink(path);
    if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
    printf("segment auto-assign: all passed\n");
    return 0;
}
