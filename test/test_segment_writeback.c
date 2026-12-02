/*
 * Write-back of a file connected as a segment (412B FileAsSegment; at 413B and at CLOSE):
 * only the pages the program wrote into go back to the file, as the swapper does with the
 * Written In Page table (ND-05.009.4 16.17-16.19: hardware sets a page's WIP bit when it is
 * written into; the swapper reads it (RWIP) to decide what must be written to disk, and
 * clears it (ZWIP) after it read a page in from disk).
 *
 * The case that showed it (nd-lang BUGS.md P15): COBOL-85-K01 opens its listing, connects it
 * as a segment (412B, access 1, empty file), writes every line with 504B to the FILE, and
 * never writes the segment. At CLOSE nd500x wrote the segment's one zeroed page over the
 * first 2048 bytes of the listing. Under SINTRAN III the listing is whole.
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

static void fresh(Nd500Machine* m, Nd500Cpu* c) {
    nd500_machine_init(m, MEMSZ);
    nd500_cpu_init(c, m);
    nd500_cpu_reset(c);
    nd500_mmu_init(c);
    nd500_domain_init(c);
    nd500_mmu_enable_data(c);
}

static void put_file(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}

static long read_file(const char* path, char* buf, long max) {
    FILE* f = fopen(path, "rb");
    long n = 0;
    if (!f) return -1;
    n = (long)fread(buf, 1, (size_t)max, f);
    fclose(f);
    return n;
}

int main(void) {
    char path[] = "/tmp/nd500x-segwb-XXXXXX";
    char buf[4096];
    int fd = mkstemp(path);
    long n;
    Nd500Machine m; Nd500Cpu c;
    uint32_t s = 99;
    if (fd < 0) { perror("mkstemp"); return 2; }
    close(fd);

    /* 1. Connected empty, written as a FILE only, never through the segment. */
    fresh(&m, &c);
    check(nd500_mon_connect_file_as_segment(&c, &m, 0xFF, 0, 1, 1, path, 0, &s) == 0,
          "412B of the empty file, access 1, writable");
    put_file(path, "LISTING LINE 1\r\n");
    check(nd500_segment_writeback(&c, (uint8_t)c.CED, s, path) >= 0, "write-back runs");
    n = read_file(path, buf, sizeof buf);
    check(n == 16 && memcmp(buf, "LISTING LINE 1\r\n", 16) == 0,
          "a page never written into is not written back: the file keeps its 16 bytes");
    nd500_machine_free(&m);

    /* 2. A byte written through the MMU: its page goes back whole. */
    put_file(path, "");
    fresh(&m, &c);
    check(nd500_mon_connect_file_as_segment(&c, &m, 0xFF, 0, 1, 1, path, 0, &s) == 0,
          "412B again");
    {
        uint32_t phys = nd500_mmu_translate(&c, (s << 27) + 5u, 1, 0);
        nd500_bus_write8(&m, phys, 'Z');
    }
    check(nd500_segment_writeback(&c, (uint8_t)c.CED, s, path) == 1, "write-back reports a flush");
    n = read_file(path, buf, sizeof buf);
    check(n == 2048 && buf[5] == 'Z' && buf[0] == 0 && buf[2047] == 0,
          "the written page goes back whole (2048 bytes, Z at 5)");
    nd500_machine_free(&m);

    /* 3. Loaded from the file (access 0) and only read: the file is not rewritten. */
    put_file(path, "ABCDEFGH");
    fresh(&m, &c);
    check(nd500_mon_connect_file_as_segment(&c, &m, 0xFF, 0, 0, 1, path, 0, &s) == 0,
          "412B of an 8-byte file, access 0 (initial data)");
    {
        uint32_t phys = nd500_mmu_translate(&c, (s << 27) + 2u, 0, 0);
        check(nd500_bus_read8(&m, phys) == 'C', "the file's bytes are in the segment");
    }
    check(nd500_segment_writeback(&c, (uint8_t)c.CED, s, path) >= 0, "write-back runs");
    n = read_file(path, buf, sizeof buf);
    check(n == 8 && memcmp(buf, "ABCDEFGH", 8) == 0,
          "a page read in from the file and only read is not written back");
    nd500_machine_free(&m);

    unlink(path);
    if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
    printf("segment write-back: all passed\n");
    return 0;
}
