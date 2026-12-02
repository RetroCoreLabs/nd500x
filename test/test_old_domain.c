/*
 * test_old_domain.c - the old-format domain loader (ndlib_load_old_domain) with more than
 * one segment.
 *
 * Builds a small DESCRIPTION-FILE:DESC in a temporary folder with the layout read from the
 * DESC files of HD00_imaged.img users DOMAIN-USER, SIB2-500 and DIALOG-SYS (2026-12-01; see
 * the comments at OLDDOM_SEGNO_OFFSET in src/ndlib/ndlib_dom.c):
 *   MAIN     own entry, segment 1, whose element names LIB's entry as segment 3 (as WP-500-N08
 *            names WP-DUMMY-ENCRYPT), use bitmaps 0AH;
 *   LIB      own entry, segment 3;
 *   COPYUSE  a copy of MAIN's entry (own bit clear) whose element points at nothing: the
 *            element of a copy is not followed (as DIALOG-SYS's copy of SIBAS-LIBRARY-F);
 *   COMMONX  an entry with flag 20B (the ...-COMMON segments): refused by name;
 *   BADMAP   LIB's entry with use bitmaps 06H: segments no entry names, refused.
 * Last, a FIFO with the name of a :DOM, a DESC file and a :PSEG file is refused, and the open does
 * not wait for a writer (the alarm ends a test that does).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include "../src/ndlib/ndlib.h"

static int failures = 0;
static void check(int ok, const char* what) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static uint8_t desc[0x5000];

static void put16(uint32_t at, uint16_t v) { desc[at] = (uint8_t)(v >> 8); desc[at + 1] = (uint8_t)v; }
static void put32(uint32_t at, uint32_t v) { put16(at, (uint16_t)(v >> 16)); put16(at + 2, (uint16_t)v); }
static void name(uint32_t at, const char* n) { memcpy(&desc[at], n, strlen(n)); desc[at + strlen(n)] = '\''; }

static void domain(int idx, const char* n, uint32_t seglink, uint32_t bitmap) {
    uint32_t pos = 56u * (uint32_t)idx + 256u * ((uint32_t)idx / 32u + 1u);
    put32(pos + 0, seglink);
    name(pos + 4, n);
    put16(pos + 28, 1u << 14);      /* in use */
    put32(pos + 30, 0x08000000u);   /* start */
    put32(pos + 48, bitmap);
    put32(pos + 52, bitmap);
}

static void entry(uint32_t at, const char* sname, uint16_t type, int segno, uint32_t psize,
                  uint32_t dsize) {
    name(at + 4, sname);
    put16(at + 58, type);
    put16(at + 86, (uint16_t)((segno << 11) | (segno << 6)));
    put32(at + 92, psize - 1u);
    put32(at + 100, dsize - 1u);
}

static void file(const char* dir, const char* n, size_t size, uint8_t fill) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, n);
    FILE* f = fopen(p, "wb");
    for (size_t i = 0; i < size; i++) fputc(fill, f);
    fclose(f);
}

int main(void) {
    char root[] = "/tmp/nd500x-olddom-XXXXXX";
    if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }
    char dir[600], descp[700], err[400];
    snprintf(dir, sizeof dir, "%s/U", root);
    mkdir(dir, 0755);
    snprintf(descp, sizeof descp, "%s/DESCRIPTION-FILE.DESC", dir);

    const uint32_t E1 = 0x4000, E2 = 0x40C0, E3 = 0x4180, E4 = 0x4240;
    entry(E1, "MAIN", 0xD805, 1, 4, 2);
    put32(E1 + 132, E2);                 /* element 0: LIB's entry ... */
    put16(E1 + 132 + 6, 3u << 11);       /* ... as segment 3 */
    entry(E2, "LIB", 0xD804, 3, 2, 3);
    entry(E3, "COMMONX", 0xD814, 2, 1, 2);
    entry(E4, "MAIN", 0xD801, 1, 4, 2);  /* a copy: own bit clear */
    put32(E4 + 132, 0x4F00);             /* points at no entry */
    put16(E4 + 132 + 6, 5u << 11);
    domain(0, "MAIN", E1, 0x0A);
    domain(1, "LIB", E2, 0x08);
    domain(2, "COMMONX", E3, 0x04);
    domain(3, "COPYUSE", E4, 0x02);
    domain(4, "BADMAP", E2, 0x06);
    FILE* f = fopen(descp, "wb");
    fwrite(desc, 1, sizeof desc, f);
    fclose(f);
    file(dir, "MAIN.PSEG", 4, 0x11);
    file(dir, "MAIN.DSEG", 2, 0x22);
    file(dir, "LIB.PSEG", 2, 0x33);
    file(dir, "LIB.DSEG", 3, 0x44);
    file(dir, "COMMONX.DSEG", 2, 0x55);

    uint32_t sz = 0, la = 0;
    const uint8_t* d;
    check(ndlib_load_old_domain(descp, "MAIN", err, sizeof err) == 0, "MAIN loads");
    d = ndlib_dom_get_segment_data(1, &sz, &la);
    check(d && sz == 4 && d[0] == 0x11, "MAIN: program segment 1 is MAIN:PSEG");
    d = ndlib_dom_get_data_section(1, &sz, &la);
    check(d && sz == 2 && d[0] == 0x22, "MAIN: data segment 1 is MAIN:DSEG");
    d = ndlib_dom_get_segment_data(3, &sz, &la);
    check(d && sz == 2 && d[0] == 0x33, "MAIN: program segment 3 is LIB:PSEG (the element)");
    d = ndlib_dom_get_data_section(3, &sz, &la);
    check(d && sz == 3 && d[0] == 0x44, "MAIN: data segment 3 is LIB:DSEG");
    d = ndlib_dom_get_segment_data(2, &sz, &la);
    check(!d && sz == 0, "MAIN: no segment 2");

    check(ndlib_load_old_domain(descp, "COPYUSE", err, sizeof err) == 0,
          "COPYUSE loads: the element of a copied entry is not followed");
    d = ndlib_dom_get_segment_data(5, &sz, &la);
    check(!d, "COPYUSE: no segment 5");

    err[0] = '\0';
    check(ndlib_load_old_domain(descp, "COMMONX", err, sizeof err) == -1 && strstr(err, "20B"),
          "COMMONX (flag 20B) is refused by name");
    err[0] = '\0';
    check(ndlib_load_old_domain(descp, "BADMAP", err, sizeof err) == -1 &&
              strstr(err, "no entry names"),
          "BADMAP (bitmaps name segments no entry has) is refused");
    ndlib_close_dom();

#ifndef _WIN32
    char fifo[700];
    alarm(10);
    snprintf(fifo, sizeof fifo, "%s/PIPE.DOM", dir);
    check(mkfifo(fifo, 0600) == 0, "a FIFO named PIPE.DOM");
    check(ndlib_load_dom_header(fifo) == -1, "a FIFO as a :DOM is refused");
    err[0] = '\0';
    check(ndlib_load_old_domain(fifo, "MAIN", err, sizeof err) == -1, "a FIFO as a DESC file is refused");
    snprintf(fifo, sizeof fifo, "%s/MAIN.PSEG", dir);
    check(remove(fifo) == 0 && mkfifo(fifo, 0600) == 0, "a FIFO named MAIN.PSEG");
    err[0] = '\0';
    check(ndlib_load_old_domain(descp, "MAIN", err, sizeof err) == -1, "a FIFO as a :PSEG is refused");
    alarm(0);
#endif

    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0) fprintf(stderr, "could not remove %s\n", root);
    printf("%s\n", failures ? "FAILURES PRESENT" : "All old-domain tests passed");
    return failures ? 1 : 0;
}
