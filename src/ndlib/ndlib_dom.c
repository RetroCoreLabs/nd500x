/*
 * ndlib_dom.c - DOM/SEG file loader
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Loads DOM (Domain) or SEG (Segment) files including header and segment data.
 *
 * Reference: ND-860289-2-EN ND Linker User Guide and Reference Manual
 */

#include "ndlib.h"
#include "nd500_dom.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#ifdef ND500X_WITH_NDMON
#include <ndmon/mon_host_files.h>
#include <ndmon/mon_path.h>
#endif

/*============================================================================
 * Loaded file structure - holds header and all segment data
 *============================================================================*/
struct Nd500StagedDom {
    nd500_header_t header;
    int is_dom;                         /* 1=DOM, 0=SEG */
    uint8_t *segment_data[32];          /* Loaded segment program data */
    uint32_t segment_size[32];          /* Size of each program segment */
    uint32_t segment_load_addr[32];     /* Load address for each segment */
    uint8_t *data_data[32];             /* Loaded segment data sections */
    uint32_t data_size[32];             /* Size of each data section */
    uint32_t data_load_addr[32];        /* Load address for data sections */
    char filepath[256];
    FILE* file;
    int is_loaded;

    /* The segment of the old-format domain staged last (ndlib_staged_old_segment). */
    char old_segment_name[64];
    char old_segment_owner[64];
    int old_segment_set;
};

/* The object of the functions without one: the shell's, the debugger's and the tools'. */
static Nd500StagedDom g_default_dom;

Nd500StagedDom* ndlib_staged_new(void) {
    return (Nd500StagedDom*)calloc(1, sizeof(Nd500StagedDom));
}

void ndlib_staged_free(Nd500StagedDom* d) {
    if (!d) return;
    ndlib_staged_close(d);
    free(d);
}

/* As ndmonlib opens files (mon_hf_open_read_stream): through the host's own file entry when it has one
 * (a domain on an entered disc image, sintranx BUGS S113), else a FIFO, a socket or a device is not
 * opened and the open never waits. The reason is not used: the callers answer with their own codes. In
 * the build without ndmonlib there is no SINTRAN root and no shell: a plain open. */
static FILE* dom_open(const char* path) {
#ifdef ND500X_WITH_NDMON
    const char* why = NULL;
    return mon_hf_open_read_stream(path, &why);
#else
    return fopen(path, "rb");
#endif
}

/*============================================================================
 * Offset constants for reading from raw header
 *============================================================================*/
#define OFF_LINKLOCK    0x00
#define OFF_VERSION     0x04
#define OFF_REVISION    0x05
#define OFF_FLAGS       0x06
#define OFF_MACHINE     0x07
#define OFF_OS_ID       0x08

/* Common part offsets */
#define OFF_DEB_LB      0xC8
#define OFF_DEB_SZ      0xCC
#define OFF_LINK_LB     0xD0
#define OFF_LINK_SZ     0xD4
#define OFF_STADDR      0xD8
#define OFF_RESTADDR    0xDC
#define OFF_THA         0xE0

/* DOM segment table */
#define OFF_DOM_SEGTAB  0x254
#define SEG_DESC_SIZE   56      /* 28 bytes program + 28 bytes data */
#define SEG_PART_SIZE   28

/* Segment part field offsets (within a 28-byte segment part) */
#define SEG_OFF_LB      0
#define SEG_OFF_SZ      4
#define SEG_OFF_ATT     8
#define SEG_OFF_FLA     12
#define SEG_OFF_FUA     16
#define SEG_OFF_AFA     20
#define SEG_OFF_MINP    24
#define SEG_OFF_MAXP    26

/*============================================================================
 * Attribute checking
 *============================================================================*/

/* Check if segment is linked (ATT bit 14) */
static int is_linked_segment(const uint8_t* att_ptr) {
    uint32_t att = nd500_read32(att_ptr);
    return (att & ND500_SEG_ATT_LINKED_SEGMENT) != 0;
}

/* Check if segment slot is used (ATT bit 13) */
static int is_segment_used(const uint8_t* att_ptr) {
    uint32_t att = nd500_read32(att_ptr);
    return (att & ND500_SEG_ATT_SEGMENT_USED) != 0;
}

/* Should we load this segment from the file? */
static int should_load_segment(const uint8_t* att_ptr) {
    /* Load if: NOT linked AND marked as used */
    return !is_linked_segment(att_ptr) && is_segment_used(att_ptr);
}

/*============================================================================
 * Bounds validation
 *============================================================================*/
static int validate_segment_bounds(uint32_t lb, uint32_t sz, long file_size) {
    if (sz == 0) return 0;              /* Empty, skip */
    if (sz > (uint32_t)file_size) return -1;
    if (lb > (uint32_t)file_size) return -1;
    if (lb + sz > (uint32_t)file_size) return -1;
    if (sz > 0x10000000) return -1;     /* > 256MB - likely garbage */
    return 1;                           /* Valid */
}

/*============================================================================
 * Calculate body start (where segment data begins in file)
 *============================================================================*/
static uint32_t get_body_start(const uint8_t* raw) {
    uint32_t link_lb = nd500_read32(&raw[OFF_LINK_LB]);
    uint32_t link_sz = nd500_read32(&raw[OFF_LINK_SZ]);
    return link_lb + link_sz;
}

/*============================================================================
 * Load DOM file segments (32 segment descriptors at 0x254)
 *============================================================================*/
static int load_dom_segments(Nd500StagedDom* d) {
    FILE* f = d->file;
    const uint8_t* raw = d->header.raw;

    /* Get file size */
    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);

    /* Iterate all 32 segments */
    for (int i = 0; i < ND500_MAX_SEGMENTS; i++) {
        /* Calculate offset to this segment descriptor */
        uint32_t seg_offset = OFF_DOM_SEGTAB + (i * SEG_DESC_SIZE);
        const uint8_t* prog_ptr = &raw[seg_offset];
        const uint8_t* data_ptr = &raw[seg_offset + SEG_PART_SIZE];

        /* Track loaded ranges for overlap detection */
        uint32_t prog_lb = 0, prog_sz = 0, data_lb = 0, data_sz = 0;
        int prog_loaded = 0, data_loaded = 0;

        /* Check PROGRAM part */
        const uint8_t* prog_att = &prog_ptr[SEG_OFF_ATT];
        if (should_load_segment(prog_att)) {
            uint32_t lb = nd500_read32(&prog_ptr[SEG_OFF_LB]);
            uint32_t sz = nd500_read32(&prog_ptr[SEG_OFF_SZ]);

            int valid = validate_segment_bounds(lb, sz, file_size);
            if (valid == 1) {
                d->segment_data[i] = malloc(sz);
                if (d->segment_data[i]) {
                    fseek(f, lb, SEEK_SET);
                    size_t read = fread(d->segment_data[i], 1, sz, f);
                    if (read == sz) {
                        d->segment_size[i] = sz;
                        /* FLA (Fixed Lower Address) is the load address */
                        d->segment_load_addr[i] = nd500_read32(&prog_ptr[SEG_OFF_FLA]);
                        /* Track for overlap detection */
                        prog_lb = lb; prog_sz = sz; prog_loaded = 1;
                        nd500_log("DOM Load: Seg[%d] PROG: file=0x%08X..0x%08X size=%u load_addr=0x%08X",
                                  i, lb, lb + sz - 1, sz, d->segment_load_addr[i]);
                    } else {
                        free(d->segment_data[i]);
                        d->segment_data[i] = NULL;
                    }
                }
            }
        }

        /* Check DATA part */
        const uint8_t* data_att = &data_ptr[SEG_OFF_ATT];
        if (should_load_segment(data_att)) {
            uint32_t lb = nd500_read32(&data_ptr[SEG_OFF_LB]);
            uint32_t sz = nd500_read32(&data_ptr[SEG_OFF_SZ]);

            int valid = validate_segment_bounds(lb, sz, file_size);
            if (valid == 1) {
                d->data_data[i] = malloc(sz);
                if (d->data_data[i]) {
                    fseek(f, lb, SEEK_SET);
                    size_t read = fread(d->data_data[i], 1, sz, f);
                    if (read == sz) {
                        d->data_size[i] = sz;
                        d->data_load_addr[i] = nd500_read32(&data_ptr[SEG_OFF_FLA]);
                        /* Track for overlap detection */
                        data_lb = lb; data_sz = sz; data_loaded = 1;
                        nd500_log("DOM Load: Seg[%d] DATA: file=0x%08X..0x%08X size=%u load_addr=0x%08X",
                                  i, lb, lb + sz - 1, sz, d->data_load_addr[i]);
                    } else {
                        free(d->data_data[i]);
                        d->data_data[i] = NULL;
                    }
                }
            }
        }

        /* Check for overlap between PROG and DATA file regions */
        if (prog_loaded && data_loaded) {
            uint32_t prog_end = prog_lb + prog_sz;
            uint32_t data_end = data_lb + data_sz;
            if (prog_lb < data_end && data_lb < prog_end) {
                nd500_log("DOM Load: WARNING Seg[%d] OVERLAP! PROG=[0x%X..0x%X] DATA=[0x%X..0x%X]",
                          i, prog_lb, prog_end - 1, data_lb, data_end - 1);
            }
        }
    }

    return 0;
}

/*============================================================================
 * Load SEG file segments (single segment in SEG-specific area)
 *============================================================================*/

/* :SEG header offsets, read off the four BACKUP-MANAGER B02 segment files on floppy
 * 211226B02-EN-01D (BM-FILERE/OPERAT/DEFINI/SCHED-EN-B02:SEG): the program part's ATT
 * (10002000) is at byte 0x18 and the data part's (E1002000) at 0x34, so the 28-byte parts start at
 * 0x10 and 0x2C; in all four the data part ends exactly at the end of the file. The OCR of
 * ND-860289-2-EN page 250 reads 0024/0060, and C# SEGHeader.cs used 0x14/0x30 from it: 4 bytes
 * too far. The two bytes at 0x48 (manual 0110, "PR DA") are the logical segment numbers of the
 * program and the data part: 1 and 2 in all four, where BM-FILERE-B02:DOM links its segment 1
 * program part and its segment 2 data part. */
#define OFF_SEG_PROGRAM 0x10
#define OFF_SEG_DATA    0x2C
#define OFF_SEG_PR_NO   0x48
#define OFF_SEG_DA_NO   0x49

static int load_seg_segments(Nd500StagedDom* d) {
    FILE* f = d->file;
    const uint8_t* raw = d->header.raw;

    /* Get file size */
    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);

    uint32_t body_start = get_body_start(raw);

    /* Program part */
    const uint8_t* prog_ptr = &raw[OFF_SEG_PROGRAM];
    const uint8_t* prog_att = &prog_ptr[SEG_OFF_ATT];

    if (should_load_segment(prog_att)) {
        uint32_t lb = nd500_read32(&prog_ptr[SEG_OFF_LB]);
        uint32_t sz = nd500_read32(&prog_ptr[SEG_OFF_SZ]);

        /* For SEG files, LB might be relative to body_start if < header size */
        if (lb < ND500_HEADER_SIZE && sz > 0) {
            lb = body_start;
        }

        int valid = validate_segment_bounds(lb, sz, file_size);
        if (valid == 1) {
            d->segment_data[0] = malloc(sz);
            if (d->segment_data[0]) {
                fseek(f, lb, SEEK_SET);
                size_t read = fread(d->segment_data[0], 1, sz, f);
                if (read == sz) {
                    d->segment_size[0] = sz;
                    d->segment_load_addr[0] = nd500_read32(&prog_ptr[SEG_OFF_FLA]);
                } else {
                    free(d->segment_data[0]);
                    d->segment_data[0] = NULL;
                }
            }
        }
    }

    /* Data part */
    const uint8_t* data_ptr = &raw[OFF_SEG_DATA];
    const uint8_t* data_att = &data_ptr[SEG_OFF_ATT];

    if (should_load_segment(data_att)) {
        uint32_t lb = nd500_read32(&data_ptr[SEG_OFF_LB]);
        uint32_t sz = nd500_read32(&data_ptr[SEG_OFF_SZ]);

        int valid = validate_segment_bounds(lb, sz, file_size);
        if (valid == 1) {
            d->data_data[0] = malloc(sz);
            if (d->data_data[0]) {
                fseek(f, lb, SEEK_SET);
                size_t read = fread(d->data_data[0], 1, sz, f);
                if (read == sz) {
                    d->data_size[0] = sz;
                    d->data_load_addr[0] = nd500_read32(&data_ptr[SEG_OFF_FLA]);
                } else {
                    free(d->data_data[0]);
                    d->data_data[0] = NULL;
                }
            }
        }
    }

    return 0;
}

/*============================================================================
 * Free loaded segment data
 *============================================================================*/
static void free_segment_data(Nd500StagedDom* d) {
    for (int i = 0; i < 32; i++) {
        if (d->segment_data[i]) {
            free(d->segment_data[i]);
            d->segment_data[i] = NULL;
        }
        if (d->data_data[i]) {
            free(d->data_data[i]);
            d->data_data[i] = NULL;
        }
        d->segment_size[i] = 0;
        d->data_size[i] = 0;
    }
}

/*============================================================================
 * Public API
 *============================================================================*/

int ndlib_staged_load_header(Nd500StagedDom* d, const char* path) {
    /* Close any previously open file and free data */
    ndlib_staged_close(d);

    /* Open DOM file */
    FILE* f = dom_open(path);
    if (!f) {
        return -1;  /* File not found */
    }

    /* Read 4096-byte header */
    size_t bytes_read = fread(d->header.raw, 1, ND500_HEADER_SIZE, f);
    if (bytes_read != ND500_HEADER_SIZE) {
        fclose(f);
        return -2;  /* Header read failed */
    }

    /* Detect file type */
    d->is_dom = nd500_is_dom_file(&d->header);

    /* Keep file open for segment loading */
    d->file = f;
    strncpy(d->filepath, path, sizeof(d->filepath) - 1);
    d->filepath[sizeof(d->filepath) - 1] = '\0';
    d->is_loaded = 1;

    return 0;
}

int ndlib_staged_load_segments(Nd500StagedDom* d) {
    if (!d->is_loaded || !d->file) {
        return -1;
    }

    if (d->is_dom) {
        return load_dom_segments(d);
    } else {
        return load_seg_segments(d);
    }
}

void ndlib_staged_close(Nd500StagedDom* d) {
    free_segment_data(d);
    if (d->file) {
        fclose(d->file);
    }
    memset(d, 0, sizeof *d);
    d->old_segment_set = 0;
}

int ndlib_staged_old_segment(Nd500StagedDom* d, char* name, size_t name_len, char* owner, size_t owner_len) {
    if (!d->old_segment_set) return -1;
    if (name && name_len) snprintf(name, name_len, "%s", d->old_segment_name);
    if (owner && owner_len) snprintf(owner, owner_len, "%s", d->old_segment_owner);
    return 0;
}

const nd500_header_t* ndlib_staged_header(Nd500StagedDom* d) {
    return d->is_loaded ? &d->header : NULL;
}

FILE* ndlib_staged_file(Nd500StagedDom* d) {
    return d->file;
}

int ndlib_staged_is_loaded(Nd500StagedDom* d) {
    return d->is_loaded;
}

int ndlib_staged_is_dom_file(Nd500StagedDom* d) {
    return d->is_loaded ? d->is_dom : 0;
}

const char* ndlib_staged_filepath(Nd500StagedDom* d) {
    return d->is_loaded ? d->filepath : NULL;
}

/*============================================================================
 * Segment access functions
 *============================================================================*/

int ndlib_staged_segment_count(Nd500StagedDom* d) {
    if (!d->is_loaded) return 0;

    int count = 0;
    for (int i = 0; i < 32; i++) {
        if (d->segment_data[i] || d->data_data[i]) {
            count++;
        }
    }
    return count;
}

const uint8_t* ndlib_staged_segment_data(Nd500StagedDom* d, int index, uint32_t* out_size, uint32_t* out_load_addr) {
    if (!d->is_loaded || index < 0 || index >= 32) {
        if (out_size) *out_size = 0;
        if (out_load_addr) *out_load_addr = 0;
        return NULL;
    }

    if (out_size) *out_size = d->segment_size[index];
    if (out_load_addr) *out_load_addr = d->segment_load_addr[index];
    return d->segment_data[index];
}

const uint8_t* ndlib_staged_data_section(Nd500StagedDom* d, int index, uint32_t* out_size, uint32_t* out_load_addr) {
    if (!d->is_loaded || index < 0 || index >= 32) {
        if (out_size) *out_size = 0;
        if (out_load_addr) *out_load_addr = 0;
        return NULL;
    }

    if (out_size) *out_size = d->data_size[index];
    if (out_load_addr) *out_load_addr = d->data_load_addr[index];
    return d->data_data[index];
}

/*============================================================================
 * Linked free segments
 *============================================================================*/

/* The name of the free segment file that segment `index` of the staged :DOM links to, as the
 * header holds it without the closing apostrophe ("BM-FILERE-XX-B02:SEG",
 * "(SYSTEM)FORTRAN-LIB-K02:SEG"). A linked part has no contents in the file: its LB holds two
 * 16-bit indexes, of the first and of the last byte (the apostrophe) of the name in the name
 * pool, which follows the 32 segment descriptors (read off BM-FILERE-B02:DOM and TEST-REAL:DOM;
 * no manual describes it). 1 with name[] set, 0 not linked, -1 linked and the name cannot be
 * read. */
int ndlib_staged_linked_segment(Nd500StagedDom* d, int index, char* name, size_t size) {
    if (!d->is_loaded || !d->is_dom || index < 0 || index >= 32 || size == 0) return 0;
    const uint8_t* raw = d->header.raw;
    const uint32_t pool = OFF_DOM_SEGTAB + 32u * SEG_DESC_SIZE;
    name[0] = '\0';
    for (int part = 0; part < 2; part++) {
        const uint8_t* p = &raw[OFF_DOM_SEGTAB + index * SEG_DESC_SIZE + part * SEG_PART_SIZE];
        if (!is_linked_segment(&p[SEG_OFF_ATT])) continue;
        const uint32_t lb = nd500_read32(&p[SEG_OFF_LB]);
        const uint32_t first = lb >> 16, last = lb & 0xFFFFu;
        if (last < first || pool + last >= sizeof d->header.raw || last - first >= size ||
            raw[pool + last] != '\'')
            return -1;
        memcpy(name, &raw[pool + first], last - first);
        name[last - first] = '\0';
        return 1;
    }
    return 0;
}

/* Place the linked parts of segment `index` of the staged :DOM from the free segment file at
 * `seg_path` (`seg_name` is the name as the domain gives it, used in the texts).
 *
 * ND-860289-2-EN 3.1.2: a free segment has a number 0..31 and occupies that number in the domain
 * linked to it; the domain part holds, instead of LB and SZ, the name indexes and the LINKKEY,
 * which "should match the LINK LOCK" of the segment file (Appendix E, and BM-FILERE-B02:DOM's
 * key FFFF0000 is the lock of BM-FILERE-XX-B02:SEG's English copies). Each domain gets its own
 * copy of the data part unless SHARED-DATA-SEGMENT is set (ND-860289-2-EN, OPEN-SEGMENT); one
 * run places one domain, so a copy is what is placed here.
 *
 * Not placed, and refused by name: a segment file with free segments of its own (included
 * segments), a link key that does not match, a part whose number is not `index`. The real
 * monitor's texts for these (ILLEGAL FREE SEGMENT, IS NOT A SEGMENT FILE, ... in ND-500-MON's
 * error list) are not measured, so the texts are nd500x's own.
 *
 * 0 placed, -2 with why[] set. */
int ndlib_staged_place_free_segment(Nd500StagedDom* d, int index, const char* seg_path, const char* seg_name,
                                    char* why, size_t whyn) {
    if (!d->is_loaded || !d->is_dom || index < 0 || index >= 32) {
        snprintf(why, whyn, "%s: no domain staged to link it to", seg_name);
        return -2;
    }
    FILE* f = dom_open(seg_path);
    if (!f) {
        snprintf(why, whyn, "%s cannot be opened", seg_name);
        return -2;
    }
    static uint8_t h[ND500_HEADER_SIZE];
    fseek(f, 0, SEEK_END);
    const long file_size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (file_size < (long)sizeof h || fread(h, 1, sizeof h, f) != sizeof h) {
        fclose(f);
        snprintf(why, whyn, "%s is shorter than a segment file header", seg_name);
        return -2;
    }
    /* The segment file's own linked segments: the 32 descriptors at the same place as a domain's
     * (Appendix E: the common part of the two headers is aligned), one with ATT.LINKED is an
     * included segment. */
    for (int s = 0; s < 32; s++)
        for (int part = 0; part < 2; part++)
            if (is_linked_segment(&h[OFF_DOM_SEGTAB + s * SEG_DESC_SIZE + part * SEG_PART_SIZE + SEG_OFF_ATT])) {
                fclose(f);
                snprintf(why, whyn, "%s links free segments of its own, which nd500x does not place", seg_name);
                return -2;
            }
    const uint32_t lock = nd500_read32(&h[OFF_LINKLOCK]);
    const uint8_t* dom = &d->header.raw[OFF_DOM_SEGTAB + index * SEG_DESC_SIZE];
    for (int part = 0; part < 2; part++) {
        const uint8_t* dp = &dom[part * SEG_PART_SIZE];
        if (!is_linked_segment(&dp[SEG_OFF_ATT])) continue;
        const uint32_t key = nd500_read32(&dp[SEG_OFF_SZ]);
        if (key != lock) {
            fclose(f);
            snprintf(why, whyn, "%s: link key %08X does not match the segment's lock %08X", seg_name, key, lock);
            return -2;
        }
        const uint8_t* sp = &h[part == 0 ? OFF_SEG_PROGRAM : OFF_SEG_DATA];
        const int number = h[part == 0 ? OFF_SEG_PR_NO : OFF_SEG_DA_NO];
        if (number != index || !is_segment_used(&sp[SEG_OFF_ATT])) {
            fclose(f);
            snprintf(why, whyn, "%s: its %s part is segment %d, the domain links it as segment %d", seg_name,
                     part == 0 ? "program" : "data", number, index);
            return -2;
        }
        const uint32_t lb = nd500_read32(&sp[SEG_OFF_LB]);
        const uint32_t sz = nd500_read32(&sp[SEG_OFF_SZ]);
        uint8_t* bytes = NULL;
        if (validate_segment_bounds(lb, sz, file_size) != 1 || (bytes = malloc(sz)) == NULL ||
            fseek(f, (long)lb, SEEK_SET) != 0 || fread(bytes, 1, sz, f) != sz) {
            free(bytes);
            fclose(f);
            snprintf(why, whyn, "%s: its %s part (%u bytes at %u) cannot be read", seg_name,
                     part == 0 ? "program" : "data", (unsigned)sz, (unsigned)lb);
            return -2;
        }
        uint8_t** slot = part == 0 ? &d->segment_data[index] : &d->data_data[index];
        free(*slot);
        *slot = bytes;
        if (part == 0) {
            d->segment_size[index] = sz;
            d->segment_load_addr[index] = nd500_read32(&sp[SEG_OFF_FLA]);
        } else {
            d->data_size[index] = sz;
            d->data_load_addr[index] = nd500_read32(&sp[SEG_OFF_FLA]);
        }
    }
    fclose(f);
    return 0;
}

/*============================================================================
 * Segment info for display
 *============================================================================*/

int ndlib_staged_segment_info(Nd500StagedDom* d, int index, uint32_t* prog_size, uint32_t* prog_addr,
                               uint32_t* data_size, uint32_t* data_addr,
                               int* is_linked, int* is_used) {
    if (!d->is_loaded || index < 0 || index >= 32) {
        return -1;
    }

    const uint8_t* raw = d->header.raw;

    if (d->is_dom) {
        /* DOM: segment descriptor at 0x254 + index * 56 */
        uint32_t seg_offset = OFF_DOM_SEGTAB + (index * SEG_DESC_SIZE);
        const uint8_t* prog_ptr = &raw[seg_offset];
        const uint8_t* data_ptr = &raw[seg_offset + SEG_PART_SIZE];

        if (prog_size) *prog_size = nd500_read32(&prog_ptr[SEG_OFF_SZ]);
        if (prog_addr) *prog_addr = nd500_read32(&prog_ptr[SEG_OFF_FLA]);
        if (data_size) *data_size = nd500_read32(&data_ptr[SEG_OFF_SZ]);
        if (data_addr) *data_addr = nd500_read32(&data_ptr[SEG_OFF_FLA]);
        if (is_linked) *is_linked = is_linked_segment(&prog_ptr[SEG_OFF_ATT]) ||
                                    is_linked_segment(&data_ptr[SEG_OFF_ATT]);
        if (is_used) *is_used = is_segment_used(&prog_ptr[SEG_OFF_ATT]) ||
                                is_segment_used(&data_ptr[SEG_OFF_ATT]);
    } else {
        /* SEG: only index 0 is valid */
        if (index != 0) return -1;

        const uint8_t* prog_ptr = &raw[OFF_SEG_PROGRAM];
        const uint8_t* data_ptr = &raw[OFF_SEG_DATA];

        if (prog_size) *prog_size = nd500_read32(&prog_ptr[SEG_OFF_SZ]);
        if (prog_addr) *prog_addr = nd500_read32(&prog_ptr[SEG_OFF_FLA]);
        if (data_size) *data_size = nd500_read32(&data_ptr[SEG_OFF_SZ]);
        if (data_addr) *data_addr = nd500_read32(&data_ptr[SEG_OFF_FLA]);
        if (is_linked) *is_linked = is_linked_segment(&prog_ptr[SEG_OFF_ATT]) ||
                                    is_linked_segment(&data_ptr[SEG_OFF_ATT]);
        if (is_used) *is_used = is_segment_used(&prog_ptr[SEG_OFF_ATT]) ||
                                is_segment_used(&data_ptr[SEG_OFF_ATT]);
    }

    return 0;
}

/*============================================================================
 * OLD-FORMAT DOMAIN: a :PSEG / :DSEG pair described by DESCRIPTION-FILE:DESC
 *
 * Before the self-contained :DOM file existed, a linked ND-500 domain was
 * three files on the owning user - <name>:PSEG, <name>:DSEG, <name>:LINK -
 * plus one entry in that user's DESCRIPTION-FILE:DESC (ND-30.003.007 System
 * Supervisor, "old domain format"; docs/CONVERT_DOMAIN_FORMAT_AND_USAGE.md).
 * The DESC entry is what turns the bare files into a runnable domain: it holds
 * the start address, the trap handler address (THA), the trap enable word and
 * the segment number. The DESC byte layout is include/nd500_desc.h.
 *
 * This loader stages such a domain exactly as if it had been
 * read from a :DOM, so ndlib_dom_load_to_machine() places it unchanged. The
 * mapping below is not invented: it reproduces what the vendor CONVERT-DOMAIN
 * (A03) program writes when it converts the same files, checked on two
 * conversions made under nd500x (both read with a header dump script):
 *
 *   $ND500USERS/FLOPPY-USER/LINKAGE-LOAD-H02.DOM  (from the DESC
 *   entry LINKAGE-LOAD-H02: STADR b0000dd1, THA b0215310, ENABLEINT 0ffe00ac,
 *   PSEG use bit 22, .pseg 123989 bytes, .dseg 2184977 bytes)
 *     -> STADDR b0000dd1, THA b0215310, OTE1 fc015800, OTE2 0000001f,
 *        seg 22 PROG sz 123989 att 10002000, seg 22 DATA sz 2184977
 *        att e1002000, FLA 0 on both, TEMM1 fffffa00, TEMM2 0000001f
 *   $ND500USERS/SYSTEM/LED-NEW.DOM  (from LED-B03: STADR 08000004,
 *   THA 0806011c, ENABLEINT 0, PSEG use bit 1, .pseg 223695, .dseg 394525)
 *     -> STADDR 08000004, THA 0806011c, OTE 0, seg 1 PROG sz 223695,
 *        seg 1 DATA sz 394525, same ATT/TEMM values
 *
 * So: the WHOLE .pseg is the program segment image from segment offset 0, the
 * WHOLE .dseg is the data segment image from offset 0 (DLB is not an offset
 * into the segment - LINKAGE-LOAD has DLB 75834 and its converted DATA size
 * is still the full file), the segment number is the one bit set in the
 * domain entry's PSEG/DSEG use bitmaps, and start address and THA are copied.
 *
 * ENABLEINT -> OTE: every one of the 15 set bits of 0ffe00ac lands 9 bits
 * higher in the 64-bit OTE (OTE1 = low word, OTE2 = high word):
 *   bits 2,3,5,7 -> OTE1 bits 11,12,14,16; bits 17..22 -> OTE1 26..31;
 *   bits 23..27 -> OTE2 0..4.  OTE1 = ENABLEINT << 9, OTE2 = ENABLEINT >> 23.
 * That is derived from ONE non-zero sample (plus the trivial LED zero); it is
 * exact for that sample but has no second witness. TEMM is the same constant
 * in both conversions and is copied as such.
 *
 * All 13 DESC files known to this project (docs/CONVERT_DOMAIN_FORMAT_AND_USAGE.md
 * section B, NDInsight SINTRAN/File-Formats/samples) describe exactly ONE
 * segment per domain with PSEG use == DSEG use. A domain whose segment chain
 * has more than one entry is refused: the segment entry's own segment-number
 * field is not decoded (nd500_desc.h), so the entries could not be told apart
 * without guessing.
 *============================================================================*/

#include "nd500_desc.h"

static void olddom_err(char* err, size_t n, const char* fmt, ...) {
    if (!err || n == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

static int olddom_read_file(const char* path, uint8_t** out, uint32_t* out_size) {
    *out = NULL; *out_size = 0;
    FILE* f = dom_open(path);
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0 || sz > 0x10000000L) { fclose(f); return -1; }
    uint8_t* buf = malloc(sz > 0 ? (size_t)sz : 1);
    if (!buf) { fclose(f); return -1; }
    fseek(f, 0, SEEK_SET);
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return -1; }
    fclose(f);
    *out = buf; *out_size = (uint32_t)sz;
    return 0;
}

/* Copy a DESC name field: up to max bytes, ended by the 0x27 terminator. */
static void olddom_name(const uint8_t* p, size_t max, char* out, size_t n) {
    size_t i = 0;
    while (i < max && i + 1 < n && p[i] != DESC_DOMAIN_DNAME_TERMINATOR && p[i] != 0) {
        out[i] = (char)p[i];
        i++;
    }
    out[i] = '\0';
}

static int olddom_strieq(const char* a, const char* b) {
    while (*a && *b) {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Last directory separator in a path, or NULL. On Windows a host path can hold '\\' as well
 * as '/': ndmonlib's mon_translate_path joins the root and the user folder with '\\' there
 * (seen in sintranx's Windows CI, 2026-12-23: "...\\SYSTEM\\DESCRIPTION-FILE.DESC"). Elsewhere
 * '\\' is an ordinary file-name character, so only '/' counts. */
static const char* olddom_last_sep(const char* path) {
    const char* last = NULL;
    for (const char* p = path; *p; p++) {
#ifdef _WIN32
        if (*p == '/' || *p == '\\') last = p;
#else
        if (*p == '/') last = p;
#endif
    }
    return last;
}

/* Directory part of a path (no trailing slash); "." when there is none. */
static void olddom_dirname(const char* path, char* out, size_t n) {
    const char* last = olddom_last_sep(path);
    if (!last) { snprintf(out, n, "."); return; }
    size_t len = (size_t)(last - path);
    if (len == 0) len = 1;              /* "/x" -> "/" */
    if (len >= n) len = n - 1;
    memcpy(out, path, len);
    out[len] = '\0';
}

/* Locate <NAME>.<TYPE> for a DESC segment file name of the form
 * "(directory:user)NAME" or "NAME". Tried in order (root = the parent of
 * the DESC's directory, i.e. the sintran-root/USER layout):
 *   <root>/<user>/NAME.TYPE   only when the name carries a (directory:user)
 *                             prefix - where the DESC says the file is;
 *   <DESC directory>/NAME.TYPE   the owning user's own directory;
 *   <root>/SYSTEM/NAME.TYPE   the SINTRAN own-directory-then-(SYSTEM) rule
 *                             that every unqualified file open follows
 *                             (docs/SINTRAN-CONVENTIONS.md), so a pair kept
 *                             under SYSTEM is reachable from any user's DESC.
 * Returns 1 with out[] filled, 0 if none exists. */
static int olddom_segment_file(const char* desc_path, const char* sname,
                               const char* type, char* out, size_t n) {
    char user[64] = "";
    const char* name = sname;
    if (*sname == '(') {
        const char* close = strchr(sname, ')');
        if (close) {
            const char* colon = memchr(sname, ':', (size_t)(close - sname));
            const char* u = colon ? colon + 1 : sname + 1;
            size_t ul = (size_t)(close - u);
            if (ul >= sizeof(user)) ul = sizeof(user) - 1;
            memcpy(user, u, ul);
            user[ul] = '\0';
            name = close + 1;
        }
    }
    char desc_dir[512], root[512];
    olddom_dirname(desc_path, desc_dir, sizeof desc_dir);
    olddom_dirname(desc_dir, root, sizeof root);
    if (user[0]) {
        snprintf(out, n, "%s/%s/%s.%s", root, user, name, type);
        FILE* f = dom_open(out);
        if (f) { fclose(f); return 1; }
    }
    snprintf(out, n, "%s/%s.%s", desc_dir, name, type);
    FILE* f = dom_open(out);
    if (f) { fclose(f); return 1; }
    snprintf(out, n, "%s/SYSTEM/%s.%s", root, name, type);
    f = dom_open(out);
    if (f) { fclose(f); return 1; }
    return 0;
}

static void olddom_write32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

/* The segment number of a segment entry: the word at byte 86, program segment in bits 15-11,
 * data segment in bits 10-6. Read from the DESCRIPTION-FILE:DESC of HD00_imaged.img user
 * DOMAIN-USER (2026-12-01): in all 12 entries the number is the one the domain's use bitmaps
 * name (LINKAGE-LOAD-H02 22, FORTRAN-LIB-K02 30, WP-DUMMY-ENCRYPT 3, WP-PRINT-N08 2, the
 * others 1), and the two numbers are the same in every entry. */
#define OLDDOM_SEGNO_OFFSET 86
/* An element of the list at DESC_SEGMENT_ADDSGELEM_OFFSET: a segment of another domain this
 * one uses. Bytes 0-3 the file position of that segment's entry, bytes 6-7 its program segment
 * number here in bits 15-11 (bits 10-6 are 0: 1800H and 0800H); the data segment number is the
 * other entry's own, which is the same number there. Read from the same DESC: WP-500-N08 (own segment 1,
 * use bitmaps 0AH) has one element naming WP-DUMMY-ENCRYPT's entry as segment 3, WP-PRINT-N08
 * (own 2, bitmaps 06H) one naming WP-500-N08's entry as segment 1; the next element is zero.
 * Bytes 4-5 (0186H and 0102H) are not understood. The list ends at a zero position. */
#define OLDDOM_ADD_SEGNO_OFFSET 6
#define OLDDOM_MAX_SEGS (2 * ND500_MAX_SEGMENTS)
/* The word at byte 58 (SEGTYPE in the manual). Bit 20B is set on every entry named ...-COM,
 * ...-COMMON or ...-FIX of HD00_imaged.img users SIB2-500 (11 entries): PSIZE 0, no :PSEG
 * file, and data files that do not follow DLB+DSIZE+1 (SIB-MAIN-COM-F04:DSEG 0 bytes for DSIZE
 * 22AF4H, SIB2A-COMMON:DSEG DSIZE+1 bytes with DLB 4). How SINTRAN loads them is not known,
 * so such a segment is refused by name. */
#define OLDDOM_FLAGS_OFFSET 58
#define OLDDOM_FLAG_NOT_UNDERSTOOD 020u
/* Bit 4B of the same word: set on the entries of the DESC's own user, clear on the copies a
 * DESC holds of other users' entries (DIALOG-SYS: WP-500-N08 154001B, SIBAS-LIBRARY-F
 * 154401B; at home 154005B and 154405B). A copy keeps its element list, whose positions are
 * in the other user's DESC (SIBAS-LIBRARY-F's copy points at 43000B, no entry in
 * DIALOG-SYS's DESC), so elements are followed for own entries only. Read from the DESC files
 * of HD00_imaged.img users DOMAIN-USER, SIB2-500 and DIALOG-SYS (2026-12-01). */
#define OLDDOM_FLAG_OWN 04u

typedef struct {
    uint32_t entry;   /* file position of the segment entry */
    int segno;        /* the segment number in this domain */
    int other;        /* 1: the segment of another domain or another user */
} OldDomSeg;

static int olddom_word_segno(uint16_t w, int* pno, int* dno) {
    *pno = (w >> 11) & 31;
    *dno = (w >> 6) & 31;
    return *pno == *dno;
}

/* The domain's segments, following its own entry chain from `link` and the elements each
 * entry lists. Anything that does not fit the layout above is refused by name. */
static int olddom_collect(const uint8_t* desc, uint32_t desc_size, uint32_t link,
                          OldDomSeg* segs, int* nsegs, const char* desc_path,
                          const char* domain_name, char* err, size_t err_len) {
    uint32_t seen = 0;
    int guard = 0;
    while (link != 0) {
        if (link + DESC_SEGMENT_ENTRY_SIZE > desc_size || ++guard > ND500_MAX_SEGMENTS) {
            olddom_err(err, err_len, "%s: domain %s: segment entry chain broken at 0x%08X",
                       desc_path, domain_name, link);
            return -1;
        }
        const uint8_t* e = desc + link;
        int pno, dno;
        if (desc_read16(e + OLDDOM_FLAGS_OFFSET) & OLDDOM_FLAG_NOT_UNDERSTOOD) {
            char sn[DESC_SEGMENT_SNAME_SIZE + 1];
            olddom_name(e + DESC_SEGMENT_SNAME_OFFSET, DESC_SEGMENT_SNAME_SIZE, sn, sizeof sn);
            olddom_err(err, err_len, "%s: domain %s: segment %s has flag 20B in its type word "
                       "(a data segment without program part, like the ...-COMMON segments); "
                       "how SINTRAN loads it is not known", desc_path, domain_name, sn);
            return -1;
        }
        if (!olddom_word_segno(desc_read16(e + OLDDOM_SEGNO_OFFSET), &pno, &dno)) {
            olddom_err(err, err_len, "%s: domain %s: segment entry at 0x%08X has program segment "
                       "%d and data segment %d (different numbers not seen in any DESC)",
                       desc_path, domain_name, link, pno, dno);
            return -1;
        }
        if (seen & (1u << pno)) {
            olddom_err(err, err_len, "%s: domain %s names segment %d twice", desc_path,
                       domain_name, pno);
            return -1;
        }
        seen |= 1u << pno;
        const int own = (desc_read16(e + OLDDOM_FLAGS_OFFSET) & OLDDOM_FLAG_OWN) != 0;
        segs[(*nsegs)++] = (OldDomSeg){ link, pno, !own };
        for (int k = 0; own && k < DESC_SEGMENT_MAX_COMMON_SEGMENTS; k++) {
            const uint8_t* el = e + DESC_SEGMENT_ADDSGELEM_OFFSET + k * DESC_SEGMENT_ADDSGELEM_SIZE;
            uint32_t other = desc_read32(el);
            if (other == 0) break;
            int apno, adno, opno, odno;
            (void)olddom_word_segno(desc_read16(el + OLDDOM_ADD_SEGNO_OFFSET), &apno, &adno);
            if (other + DESC_SEGMENT_ENTRY_SIZE > desc_size || adno != 0) {
                olddom_err(err, err_len, "%s: domain %s: element %d of the entry at 0x%08X is not "
                           "understood", desc_path, domain_name, k, link);
                return -1;
            }
            /* Seen: the number here is the other entry's own. A different one would put the
             * segment at another number, which no DESC shows. */
            if (desc_read16(desc + other + OLDDOM_FLAGS_OFFSET) & OLDDOM_FLAG_NOT_UNDERSTOOD) {
                olddom_err(err, err_len, "%s: domain %s: the segment of another domain at 0x%08X "
                           "has flag 20B in its type word; how SINTRAN loads it is not known",
                           desc_path, domain_name, other);
                return -1;
            }
            int same = olddom_word_segno(desc_read16(desc + other + OLDDOM_SEGNO_OFFSET), &opno, &odno);
            if (!same || opno != apno || (seen & (1u << apno)) || *nsegs >= OLDDOM_MAX_SEGS) {
                olddom_err(err, err_len, "%s: domain %s: the segment of another domain at 0x%08X "
                           "is %d here and %d there, or named twice (not seen)", desc_path,
                           domain_name, other, apno, opno);
                return -1;
            }
            seen |= 1u << apno;
            segs[(*nsegs)++] = (OldDomSeg){ other, apno, 1 };
        }
        link = desc_read32(e + DESC_SEGMENT_SEGLINK_OFFSET);
    }
    return 0;
}

/* Finds and reads one segment file, checking its size against the entry. */
static int olddom_read_segment(const char* desc_path, const char* sname, const char* type,
                               uint64_t want, char* path, size_t pathn, uint8_t** buf,
                               uint32_t* bytes, char* err, size_t err_len) {
    if (!olddom_segment_file(desc_path, sname, type, path, pathn)) {
        olddom_err(err, err_len, "%s: segment file %s:%s not found (looked for %s)",
                   desc_path, sname, type, path);
        return -1;
    }
    if (olddom_read_file(path, buf, bytes) != 0) {
        olddom_err(err, err_len, "cannot read %s", path);
        return -1;
    }
    if ((uint64_t)*bytes != want) {
        olddom_err(err, err_len, "%s is %u bytes but the DESC entry says %llu", path, *bytes,
                   (unsigned long long)want);
        free(*buf);
        *buf = NULL;
        return -1;
    }
    return 0;
}

/* Stages the segments read (pbufs/dbufs, taken over) as a DOM, with the values CONVERT-DOMAIN A03
 * writes; for a DESCRIPTION-FILE entry (ndlib_staged_load_old) and a standard domain's :PSEG and
 * :DSEG pair (ndlib_staged_load_pair). */
static void olddom_stage(Nd500StagedDom* d, uint8_t* pbufs[], uint8_t* dbufs[], const uint32_t psizes[],
                         const uint32_t dsizes[], uint32_t stadr, uint32_t tha, uint32_t enabint,
                         const char* own_sname, const char* own_path, int own_segno,
                         uint32_t own_pbytes, uint32_t own_dbytes, const char* domain_name,
                         const char* desc_path) {
    /* ---- stage it as a DOM (values as CONVERT-DOMAIN A03 writes them) ---- */
    ndlib_staged_close(d);
    uint8_t* raw = d->header.raw;
    raw[OFF_VERSION]  = 97;     /* both converted samples */
    raw[OFF_REVISION] = 3;
    raw[OFF_FLAGS]    = 0xF8;   /* includes ND500_FLAG_IS_DOMAIN_FILE */
    raw[OFF_MACHINE]  = 0;
    olddom_write32(&raw[OFF_STADDR],   stadr);
    olddom_write32(&raw[OFF_RESTADDR], 0xFFFFFFFFu);
    olddom_write32(&raw[OFF_THA],      tha);
    olddom_write32(&raw[0xEC],  enabint >> 23);           /* OTE2 */
    olddom_write32(&raw[0xF0],  enabint << 9);            /* OTE1 */
    olddom_write32(&raw[0xFC],  0x0000001Fu);             /* TEMM2 */
    olddom_write32(&raw[0x100], 0xFFFFFA00u);             /* TEMM1 */

    /* The attribute words are the ones CONVERT-DOMAIN A03 wrote for the one segment of the
     * converted samples. That a segment of another domain gets the same words is inference:
     * no converted domain with such a segment was compared. */
    for (int no = 0; no < ND500_MAX_SEGMENTS; no++) {
        if (pbufs[no] && psizes[no] > 0) {
            uint8_t* part = &raw[OFF_DOM_SEGTAB + no * SEG_DESC_SIZE];
            olddom_write32(&part[SEG_OFF_SZ], psizes[no]);
            olddom_write32(&part[SEG_OFF_ATT], 0x10002000u);
            d->segment_data[no] = pbufs[no];
            d->segment_size[no] = psizes[no];
            d->segment_load_addr[no] = 0;
            pbufs[no] = NULL;
        }
        if (dbufs[no] && dsizes[no] > 0) {
            uint8_t* part = &raw[OFF_DOM_SEGTAB + no * SEG_DESC_SIZE + SEG_PART_SIZE];
            olddom_write32(&part[SEG_OFF_SZ], dsizes[no]);
            olddom_write32(&part[SEG_OFF_ATT], 0xE1002000u);
            d->data_data[no] = dbufs[no];
            d->data_size[no] = dsizes[no];
            d->data_load_addr[no] = 0;
            dbufs[no] = NULL;
        }
        free(pbufs[no]); free(dbufs[no]);
    }
    const char* sname = own_sname;
    const char* ppath = own_path;
    const char* dpath = own_path;
    int pseg_no = own_segno, dseg_no = own_segno;
    uint32_t pbytes = own_pbytes, dbytes = own_dbytes;

    d->is_dom = 1;
    d->file = NULL;
    /* The PSEG path names the domain for the debugger's domain registry
     * (basename without extension), the same way a :DOM path does. */
    snprintf(d->filepath, sizeof d->filepath, "%s",
             ppath[0] ? ppath : dpath);
    d->is_loaded = 1;

    /* The segment's name without its (directory:user) part, and the folder that held its
     * files: the user 421B GetActiveSegment puts in the name it gives. */
    {
        const char* bare = sname;
        if (*sname == '(') {
            const char* close = strchr(sname, ')');
            if (close) bare = close + 1;
        }
        char seg_dir[512];
        olddom_dirname(ppath[0] ? ppath : dpath, seg_dir, sizeof seg_dir);
        const char* slash = olddom_last_sep(seg_dir);
        const char* owner = slash ? slash + 1 : seg_dir;
        size_t bare_len = strlen(bare);
        size_t owner_len = strlen(owner);
        /* A name or folder that does not fit the fields is not a SINTRAN segment or
         * user name: leave the old segment unset (421B then has no name to give)
         * rather than give a cut-off name. */
        if (bare_len < sizeof d->old_segment_name && owner_len < sizeof d->old_segment_owner) {
            memcpy(d->old_segment_name, bare, bare_len + 1);
            memcpy(d->old_segment_owner, owner, owner_len + 1);
            d->old_segment_set = 1;
        } else {
            nd500_log("OLD-FORMAT Load: segment name or folder too long for the 421B name, not set\n");
        }
    }

    nd500_log("OLD-FORMAT Load: %s from %s: PSEG seg %d %u bytes, DSEG seg %d %u bytes, "
              "start 0x%08X THA 0x%08X ENABLEINT 0x%08X",
              domain_name, desc_path, pseg_no, pbytes, dseg_no, dbytes, stadr, tha, enabint);
}

int ndlib_staged_load_old(Nd500StagedDom* d, const char* desc_path, const char* domain_name,
                          char* err, size_t err_len) {
    if (err && err_len) err[0] = '\0';
    if (!desc_path || !domain_name || !*domain_name) return -1;

    uint8_t* desc = NULL;
    uint32_t desc_size = 0;
    if (olddom_read_file(desc_path, &desc, &desc_size) != 0) {
        olddom_err(err, err_len, "cannot read %s", desc_path);
        return -1;
    }

    /* ---- find the domain entry by exact name (case-insensitive) ---- */
    const uint8_t* dent = NULL;
    for (uint32_t idx = 0; idx <= DESC_MAX_DOMAIN_INDEX; idx++) {
        uint32_t pos = DESC_DOMAIN_ENTRY_POSITION(idx);
        if (pos + DESC_DOMAIN_ENTRY_SIZE > desc_size) break;
        const uint8_t* e = desc + pos;
        uint16_t fp = desc_read16(e + DESC_DOMAIN_FLAGPRIOR_OFFSET);
        if (!DESC_DOMAIN_FLAG_DINUSE(fp)) continue;
        char dname[DESC_DOMAIN_DNAME_SIZE + 1];
        olddom_name(e + DESC_DOMAIN_DNAME_OFFSET, DESC_DOMAIN_DNAME_SIZE, dname, sizeof dname);
        if (olddom_strieq(dname, domain_name)) { dent = e; break; }
    }
    if (!dent) { free(desc); return 1; }

    uint32_t seglink = desc_read32(dent + DESC_DOMAIN_SEGLINK_OFFSET);
    uint32_t stadr   = desc_read32(dent + DESC_DOMAIN_STADR_OFFSET);
    uint32_t enabint = desc_read32(dent + DESC_DOMAIN_ENABLEINT_OFFSET);
    uint32_t tha     = desc_read32(dent + DESC_DOMAIN_THA_OFFSET);
    uint32_t pbitmap = desc_read32(dent + DESC_DOMAIN_PBITMAP_OFFSET);
    uint32_t dbitmap = desc_read32(dent + DESC_DOMAIN_DBITMAP_OFFSET);

    if (seglink == 0 || seglink + DESC_SEGMENT_ENTRY_SIZE > desc_size) {
        olddom_err(err, err_len, "%s: domain %s has no segment entry (SEGLINK 0x%08X)",
                   desc_path, domain_name, seglink);
        free(desc);
        return -1;
    }
    if (pbitmap == 0 && dbitmap == 0) {
        olddom_err(err, err_len, "%s: domain %s has empty PSEG/DSEG use bitmaps",
                   desc_path, domain_name);
        free(desc);
        return -1;
    }

    /* ---- the segments the domain uses: its own entries, then the segments of other
     * domains its entries name (olddom_collect) ---- */
    OldDomSeg segs[OLDDOM_MAX_SEGS];
    int nsegs = 0;
    if (olddom_collect(desc, desc_size, seglink, segs, &nsegs, desc_path, domain_name,
                       err, err_len) != 0) {
        free(desc);
        return -1;
    }
    uint32_t pseen = 0, dseen = 0;
    for (int i = 0; i < nsegs; i++) {
        pseen |= 1u << segs[i].segno;
        dseen |= 1u << segs[i].segno;
    }
    /* Every segment of the use bitmaps must be named by an entry. A segment named by an
     * entry may be absent from one bitmap (a program part without a data part, or the
     * other way): only the parts the bitmaps name are loaded. */
    if ((pbitmap & ~pseen) != 0 || (dbitmap & ~dseen) != 0) {
        olddom_err(err, err_len, "%s: domain %s uses segments no entry names "
                   "(PSEG use 0x%08X, DSEG use 0x%08X, named 0x%08X)",
                   desc_path, domain_name, pbitmap, dbitmap, pseen);
        free(desc);
        return -1;
    }

    /* ---- read the segment files, checking them against their entries ---- */
    char own_sname[DESC_SEGMENT_SNAME_SIZE + 1] = "";
    char own_path[1024] = "";
    uint32_t own_pbytes = 0, own_dbytes = 0;
    int own_segno = -1;
    uint8_t* pbufs[ND500_MAX_SEGMENTS] = {0};
    uint8_t* dbufs[ND500_MAX_SEGMENTS] = {0};
    uint32_t psizes[ND500_MAX_SEGMENTS] = {0};
    uint32_t dsizes[ND500_MAX_SEGMENTS] = {0};
    int failed = 0;
    for (int i = 0; i < nsegs && !failed; i++) {
        const uint8_t* sent = desc + segs[i].entry;
        int no = segs[i].segno;
        char sname[DESC_SEGMENT_SNAME_SIZE + 1];
        olddom_name(sent + DESC_SEGMENT_SNAME_OFFSET, DESC_SEGMENT_SNAME_SIZE, sname, sizeof sname);
        uint32_t plb   = desc_read32(sent + DESC_SEGMENT_PLB_OFFSET);
        uint32_t psize = desc_read32(sent + DESC_SEGMENT_PSIZE_OFFSET);
        uint32_t dlb   = desc_read32(sent + DESC_SEGMENT_DLB_OFFSET);
        uint32_t dsize = desc_read32(sent + DESC_SEGMENT_DSIZE_OFFSET);
        char ppath[1024] = "", dpath[1024] = "";
        if (pbitmap & (1u << no)) {
            if (olddom_read_segment(desc_path, sname, "PSEG", DESC_PSEG_FILE_SIZE(plb, psize),
                                    ppath, sizeof ppath, &pbufs[no], &psizes[no], err, err_len) != 0)
                failed = 1;
        }
        if (!failed && (dbitmap & (1u << no))) {
            if (olddom_read_segment(desc_path, sname, "DSEG", DESC_DSEG_FILE_SIZE(dlb, dsize),
                                    dpath, sizeof dpath, &dbufs[no], &dsizes[no], err, err_len) != 0)
                failed = 1;
        }
        if (!failed && !segs[i].other) {
            if (own_segno < 0) {
                own_segno = no;
                snprintf(own_sname, sizeof own_sname, "%s", sname);
                snprintf(own_path, sizeof own_path, "%s", ppath[0] ? ppath : dpath);
            }
            own_pbytes += psizes[no];
            own_dbytes += dsizes[no];
        }
        if (!failed) {
            nd500_log("OLD-FORMAT Load: %s segment %d%s: %s, PSEG %u bytes, DSEG %u bytes",
                      domain_name, no, segs[i].other ? " (of another domain)" : "", sname,
                      psizes[no], dsizes[no]);
        }
    }
    free(desc);
    if (failed) {
        for (int i = 0; i < ND500_MAX_SEGMENTS; i++) { free(pbufs[i]); free(dbufs[i]); }
        return -1;
    }

    olddom_stage(d, pbufs, dbufs, psizes, dsizes, stadr, tha, enabint, own_sname, own_path, own_segno,
                 own_pbytes, own_dbytes, domain_name, desc_path);
    return 0;
}

/* A standard domain of one :PSEG and :DSEG pair (60B 127B: Ada, COBOL, FORTRAN on lane 2). Lane 2
 * (nd-lang nd500-registers-2026-12-23.md sections 16, 19, 23): the segment is bits 31-27 of P (and of
 * THA); the 12B showed P and THA from the record, OTE 0, TEMM1 FFFFFA00, TEMM2 1F. The record gives no
 * size, so each file is taken whole: a DESCRIPTION-FILE entry's size is only a check here
 * (olddom_read_segment). NOT VALIDATED: that SINTRAN maps the whole file for a standard domain. A
 * domain of more segments (the DESC bitmaps show some, WP-500 1 and 3) cannot be told from the record:
 * THA in another segment than P stops by name. */
static const char* olddom_file_part(const char* path) {
    const char* sep = olddom_last_sep(path);
    return sep ? sep + 1 : path;
}

int ndlib_staged_load_pair(Nd500StagedDom* d, const char* name, const char* pseg_path,
                           const char* dseg_path, uint32_t p, uint32_t tha, char* err, size_t err_len) {
    if (err && err_len) err[0] = '\0';
    if (!d || !name || !pseg_path || !dseg_path) return -1;
    const int no = (int)(p >> 27);
    if (no <= 0 || no >= ND500_MAX_SEGMENTS) {
        olddom_err(err, err_len, "%s: start address %08X is in segment %d", name, p, no);
        return -1;
    }
    if ((int)(tha >> 27) != no) {
        olddom_err(err, err_len, "%s: the trap handler %08X is in segment %d, the start address in %d: "
                   "a standard domain of more than one segment is not measured", name, tha,
                   (int)(tha >> 27), no);
        return -1;
    }
    uint8_t* pbufs[ND500_MAX_SEGMENTS] = {0};
    uint8_t* dbufs[ND500_MAX_SEGMENTS] = {0};
    uint32_t psizes[ND500_MAX_SEGMENTS] = {0};
    uint32_t dsizes[ND500_MAX_SEGMENTS] = {0};
    if (olddom_read_file(pseg_path, &pbufs[no], &psizes[no]) != 0) {
        olddom_err(err, err_len, "%s: cannot read %s", name, olddom_file_part(pseg_path));
        return -1;
    }
    if (olddom_read_file(dseg_path, &dbufs[no], &dsizes[no]) != 0) {
        olddom_err(err, err_len, "%s: cannot read %s", name, olddom_file_part(dseg_path));
        free(pbufs[no]);
        return -1;
    }
    olddom_stage(d, pbufs, dbufs, psizes, dsizes, p, tha, 0u, name, pseg_path, no, psizes[no],
                 dsizes[no], name, pseg_path);
    return 0;
}

/* ---- The same for the one default object ------------------------------------------------- */

int ndlib_load_dom_header(const char* path) {
    return ndlib_staged_load_header(&g_default_dom, path);
}
int ndlib_load_dom_segments(void) {
    return ndlib_staged_load_segments(&g_default_dom);
}
void ndlib_close_dom(void) {
    ndlib_staged_close(&g_default_dom);
}
int ndlib_old_domain_segment(char* name, size_t name_len, char* owner, size_t owner_len) {
    return ndlib_staged_old_segment(&g_default_dom, name, name_len, owner, owner_len);
}
const nd500_header_t* ndlib_get_dom_header(void) {
    return ndlib_staged_header(&g_default_dom);
}
FILE* ndlib_get_dom_file(void) {
    return ndlib_staged_file(&g_default_dom);
}
int ndlib_dom_is_loaded(void) {
    return ndlib_staged_is_loaded(&g_default_dom);
}
int ndlib_dom_is_dom_file(void) {
    return ndlib_staged_is_dom_file(&g_default_dom);
}
const char* ndlib_get_dom_filepath(void) {
    return ndlib_staged_filepath(&g_default_dom);
}
int ndlib_dom_get_segment_count(void) {
    return ndlib_staged_segment_count(&g_default_dom);
}
const uint8_t* ndlib_dom_get_segment_data(int index, uint32_t* out_size, uint32_t* out_load_addr) {
    return ndlib_staged_segment_data(&g_default_dom, index, out_size, out_load_addr);
}
const uint8_t* ndlib_dom_get_data_section(int index, uint32_t* out_size, uint32_t* out_load_addr) {
    return ndlib_staged_data_section(&g_default_dom, index, out_size, out_load_addr);
}
int ndlib_dom_linked_segment(int index, char* name, size_t size) {
    return ndlib_staged_linked_segment(&g_default_dom, index, name, size);
}
int ndlib_dom_get_segment_info(int index, uint32_t* prog_size, uint32_t* prog_addr,
                               uint32_t* data_size, uint32_t* data_addr,
                               int* is_linked, int* is_used) {
    return ndlib_staged_segment_info(&g_default_dom, index, prog_size, prog_addr, data_size, data_addr, is_linked, is_used);
}
int ndlib_load_old_domain(const char* desc_path, const char* domain_name,
                          char* err, size_t err_len) {
    return ndlib_staged_load_old(&g_default_dom, desc_path, domain_name, err, err_len);
}
Nd500StagedDom* ndlib_staged_default(void) {
    return &g_default_dom;
}
