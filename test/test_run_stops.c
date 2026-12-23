/*
 * test_run_stops.c - how nd500_run says why a program stopped or was not started.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 *  1. A trap with no handler ends the run as ND500_RUN_FAULT, and Nd500RunResult.text says which
 *     trap and where (CONVERT-DOM-A03 ended with an empty text).
 *  2. The next program in the same process starts clean: it does not stop at its first
 *     instruction with the trap of the one before (CPU-STAT after CONVERT-DOM-A03).
 *  3. A :DOM that links a free segment (:SEG) which is not there is refused with the two lines
 *     SINTRAN III VSX/500 L printed for BM-FILERE-B02 on lane 2; one whose segment is there gets
 *     the segment's part placed as its own segment, and a segment file that does not fit (link
 *     key, segment number, too short) is refused by name.
 *  4. The instructions a program runs count for the session it runs in (MON 114B GetTimeUsed), not for the
 *     session that happens to be served when its call comes (sintranx gave each ND-500 program 0).
 *  5. A standard domain of one :PSEG and :DSEG pair (60B 127B, Ada, COBOL, FORTRAN on lane 2) is staged at
 *     segment P >> 27 with P and THA from its record and the registers lane 2 showed at its 12B.
 *
 * The domains are old-format ones (DESCRIPTION-FILE:DESC, :PSEG, :DSEG), as in
 * test_run_mon_thread.c:  call 0xf8000000,$0 (MON 0B) and call 0x10000000,$0 (segment 2, which
 * the domain has not got).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>

#include "nd500_run.h"
#include "nd500_dom.h"
#include "nd500_mon_glue.h"
#include "../src/ndlib/ndlib.h"
#include <ndmon/mon.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_session.h>

static int failures = 0;
static void check(int ok, const char* what) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static uint8_t desc[0x5000];
static void put16(uint8_t* b, uint32_t at, uint16_t v) { b[at] = (uint8_t)(v >> 8); b[at + 1] = (uint8_t)v; }
static void put32(uint8_t* b, uint32_t at, uint32_t v) { put16(b, at, (uint16_t)(v >> 16)); put16(b, at + 2, (uint16_t)v); }
static void name_at(uint32_t at, const char* n) { memcpy(&desc[at], n, strlen(n)); desc[at + strlen(n)] = '\''; }

static void write_file(const char* dir, const char* n, const uint8_t* bytes, size_t size) {
    char p[700];
    snprintf(p, sizeof p, "%s/%s", dir, n);
    FILE* f = fopen(p, "wb");
    if (!f) { perror(p); exit(1); }
    fwrite(bytes, 1, size, f);
    fclose(f);
}

static void make_domains(const char* dir, char* descp, size_t n) {
    const uint32_t entry[2] = { 0x4000, 0x40C0 };
    const char* names[2] = { "LEAVE", "FAULT" };
    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t at = entry[i];
        name_at(at + 4, names[i]);
        put16(desc, at + 58, 0xD804);
        put16(desc, at + 86, (uint16_t)((1 << 11) | (1 << 6)));
        put32(desc, at + 92, 6u - 1u);   /* PSEG bytes */
        put32(desc, at + 100, 4u - 1u);  /* DSEG bytes */
        const uint32_t pos = 56u * i + 256u;
        put32(desc, pos + 0, at);
        name_at(pos + 4, names[i]);
        put16(desc, pos + 28, 1u << 14);
        put32(desc, pos + 30, 0x08000000u);
        put32(desc, pos + 48, 0x02);
        put32(desc, pos + 52, 0x02);
    }
    snprintf(descp, n, "%s/DESCRIPTION-FILE.DESC", dir);
    write_file(dir, "DESCRIPTION-FILE.DESC", desc, sizeof desc);
    static const uint8_t leave[6] = { 0xC3, 0xF8, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t fault[6] = { 0xC3, 0x10, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t data[4]  = { 0, 0, 0, 0 };
    write_file(dir, "LEAVE.PSEG", leave, sizeof leave);
    write_file(dir, "LEAVE.DSEG", data, sizeof data);
    write_file(dir, "FAULT.PSEG", fault, sizeof fault);
    write_file(dir, "FAULT.DSEG", data, sizeof data);
}

/* A :DOM header whose segment 1 links "NAME:SEG" as BM-FILERE-B02:DOM does: the program part
 * has no contents, ATT 00006000, and LB the indexes of the name's first and last byte in the
 * pool after the 32 descriptors. */
static void make_linked_dom(const char* dir, const char* file, const char* seg) {
    static uint8_t h[0x3000];
    memset(h, 0, sizeof h);
    put32(h, 0, 0xFFFF0000u);
    put32(h, 4, 0x42FBF000u);
    const uint32_t part = 0x254 + 56;
    put32(h, part, (uint32_t)strlen(seg));     /* first 0, last the apostrophe */
    put32(h, part + 4, 0xFFFF0000u);
    put32(h, part + 8, 0x00006000u);
    memcpy(&h[0x954], seg, strlen(seg));
    h[0x954 + strlen(seg)] = '\'';
    write_file(dir, file, h, sizeof h);
}

/* A segment file in the shape of the BACKUP-MANAGER B02 ones (floppy 211226B02-EN-01D): lock
 * FFFF0000, the program part at 0x10 (LB 0x1800, SZ 0x800, ATT 10002000), its segment number at
 * 0x48, the data part at 0x2C unused. The program bytes count 0, 1, 2, ... */
static void make_seg(const char* dir, const char* file, uint32_t lock, uint8_t number) {
    static uint8_t f[0x2000];
    memset(f, 0, sizeof f);
    put32(f, 0, lock);
    put32(f, 0x10, 0x1800u);
    put32(f, 0x14, 0x800u);
    put32(f, 0x18, 0x10002000u);
    f[0x48] = number;
    for (int i = 0; i < 0x800; i++) f[0x1800 + i] = (uint8_t)i;
    write_file(dir, file, f, sizeof f);
}

static Nd500Machine g_machine;
static Nd500Cpu     g_cpu;

static uint32_t be32(const uint8_t* b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

/* Places and runs what is staged in the default object, in session s (NULL: the console session). */
static Nd500RunEnd run_staged(const char* name, struct MonSession* s, Nd500RunResult* res) {
    MonDomainInfo info;
    nd500_run_domain_info("U", name, 1, &info);
    Nd500RunRequest req;
    memset(&req, 0, sizeof req);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "";
    req.domain = &info;
    req.session = s;
    req.max_steps = 100000;
    Nd500Placed placed;
    Nd500RunEnd end = ND500_RUN_PLACE_FAILED;
    if (nd500_run_place(&req, &placed) == 0) {
        end = nd500_run_execute(&req, res);
        nd500_run_release(&req, &placed);
    }
    return end;
}

static Nd500RunEnd run_one(const char* descp, const char* name, Nd500RunResult* res) {
    char why[400];
    if (ndlib_load_old_domain(descp, name, why, sizeof why) != 0) {
        printf("  could not stage %s: %s\n", name, why);
        return ND500_RUN_PLACE_FAILED;
    }
    MonDomainInfo info;
    nd500_run_domain_info("U", name, 1, &info);
    Nd500RunRequest req;
    memset(&req, 0, sizeof req);
    req.machine = &g_machine;
    req.cpu = &g_cpu;
    req.args = "";
    req.domain = &info;
    req.max_steps = 100000;
    Nd500Placed placed;
    Nd500RunEnd end = ND500_RUN_PLACE_FAILED;
    if (nd500_run_place(&req, &placed) == 0) {
        end = nd500_run_execute(&req, res);
        nd500_run_release(&req, &placed);
    }
    ndlib_close_dom();
    return end;
}

/* Every stop line 80 columns at most, each "[STOP] " (nd500_stop_text_append): the reasons ndmonlib gives
 * are often longer, and the end was cut off at the edge of an 80-column console. */
static void test_stop_wrap(void) {
    static const char why[] = "MON halt: UEAdministrator (321B) function 7 after a program that ended neither "
                              "by 0B, 65B nor a user break: not measured";
    char text[512] = "", back[512] = "";
    int lines = 0, ok = 1;
    nd500_stop_text_append(text, sizeof text, why);
    for (char *p = text, *e; *p && (e = strchr(p, '\n')) != NULL; p = e + 1, lines++) {
        ok = ok && (size_t)(e - p) <= 80u && strncmp(p, "[STOP] ", 7) == 0;
        if (lines) strcat(back, " ");
        strncat(back, p + 7, (size_t)(e - p) - 7u);
    }
    check(ok && lines == 2, "a 114-character stop reason is two lines of 80 columns at most, each [STOP]");
    check(strcmp(back, why) == 0, "the lines hold the whole reason, word for word");
}

int main(void) {
    test_stop_wrap();
    char root[] = "/tmp/nd500x-runstops-XXXXXX";
    if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }
    char dir[600], descp[700], path[700], why[400], what[900];
    snprintf(dir, sizeof dir, "%s/U", root);
    mkdir(dir, 0755);
    make_domains(dir, descp, sizeof descp);
    char cwd[600];
    if (!getcwd(cwd, sizeof cwd) || chdir(root) != 0) { perror("chdir"); return 1; }
    mon_init();
    mon_config_set_sintran_root(root);
    Nd500MonGlue start_glue;
    memset(&start_glue, 0, sizeof start_glue);
    nd500_run_machine_start(&g_machine, &g_cpu, &start_glue, 0);

    Nd500RunResult res;
    Nd500RunEnd end = run_one(descp, "FAULT", &res);
    snprintf(what, sizeof what, "a call into a segment the domain has not got ends as a fault (end %d, %s)",
             (int)end, nd500_stop_reason_str((StopReason)res.stop_reason));
    check(end == ND500_RUN_FAULT, what);
    snprintf(what, sizeof what, "the text says which trap and where: \"%.300s\"", res.text);
    check(strncmp(res.text, "[STOP] ", 7) == 0 && strstr(res.text, "protection violation") != NULL &&
              strstr(res.text, "data address 2 0B") != NULL, what);

    end = run_one(descp, "LEAVE", &res);
    snprintf(what, sizeof what, "the program after it runs to its own end (end %d, %llu instructions)",
             (int)end, (unsigned long long)res.steps);
    check(end == ND500_RUN_ENDED, what);

    /* 4. MON 114B: the count goes to the program's session. Lane 2 counts ND-500 time for the process the
     * program runs in (nd-lang nd500-registers-2026-12-23.md section 23). */
    {
        static MonSession own;
        mon_session_init(&own);
        MonSession* served = mon_session();
        const uint64_t served_before = served->cpu_instructions[MON_CPU_ND500];
        char swhy[400];
        check(ndlib_load_old_domain(descp, "LEAVE", swhy, sizeof swhy) == 0, "LEAVE staged again");
        end = run_staged("LEAVE", &own, &res);
        ndlib_close_dom();
        snprintf(what, sizeof what, "run in its own session, the program's instructions count there "
                 "(end %d, own %llu, served %llu more)", (int)end,
                 (unsigned long long)own.cpu_instructions[MON_CPU_ND500],
                 (unsigned long long)(served->cpu_instructions[MON_CPU_ND500] - served_before));
        check(end == ND500_RUN_ENDED && own.cpu_instructions[MON_CPU_ND500] > 0 &&
                  served->cpu_instructions[MON_CPU_ND500] == served_before, what);
        mon_session_remove(&own);
    }

    /* 5. A standard domain of one :PSEG and :DSEG pair. Lane 2 (nd-lang nd500-registers-2026-12-23.md
     * sections 16, 19 and 23): ADA P 08003F69, THA 0804224E; the 12B showed PS 4C48000A, TEMM1 FFFFFA00,
     * TEMM2 1F, OTE 0, every other register 0; the segment is P's bits 31-27 (1 for all measured). */
    {
        char pp[700], dp[700], swhy[400] = "";
        snprintf(pp, sizeof pp, "%s/LEAVE.PSEG", dir);
        snprintf(dp, sizeof dp, "%s/LEAVE.DSEG", dir);
        Nd500StagedDom* d = ndlib_staged_default();
        int prc = ndlib_staged_load_pair(d, "LEAVE", pp, dp, 0x08000000u, 0x08000004u, swhy, sizeof swhy);
        snprintf(what, sizeof what, "a :PSEG and :DSEG pair is staged (%d, \"%s\")", prc, swhy);
        check(prc == 0, what);
        const nd500_header_t* hd = (prc == 0) ? ndlib_staged_header(d) : NULL;
        const uint8_t* h = hd ? hd->raw : NULL;
        check(h && be32(&h[0xD8]) == 0x08000000u && be32(&h[0xE0]) == 0x08000004u,
              "P and THA are the record's");
        check(h && be32(&h[0xEC]) == 0 && be32(&h[0xF0]) == 0 && be32(&h[0xFC]) == 0x1Fu &&
                  be32(&h[0x100]) == 0xFFFFFA00u,
              "OTE 0, TEMM2 1F and TEMM1 FFFFFA00, as lane 2 at Ada's 12B");
        uint32_t psize = 0, pat = 1;
        const uint8_t* pb = h ? ndlib_staged_segment_data(d, 1, &psize, &pat) : NULL;
        check(pb != NULL && psize == 6u && pb[0] == 0xC3, "segment 1 holds the :PSEG file");
        end = h ? run_staged("LEAVE", NULL, &res) : ND500_RUN_PLACE_FAILED;
        snprintf(what, sizeof what, "the pair runs to its own end (end %d)", (int)end);
        check(end == ND500_RUN_ENDED, what);
        ndlib_close_dom();
        prc = ndlib_staged_load_pair(d, "LEAVE", pp, dp, 0x08000000u, 0x10000000u, swhy, sizeof swhy);
        snprintf(what, sizeof what, "a THA in another segment than P is refused by name (%d, \"%s\")", prc, swhy);
        check(prc == -1 && strstr(swhy, "segment") != NULL, what);
        snprintf(pp, sizeof pp, "%s/NONE.PSEG", dir);
        prc = ndlib_staged_load_pair(d, "NONE", pp, dp, 0x08000000u, 0x08000004u, swhy, sizeof swhy);
        snprintf(what, sizeof what, "a :PSEG that is not there is refused, by its file name only (%d, \"%s\")",
                 prc, swhy);
        check(prc == -1 && strstr(swhy, "NONE.PSEG") != NULL && strstr(swhy, root) == NULL, what);
        ndlib_close_dom();
    }

    MonDomainInfo info;
    make_linked_dom(dir, "LINKS.DOM", "NOT-THERE-B02:SEG");
    snprintf(path, sizeof path, "%s/LINKS.DOM", dir);
    int rc = nd500_run_stage_dom(path, &info, why, sizeof why);
    snprintf(what, sizeof what, "a free segment that is not there refuses the domain (%d, \"%s\")", rc, why);
    check(rc == -2 && strcmp(why, "\"NOT-THERE-B02:SEG\"\nFREE SEGMENT NOT FOUND") == 0, what);
    /* Lane 2 (nd-lang docs/measurements/core-round33-2026-12-14.md): a domain of another user names the
     * free segment with that user in front, "(SYSTEM)BM-FILERE-XX-B02:SEG" for LANE2; the user's own
     * domain names it bare. */
    rc = nd500_run_stage_dom_as(ndlib_staged_default(), path, "OTHER", &info, why, sizeof why);
    snprintf(what, sizeof what, "run by another user it names the domain's user (%d, \"%s\")", rc, why);
    check(rc == -2 && strcmp(why, "\"(U)NOT-THERE-B02:SEG\"\nFREE SEGMENT NOT FOUND") == 0, what);
    rc = nd500_run_stage_dom_as(ndlib_staged_default(), path, "U", &info, why, sizeof why);
    snprintf(what, sizeof what, "run by the domain's own user it names it bare (%d, \"%s\")", rc, why);
    check(rc == -2 && strcmp(why, "\"NOT-THERE-B02:SEG\"\nFREE SEGMENT NOT FOUND") == 0, what);
    /* The same lane-2 runs: the logged-in user's folder is not looked in (only the domain's, then SYSTEM). */
    snprintf(dir, sizeof dir, "%s/OTHER", root);
    mkdir(dir, 0755);
    static const uint8_t other_seg[4] = { 0, 0, 0, 0 };
    write_file(dir, "NOT-THERE-B02.SEG", other_seg, sizeof other_seg);
    rc = nd500_run_stage_dom_as(ndlib_staged_default(), path, "OTHER", &info, why, sizeof why);
    snprintf(what, sizeof what, "a segment in the logged-in user's folder is not found (%d, \"%s\")", rc, why);
    check(rc == -2 && strstr(why, "FREE SEGMENT NOT FOUND") != NULL, what);
    snprintf(dir, sizeof dir, "%s/U", root);

    make_seg(dir, "THERE.SEG", 0xFFFF0000u, 1);
    make_linked_dom(dir, "LINKS2.DOM", "(U)THERE:SEG");
    snprintf(path, sizeof path, "%s/LINKS2.DOM", dir);
    rc = nd500_run_stage_dom(path, &info, why, sizeof why);
    snprintf(what, sizeof what, "one that is there is placed (%d, \"%s\")", rc, rc == 1 ? "" : why);
    check(rc == 1, what);
    uint32_t size = 0, at = 1;
    const uint8_t* bytes = ndlib_staged_segment_data(ndlib_staged_default(), 1, &size, &at);
    check(bytes != NULL && size == 0x800u && at == 0 && bytes[0] == 0 && bytes[0x7FF] == 0xFF,
          "segment 1 of the domain holds the segment file's program part (0x800 bytes from 0x1800)");

    /* A domain that is staged but cannot be placed: on a machine too small for
     * it the run ends PLACE_FAILED, and the text names the file, as "DOM load
     * failed: <file>" does (sintranx prints nd500x's text as it is, BUGS S76
     * there: SINTRAN's own FREE SEGMENT NOT FOUND text must come without a name
     * in front). */
    {
      static Nd500Machine small;
      static Nd500Cpu small_cpu;
      Nd500MonGlue small_glue;
      memset(&small_glue, 0, sizeof small_glue);
      nd500_run_machine_start(&small, &small_cpu, &small_glue, 4096u);
      Nd500RunRequest req;
      memset(&req, 0, sizeof req);
      req.machine = &small;
      req.cpu = &small_cpu;
      Nd500RunResult small_res;
      char pwhy[400] = "";
      Nd500RunEnd pend =
          nd500_run_program(&req, path, &small_res, pwhy, sizeof pwhy);
      snprintf(what, sizeof what,
               "a domain too big for the machine is not placed, and the text "
               "names it (%d, \"%s\")",
               (int)pend, pwhy);
      check(pend == ND500_RUN_PLACE_FAILED &&
                strcmp(pwhy, "DOM configuration failed: LINKS2.DOM") == 0,
            what);
      nd500_run_machine_stop(&small, &small_cpu);
    }

    make_seg(dir, "BADKEY.SEG", 0x12340000u, 1);
    make_linked_dom(dir, "LINKS3.DOM", "(U)BADKEY:SEG");
    snprintf(path, sizeof path, "%s/LINKS3.DOM", dir);
    rc = nd500_run_stage_dom(path, &info, why, sizeof why);
    snprintf(what, sizeof what, "a link key that does not match the lock is refused (%d, \"%s\")", rc, why);
    check(rc == -2 && strstr(why, "(U)BADKEY:SEG: link key FFFF0000 does not match the segment's lock 12340000"), what);
    /* sintranx BUGS S76: a refusal names the file, never the host folder it is in. */
    snprintf(what, sizeof what, "that text names the file only (\"%s\")", why);
    check(strstr(why, root) == NULL, what);

    make_seg(dir, "SEG5.SEG", 0xFFFF0000u, 5);
    make_linked_dom(dir, "LINKS4.DOM", "(U)SEG5:SEG");
    snprintf(path, sizeof path, "%s/LINKS4.DOM", dir);
    rc = nd500_run_stage_dom(path, &info, why, sizeof why);
    snprintf(what, sizeof what, "a segment file of another segment number is refused (%d, \"%s\")", rc, why);
    check(rc == -2 && strstr(why, "its program part is segment 5, the domain links it as segment 1"), what);

    static const uint8_t shortseg[4] = { 0, 0, 0, 0 };
    write_file(dir, "SHORT.SEG", shortseg, sizeof shortseg);
    make_linked_dom(dir, "LINKS5.DOM", "(U)SHORT:SEG");
    snprintf(path, sizeof path, "%s/LINKS5.DOM", dir);
    rc = nd500_run_stage_dom(path, &info, why, sizeof why);
    snprintf(what, sizeof what, "a file shorter than a segment header is refused (%d, \"%s\")", rc, why);
    check(rc == -2 && strstr(why, "(U)SHORT:SEG is shorter than a segment file header"), what);

    snprintf(path, sizeof path, "%s/NONE.DOM", dir);
    rc = nd500_run_stage_dom(path, &info, why, sizeof why);
    snprintf(what, sizeof what, "a domain that is not there names the file only (%d, \"%s\")", rc, why);
    check(rc == -2 && strcmp(why, "DOM load failed: NONE.DOM") == 0, what);

    static const uint8_t short_dom[4] = { 0, 0, 0, 0 };
    write_file(dir, "SHORT.DOM", short_dom, sizeof short_dom);
    snprintf(path, sizeof path, "%s/SHORT.DOM", dir);
    rc = nd500_run_stage_dom(path, &info, why, sizeof why);
    snprintf(what, sizeof what, "a domain that cannot be read names the file only (%d, \"%s\")", rc, why);
    check(rc == -2 && strstr(why, "SHORT.DOM") != NULL && strstr(why, root) == NULL, what);
    ndlib_close_dom();

    nd500_run_machine_stop(&g_machine, &g_cpu);
    if (chdir(cwd) != 0) perror("chdir");
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0) fprintf(stderr, "could not remove %s\n", root);
    printf("%s\n", failures ? "FAILURES PRESENT" : "All run-stop tests passed");
    return failures ? 1 : 0;
}
