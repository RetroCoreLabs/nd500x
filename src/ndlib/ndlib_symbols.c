/*
 * ndlib_symbols.c - symbol table loading and lookup
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "ndlib.h"
#include <stdlib.h>

/* Loader chatter is diagnostic, not user-facing: gate it behind
 * ND500X_LOADDBG so a normal boot shows only real information. */
static int ndlib_loaddbg(void) {
    static int v = -1;
    if (v < 0) { const char* e = getenv("ND500X_LOADDBG"); v = (e && e[0] && e[0] != '0') ? 1 : 0; }
    return v;
}


/* Symbol cache for fast lookup */
typedef struct {
    char* name;
    uint32_t addr;
    uint8_t type;  /* 0x00=UNDF, 0x04=TEXT, 0x06=DATA, 0x08=BSS, +0x01=EXT */
} SymbolEntry;

/* Relocation entry */
typedef struct {
    uint32_t address;      /* Address in text/data segment */
    int symbol_index;      /* Index into symbol table */
    char* symbol_name;     /* Symbol name */
    uint8_t is_undefined;  /* 1 if UNDF|EXT */
} RelocationEntry;

/* Source line mapping (from .map file) */
typedef struct {
    char* source_file;     /* Source filename */
    int line_number;       /* Line number in source */
    uint32_t address;      /* Memory address */
    int is_text;           /* 1 = TEXT (code), 0 = DATA (variable) */
} SourceLineEntry;

/* Source file content cache */
typedef struct {
    char* filename;
    char* content;         /* Full file content */
    char** lines;          /* Array of line pointers */
    int line_count;
} SourceFileCache;

static SymbolEntry* g_symbols = NULL;
static int g_symbol_count = 0;

static RelocationEntry* g_text_relocs = NULL;
static int g_text_reloc_count = 0;

static SourceLineEntry* g_source_lines = NULL;
static int g_source_line_count = 0;

/* The names of a source map (FUNC, LOCAL and GLOBAL lines, the form ndlink -m and the ND-100
 * source map write): routines with the named locals of their frame, and module variables. */
typedef struct {
    char* name;            /* the name, then ':' and the type text (e.g. "A:4 bytes") */
    uint32_t value;        /* GLOBAL: the address; LOCAL: the offset from B */
} MapName;

typedef struct {
    char* name;
    uint32_t address;      /* where the routine starts */
    int first_local;       /* index into g_map_locals */
    int local_count;
} MapFunc;

static MapName* g_map_globals = NULL;
static int g_map_global_count = 0;
static MapName* g_map_locals = NULL;
static int g_map_local_count = 0;
static MapFunc* g_map_funcs = NULL;
static int g_map_func_count = 0;

static void map_names_clear(void) {
    for (int i = 0; i < g_map_global_count; i++) free(g_map_globals[i].name);
    for (int i = 0; i < g_map_local_count; i++) free(g_map_locals[i].name);
    for (int i = 0; i < g_map_func_count; i++) free(g_map_funcs[i].name);
    free(g_map_globals);
    free(g_map_locals);
    free(g_map_funcs);
    g_map_globals = NULL;
    g_map_locals = NULL;
    g_map_funcs = NULL;
    g_map_global_count = g_map_local_count = g_map_func_count = 0;
}

static int map_name_add(MapName** arr, int* count, const char* name, uint32_t value) {
    MapName* grown = (MapName*)realloc(*arr, (size_t)(*count + 1) * sizeof(MapName));
    if (!grown) return -1;
    *arr = grown;
    grown[*count].name = strdup(name);
    grown[*count].value = value;
    (*count)++;
    return 0;
}

/* One FUNC/LOCAL/GLOBAL line of a source map: "KIND:NAME -> VALUE" with the trailing
 * newline gone. Returns 1 when the line was one of them, 0 when not. */
static int map_name_line(char* line) {
    char* arrow = strstr(line, "->");
    if (!arrow) return 0;
    int kind = strncmp(line, "FUNC:", 5) == 0 ? 1 : strncmp(line, "LOCAL:", 6) == 0 ? 2 :
               strncmp(line, "GLOBAL:", 7) == 0 ? 3 : 0;
    if (kind == 0) return 0;
    char* name = strchr(line, ':') + 1;
    char* end = arrow;
    while (end > name && (end[-1] == ' ' || end[-1] == '\t')) end--;
    *end = '\0';
    char* v = arrow + 2;
    while (*v == ' ' || *v == '\t') v++;
    if (kind == 1) {
        MapFunc* grown = (MapFunc*)realloc(g_map_funcs, (size_t)(g_map_func_count + 1) * sizeof(MapFunc));
        if (!grown) return 1;
        g_map_funcs = grown;
        grown[g_map_func_count].name = strdup(name);
        grown[g_map_func_count].address = (uint32_t)strtoul(v, NULL, 0);
        grown[g_map_func_count].first_local = g_map_local_count;
        grown[g_map_func_count].local_count = 0;
        g_map_func_count++;
    } else if (kind == 2) {
        /* a LOCAL line belongs to the FUNC line above it; the offset is decimal, may be < 0 */
        if (g_map_func_count > 0 &&
            map_name_add(&g_map_locals, &g_map_local_count, name, (uint32_t)strtol(v, NULL, 10)) == 0) {
            g_map_funcs[g_map_func_count - 1].local_count++;
        }
    } else {
        (void)map_name_add(&g_map_globals, &g_map_global_count, name, (uint32_t)strtoul(v, NULL, 0));
    }
    return 1;
}

int ndlib_map_global_count(void) { return g_map_global_count; }

const char* ndlib_map_global(int i, uint32_t* out_addr) {
    if (i < 0 || i >= g_map_global_count) return NULL;
    if (out_addr) *out_addr = g_map_globals[i].value;
    return g_map_globals[i].name;
}

int ndlib_map_func_for_pc(uint32_t pc) {
    int best = -1;
    for (int i = 0; i < g_map_func_count; i++) {
        if (g_map_funcs[i].address <= pc &&
            (best < 0 || g_map_funcs[i].address > g_map_funcs[best].address)) {
            best = i;
        }
    }
    return best;
}

const char* ndlib_map_func(int f, uint32_t* out_addr, int* out_local_count) {
    if (f < 0 || f >= g_map_func_count) return NULL;
    if (out_addr) *out_addr = g_map_funcs[f].address;
    if (out_local_count) *out_local_count = g_map_funcs[f].local_count;
    return g_map_funcs[f].name;
}

const char* ndlib_map_local(int f, int i, int32_t* out_offset) {
    if (f < 0 || f >= g_map_func_count || i < 0 || i >= g_map_funcs[f].local_count) return NULL;
    const MapName* n = &g_map_locals[g_map_funcs[f].first_local + i];
    if (out_offset) *out_offset = (int32_t)n->value;
    return n->name;
}

int ndlib_map_is_line_start(uint32_t addr, const char** out_file, int* out_line) {
    int lo = 0, hi = g_source_line_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (g_source_lines[mid].address < addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= g_source_line_count || g_source_lines[lo].address != addr) return 0;
    if (out_file) *out_file = g_source_lines[lo].source_file;
    if (out_line) *out_line = g_source_lines[lo].line_number;
    return 1;
}

int ndlib_map_line_count(void) { return g_source_line_count; }

#define MAX_SOURCE_FILES 32
static SourceFileCache g_source_files[MAX_SOURCE_FILES];
static int g_source_file_count = 0;

/* ND-500 a.out structures (same as ndlib_aout.c) */
struct nd500_exec {
    unsigned int a_magic, a_text, a_data, a_bss, a_syms, a_entry, a_trsize, a_drsize;
};
/* On-disk symbol table format - 12 bytes */
struct nd500_nlist {
    int32_t n_strx;         /* String table index (4 bytes) */
    unsigned char n_type;   /* Type flag (1 byte) */
    unsigned char n_other;  /* Unused (1 byte) */
    int16_t n_desc;         /* Description (2 bytes) */
    uint32_t n_value;       /* Value/address (4 bytes) */
} __attribute__((packed));

#define OMAGIC 0407
#define NMAGIC 0410
#define ZMAGIC 0413
#define IMAGIC 0411

static int bad_magic(unsigned int m) {
    return !(m == OMAGIC || m == NMAGIC || m == ZMAGIC || m == IMAGIC);
}

/* File offset of the text segment (pcc-nd500 src/include/nd500/a.out.h,
 * N_TXTOFF): ZMAGIC starts text on the first 2048-byte page, the other
 * magics right after the 32-byte header. The symbol table follows text,
 * data and relocations. */
static unsigned int sym_text_off(unsigned int magic, unsigned int hdr_size) {
    return magic == ZMAGIC ? 2048u : hdr_size;
}

/*
 * ND-500 a.out metadata (header, symbol table, relocations) is stored
 * big-endian on disk. This emulator runs on a little-endian host, so the
 * multi-byte fields must be decoded big-endian rather than read raw.
 */
static uint16_t sym_be16(const unsigned char *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static uint32_t sym_be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}
/* Read the fixed 32-byte exec header big-endian. All eight fields are 32-bit
 * big-endian at offsets 0,4,8,12,16,20,24,28 (the magic is a 32-bit field at
 * offset 0, matching the kernel's int Ux_mag in h/user.h). */
static uint32_t sym_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t sym_le16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
/* out_le (may be NULL) reports the detected byte order so the symbol/string
 * decode below uses the SAME order as the header (the records are in the same
 * endianness as the exec header, not always big-endian). */
static int sym_read_exec_be(FILE *f, struct nd500_exec *h, int *out_le) {
    unsigned char b[32];
    if (fread(b, 1, sizeof(b), f) != sizeof(b))
        return -1;
    /* Big-endian is the current on-disk format. Legacy pre-flip images (an
     * older LE-built vmunix, magic bytes 09 01 00 00) are little-endian;
     * auto-detect so both load. Mirrors read_exec_be in ndlib_aout.c. */
    uint32_t (*rd)(const unsigned char *) = sym_be32;
    int is_le = 0;
    if (bad_magic(sym_be32(b + 0)) && !bad_magic(sym_le32(b + 0))) {
        rd = sym_le32; is_le = 1;
    }
    if (out_le) *out_le = is_le;
    h->a_magic  = rd(b + 0);
    h->a_text   = rd(b + 4);
    h->a_data   = rd(b + 8);
    h->a_bss    = rd(b + 12);
    h->a_syms   = rd(b + 16);
    h->a_entry  = rd(b + 20);
    h->a_trsize = rd(b + 24);
    h->a_drsize = rd(b + 28);
    return 0;
}

/* The lines of one source file, each its own copy. */
static void source_lines_free(char** lines, int count) {
    if (!lines) return;
    for (int i = 0; i < count; i++) free(lines[i]);
    free(lines);
}

void ndlib_symbols_clear(void) {
    if (g_symbols) {
        for (int i = 0; i < g_symbol_count; i++) {
            free(g_symbols[i].name);
        }
        free(g_symbols);
        g_symbols = NULL;
    }
    g_symbol_count = 0;

    /* Clear relocations */
    if (g_text_relocs) {
        for (int i = 0; i < g_text_reloc_count; i++) {
            free(g_text_relocs[i].symbol_name);
        }
        free(g_text_relocs);
        g_text_relocs = NULL;
    }
    g_text_reloc_count = 0;

    /* Clear source line mappings */
    if (g_source_lines) {
        for (int i = 0; i < g_source_line_count; i++) {
            free(g_source_lines[i].source_file);
        }
        free(g_source_lines);
        g_source_lines = NULL;
    }
    g_source_line_count = 0;
    map_names_clear();

    /* Clear source file cache */
    for (int i = 0; i < g_source_file_count; i++) {
        free(g_source_files[i].filename);
        free(g_source_files[i].content);
        source_lines_free(g_source_files[i].lines, g_source_files[i].line_count);
    }
    g_source_file_count = 0;
}

int ndlib_symbols_load(const char* aout_path) {
    if (!aout_path) return -1;

    /* Clear existing symbols */
    ndlib_symbols_clear();

    FILE* f = fopen(aout_path, "rb");
    if (!f) return -1;

    struct nd500_exec hdr;
    int is_le = 0;
    if (sym_read_exec_be(f, &hdr, &is_le) != 0 || bad_magic(hdr.a_magic)) {
        fclose(f);
        return -1;
    }
    /* Symbol/string records share the header's byte order. */
    uint32_t (*rd32)(const unsigned char *) = is_le ? sym_le32 : sym_be32;
    uint16_t (*rd16)(const unsigned char *) = is_le ? sym_le16 : sym_be16;

    if (hdr.a_syms == 0) {
        fclose(f);
        return 0;  /* No symbols, but not an error */
    }

    /* Calculate offsets */
    unsigned int sym_off = sym_text_off(hdr.a_magic, (unsigned int)sizeof(hdr)) + hdr.a_text + hdr.a_data + hdr.a_trsize + hdr.a_drsize;
    unsigned int str_off = sym_off + hdr.a_syms;
    int nsyms = hdr.a_syms / sizeof(struct nd500_nlist);

    /* Read symbols */
    struct nd500_nlist* symbols = malloc(hdr.a_syms);
    if (!symbols) { fclose(f); return -1; }
    fseek(f, sym_off, SEEK_SET);
    if (fread(symbols, 1, hdr.a_syms, f) != hdr.a_syms) {
        free(symbols); fclose(f); return -1;
    }

    /* Symbol records are stored big-endian; decode the multi-byte fields.
     * n_type and n_other are single bytes and need no swapping. */
    for (int i = 0; i < nsyms; i++) {
        unsigned char *sb = (unsigned char *)&symbols[i];
        symbols[i].n_strx  = (int32_t)rd32(sb + 0);
        symbols[i].n_desc  = (int16_t)rd16(sb + 6);
        symbols[i].n_value = rd32(sb + 8);
    }


    /* Read string table size prefix (stored big-endian, target order) */
    unsigned int strsize = 0;
    unsigned char strszbuf[4];
    fseek(f, str_off, SEEK_SET);
    if (fread(strszbuf, 1, 4, f) != 4) {
        free(symbols); fclose(f); return -1;
    }
    strsize = rd32(strszbuf);
    char* strings = malloc(strsize);
    if (!strings) { free(symbols); fclose(f); return -1; }
    fseek(f, str_off, SEEK_SET);
    if (fread(strings, 1, strsize, f) != strsize) {
        free(symbols); free(strings); fclose(f); return -1;
    }
    fclose(f);

    /* Build symbol cache */
    g_symbols = calloc(nsyms, sizeof(SymbolEntry));
    if (!g_symbols) {
        free(symbols); free(strings); return -1;
    }

    int idx = 0;
    for (int i = 0; i < nsyms; i++) {
        /* n_strx is signed in the a.out record: 0 or negative has no name, and an index
         * at or past the string table end is not a name either. */
        if (symbols[i].n_strx <= 0 || (uint32_t)symbols[i].n_strx >= strsize) continue;

        const char* name = strings + symbols[i].n_strx;
        if (i < 3) {  /* Debug first 3 symbols */
            if (ndlib_loaddbg()) fprintf(stderr, "[DEBUG] Symbol %d: n_strx=%d n_type=0x%02x n_value=0x%08x name='%s'\n",
                    i, symbols[i].n_strx, symbols[i].n_type, symbols[i].n_value, name);
        }
        g_symbols[idx].name = strdup(name);
        g_symbols[idx].addr = symbols[i].n_value;
        g_symbols[idx].type = symbols[i].n_type;
        idx++;
    }
    g_symbol_count = idx;

    /* === Read relocation table === */
    if (hdr.a_trsize > 0) {
        /* ND-500 relocation_info structure (8 bytes) */
        struct nd500_reloc {
            uint32_t r_address;
            uint32_t r_symbolnum : 24;
            uint32_t r_pcrel : 1;
            uint32_t r_length : 2;
            uint32_t r_extern : 1;
            uint32_t r_pad : 4;
        } __attribute__((packed));

        int nrelocs = hdr.a_trsize / 8;  /* 8 bytes per relocation */
        struct nd500_reloc* reloc_table = malloc(hdr.a_trsize);
        if (reloc_table) {
            unsigned int reloc_off = sym_text_off(hdr.a_magic, (unsigned int)sizeof(hdr)) + hdr.a_text + hdr.a_data;
            FILE* f2 = fopen(aout_path, "rb");
            if (f2) {
                fseek(f2, reloc_off, SEEK_SET);
                if (fread(reloc_table, 1, hdr.a_trsize, f2) == hdr.a_trsize) {
                    /* Relocations are stored big-endian: r_address (32) then a
                     * big-endian MSB-first bitfield word (symbolnum in bits
                     * 31..8, pcrel bit 7, length bits 6..5, extern bit 4). */
                    for (int i = 0; i < nrelocs; i++) {
                        unsigned char *rb = (unsigned char *)&reloc_table[i];
                        uint32_t w = sym_be32(rb + 4);
                        reloc_table[i].r_address   = sym_be32(rb + 0);
                        reloc_table[i].r_symbolnum = (w >> 8) & 0xFFFFFF;
                        reloc_table[i].r_pcrel     = (w >> 7) & 0x1;
                        reloc_table[i].r_length    = (w >> 5) & 0x3;
                        reloc_table[i].r_extern    = (w >> 4) & 0x1;
                        reloc_table[i].r_pad       = w & 0xF;
                    }
                    /* Build relocation array */
                    g_text_relocs = calloc(nrelocs, sizeof(RelocationEntry));
                    if (g_text_relocs) {
                        g_text_reloc_count = 0;
                        for (int i = 0; i < nrelocs; i++) {
                            g_text_relocs[g_text_reloc_count].address = reloc_table[i].r_address;
                            g_text_relocs[g_text_reloc_count].symbol_index = reloc_table[i].r_symbolnum;
                            g_text_relocs[g_text_reloc_count].symbol_name = NULL;
                            g_text_relocs[g_text_reloc_count].is_undefined = 0;

                            /* Find symbol name if external */
                            if (reloc_table[i].r_extern && reloc_table[i].r_symbolnum < (uint32_t)g_symbol_count) {
                                g_text_relocs[g_text_reloc_count].symbol_name = strdup(g_symbols[reloc_table[i].r_symbolnum].name);
                                /* Check if it's undefined */
                                if ((g_symbols[reloc_table[i].r_symbolnum].type & 0x0E) == 0x00) {
                                    g_text_relocs[g_text_reloc_count].is_undefined = 1;
                                }
                            }
                            g_text_reloc_count++;
                        }
                    }
                }
                fclose(f2);
            }
            free(reloc_table);
        }
    }

    free(symbols);
    free(strings);
    return 0;
}

const char* ndlib_symbols_name_for_addr(uint32_t addr) {
    for (int i = 0; i < g_symbol_count; i++) {
        if (g_symbols[i].addr == addr && (g_symbols[i].type & 0x0E) != 0x00) {
            return g_symbols[i].name;
        }
    }
    return NULL;
}

const char* ndlib_symbols_unresolved_for_addr(uint32_t addr) {
    /* Return unresolved symbol name if address matches an UNDF|EXT symbol */
    for (int i = 0; i < g_symbol_count; i++) {
        if (g_symbols[i].addr == addr &&
            (g_symbols[i].type & 0x0E) == 0x00 &&  /* UNDF */
            (g_symbols[i].type & 0x01)) {           /* EXT */
            return g_symbols[i].name;
        }
    }
    return NULL;
}

void ndlib_symbols_list_all(void) {
    const char* path = ndlib_aout_get_loaded_path();
    if (path) {
        ndlib_aout_dump_symbols(path);
    } else {
        printf("No file loaded\n");
    }
}

void ndlib_symbols_list_unresolved(void) {
    int count = 0;
    for (int i = 0; i < g_symbol_count; i++) {
        if ((g_symbols[i].type & 0x0E) == 0x00 && (g_symbols[i].type & 0x01)) {
            count++;
        }
    }

    if (count == 0) return;

    printf("; Unresolved Externals: %d\n", count);
    for (int i = 0; i < g_symbol_count; i++) {
        if ((g_symbols[i].type & 0x0E) == 0x00 && (g_symbols[i].type & 0x01)) {
            printf(";   - %s\n", g_symbols[i].name);
        }
    }
}

/* Get symbols count and data for iteration */
int ndlib_symbols_get_count(void) {
    return g_symbol_count;
}

const char* ndlib_symbols_get_name(int index) {
    if (index < 0 || index >= g_symbol_count) return NULL;
    return g_symbols[index].name;
}

uint32_t ndlib_symbols_get_addr(int index) {
    if (index < 0 || index >= g_symbol_count) return 0;
    return g_symbols[index].addr;
}

uint8_t ndlib_symbols_get_type(int index) {
    if (index < 0 || index >= g_symbol_count) return 0;
    return g_symbols[index].type;
}

/* Find relocation at or within address range */
const char* ndlib_symbols_reloc_for_range(uint32_t start_addr, uint32_t end_addr, uint8_t* out_is_undefined) {
    for (int i = 0; i < g_text_reloc_count; i++) {
        if (g_text_relocs[i].address >= start_addr && g_text_relocs[i].address < end_addr) {
            if (out_is_undefined) {
                *out_is_undefined = g_text_relocs[i].is_undefined;
            }
            return g_text_relocs[i].symbol_name;
        }
    }
    return NULL;
}

/* Lookup symbol by name - returns 0 on success, -1 if not found */
int ndlib_symbols_lookup(const char* name, uint32_t* out_addr, uint8_t* out_type) {
    if (!name) return -1;

    for (int i = 0; i < g_symbol_count; i++) {
        if (strcmp(g_symbols[i].name, name) == 0) {
            if (out_addr) *out_addr = g_symbols[i].addr;
            if (out_type) *out_type = g_symbols[i].type;
            return 0;
        }
    }
    return -1;  /* Symbol not found */
}

/* Get absolute address for symbol (segment base + offset) */
int ndlib_symbols_absolute_addr(const char* name, uint32_t* out_addr) {
    uint32_t offset;
    uint8_t type;

    if (ndlib_symbols_lookup(name, &offset, &type) != 0) {
        return -1;  /* Symbol not found */
    }

    /* Get segment bases from loader */
    uint32_t text_base, text_size, data_base, data_size, bss_base, bss_size;
    ndlib_aout_get_segment_info(&text_base, &text_size, &data_base, &data_size, &bss_base, &bss_size);

    /* Calculate absolute address based on segment type */
    uint8_t seg_type = type & 0x0E;
    uint32_t absolute;

    switch (seg_type) {
        case 0x04:  /* TEXT */
            absolute = text_base + offset;
            break;
        case 0x06:  /* DATA */
            absolute = data_base + offset;
            break;
        case 0x08:  /* BSS */
            absolute = bss_base + offset;
            break;
        default:
            return -1;  /* Invalid segment type */
    }

    if (out_addr) *out_addr = absolute;
    return 0;
}

/* List symbols filtered by segment type */
void ndlib_symbols_list_by_type(uint8_t seg_type) {
    int count = 0;

    /* Count matching symbols */
    for (int i = 0; i < g_symbol_count; i++) {
        uint8_t type = g_symbols[i].type & 0x0E;
        if (seg_type == 0xFF || type == seg_type) {  /* 0xFF = all */
            count++;
        }
    }

    if (count == 0) {
        printf("No symbols found\n");
        return;
    }

    /* Print header */
    const char* seg_name = "ALL";
    if (seg_type == 0x04) seg_name = "TEXT";
    else if (seg_type == 0x06) seg_name = "DATA";
    else if (seg_type == 0x08) seg_name = "BSS";

    printf("=== %s SYMBOLS (%d) ===\n", seg_name, count);
    printf("%-4s %-30s %-12s %-10s\n", "Idx", "Name", "Type", "Address");
    printf("%-4s %-30s %-12s %-10s\n", "---", "----", "----", "-------");

    /* Print symbols */
    int idx = 0;
    for (int i = 0; i < g_symbol_count; i++) {
        uint8_t type = g_symbols[i].type & 0x0E;
        if (seg_type == 0xFF || type == seg_type) {
            /* Format type with EXT flag */
            char type_buf[32];
            const char* base_str = "???";
            switch (type) {
                case 0x00: base_str = "UNDF"; break;
                case 0x02: base_str = "ABS"; break;
                case 0x04: base_str = "TEXT"; break;
                case 0x06: base_str = "DATA"; break;
                case 0x08: base_str = "BSS"; break;
            }
            if (g_symbols[i].type & 0x01) {
                snprintf(type_buf, sizeof(type_buf), "%s|EXT", base_str);
            } else {
                snprintf(type_buf, sizeof(type_buf), "%s", base_str);
            }

            printf("%-4d %-30s %-12s 0x%08X\n", idx++, g_symbols[i].name, type_buf, g_symbols[i].addr);
        }
    }
    printf("\n");
}

/* ======================================================= */
/* SOURCE LINE MAPPING (.map file support) */
/* ======================================================= */

/* Comparison function for sorting source lines by address */
static int compare_source_lines(const void* a, const void* b) {
    const SourceLineEntry* sa = (const SourceLineEntry*)a;
    const SourceLineEntry* sb = (const SourceLineEntry*)b;
    if (sa->address < sb->address) return -1;
    if (sa->address > sb->address) return 1;
    return 0;
}

/* Parse address from map file - hex if 0x prefix, otherwise octal */
static uint32_t parse_map_address(const char* str) {
    if (!str) return 0;

    /* Skip whitespace */
    while (*str == ' ' || *str == '\t') str++;

    /* Hex format: 0x... or 0X... */
    if (str[0] == '0' && (str[1] == 'x' || str[1] == 'X')) {
        return (uint32_t)strtoul(str, NULL, 16);
    }

    /* Default: octal (ND-500 convention) */
    return (uint32_t)strtoul(str, NULL, 8);
}

/* Load .map file: format "filename:line -> address" */
void ndlib_map_clear(void) {
    if (g_source_lines) {
        for (int i = 0; i < g_source_line_count; i++) free(g_source_lines[i].source_file);
        free(g_source_lines);
        g_source_lines = NULL;
    }
    g_source_line_count = 0;
    map_names_clear();
}

int ndlib_map_load(const char* map_path) {
    if (!map_path) return -1;

    FILE* f = fopen(map_path, "r");
    if (!f) return -1;

    /* A second map replaces the first (the DAP attach loads one; before, a second load
     * dropped the old table without freeing it). */
    ndlib_map_clear();

    /* First pass: count lines */
    char line[1024];
    int count = 0;
    while (fgets(line, sizeof(line), f)) {
        /* Skip comment lines starting with ; */
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ';' || *p == '\n' || *p == '\0') continue;

        /* FUNC:, LOCAL: and GLOBAL: lines are names, not line entries (map_name_line) */
        if (strncmp(p, "FUNC:", 5) == 0 || strncmp(p, "LOCAL:", 6) == 0 ||
            strncmp(p, "GLOBAL:", 7) == 0) {
            continue;
        }
        /* Check for valid format: filename:line -> address */
        if (strchr(line, ':') && strstr(line, "->")) {
            count++;
        }
    }

    if (count == 0) {
        /* no line entries; the names are still read */
        char buf[1024];
        rewind(f);
        while (fgets(buf, sizeof buf, f)) {
            char* nl = strpbrk(buf, "\r\n");
            if (nl) *nl = '\0';
            (void)map_name_line(buf);
        }
        fclose(f);
        return 0;  /* Empty map file, not an error */
    }

    /* Allocate storage */
    g_source_lines = calloc(count, sizeof(SourceLineEntry));
    if (!g_source_lines) {
        fclose(f);
        return -1;
    }

    /* Second pass: parse lines */
    rewind(f);
    int idx = 0;
    /* to the end of the file: the names (map_name_line) may stand behind the last line entry */
    while (fgets(line, sizeof(line), f)) {
        /* Skip comment lines starting with ; */
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ';' || *p == '\n' || *p == '\0') continue;
        {
            char* nl = strpbrk(p, "\r\n");
            char keep[1024];
            snprintf(keep, sizeof keep, "%s", p);
            if (nl) keep[nl - p] = '\0';
            if (map_name_line(keep)) continue;
        }

        /* Parse format: "filename:line -> address" */
        char* colon = strchr(line, ':');
        if (!colon) continue;

        char* arrow = strstr(line, "->");
        if (!arrow) continue;

        /* Extract filename */
        *colon = '\0';
        char* filename = line;
        /* Trim leading whitespace */
        while (*filename == ' ' || *filename == '\t') filename++;

        /* Strip path - keep only basename */
        char* basename = filename;
        char* last_slash = strrchr(filename, '/');
        char* last_backslash = strrchr(filename, '\\');
        /* Use whichever path separator is found last */
        if (last_slash && last_backslash) {
            basename = (last_slash > last_backslash) ? last_slash + 1 : last_backslash + 1;
        } else if (last_slash) {
            basename = last_slash + 1;
        } else if (last_backslash) {
            basename = last_backslash + 1;
        }

        /* Extract line number */
        char* line_str = colon + 1;
        int line_num = atoi(line_str);

        /* Extract address */
        char* addr_str = arrow + 2;
        uint32_t addr = parse_map_address(addr_str);

        /* Check for segment marker in comment: "# TEXT" or "# DATA" */
        int is_text = 1;  /* Default to TEXT if no marker */
        char* comment = strchr(addr_str, '#');
        if (comment) {
            /* Skip whitespace after # */
            comment++;
            while (*comment == ' ' || *comment == '\t') comment++;

            /* Check for DATA marker */
            if (strncmp(comment, "DATA", 4) == 0) {
                is_text = 0;
            }
            /* TEXT is already the default, but check explicitly for clarity */
            else if (strncmp(comment, "TEXT", 4) == 0) {
                is_text = 1;
            }
        }

        /* Only store TEXT entries (skip DATA) */
        if (is_text && idx < count) {
            g_source_lines[idx].source_file = strdup(basename);
            g_source_lines[idx].line_number = line_num;
            g_source_lines[idx].address = addr;
            g_source_lines[idx].is_text = is_text;
            idx++;
        }
    }

    g_source_line_count = idx;
    fclose(f);

    /* Sort by address for fast lookups */
    qsort(g_source_lines, g_source_line_count, sizeof(SourceLineEntry), compare_source_lines);

    return 0;
}

/* Get line number for address */
int ndlib_symbols_line_for_addr(uint32_t addr) {
    for (int i = 0; i < g_source_line_count; i++) {
        if (g_source_lines[i].address == addr) {
            return g_source_lines[i].line_number;
        }
    }
    return -1;
}

/* Get source filename for address */
const char* ndlib_symbols_file_for_addr(uint32_t addr) {
    for (int i = 0; i < g_source_line_count; i++) {
        if (g_source_lines[i].address == addr) {
            return g_source_lines[i].source_file;
        }
    }
    return NULL;
}

/* Get C source mapping for address (returns 1 if found, 0 if not) */
int ndlib_symbols_get_c_mapping(uint32_t addr, const char** out_file, int* out_line) {
    /* Search backwards to find the LAST .c entry for this address
     * (multiple entries can exist for same address; last is most specific) */
    for (int i = g_source_line_count - 1; i >= 0; i--) {
        if (g_source_lines[i].address == addr) {
            const char* ext = strrchr(g_source_lines[i].source_file, '.');
            if (ext && strcmp(ext, ".c") == 0) {
                if (out_file) *out_file = g_source_lines[i].source_file;
                if (out_line) *out_line = g_source_lines[i].line_number;
                return 1;
            }
        }
    }
    return 0;
}

/* Start address of the TEXT symbol at or below addr: the highest TEXT
 * symbol address that is <= addr. Returns 1 when one exists, 0 when not
 * (no symbols loaded, or addr is below every TEXT symbol). */
static int text_symbol_start_at_or_below(uint32_t addr, uint32_t* out_start) {
    int found = 0;
    uint32_t best = 0;
    for (int i = 0; i < g_symbol_count; i++) {
        if ((g_symbols[i].type & 0x0E) != 0x04) continue;   /* TEXT only */
        uint32_t a = g_symbols[i].addr;
        if (a <= addr && (!found || a > best)) {
            best = a;
            found = 1;
        }
    }
    if (found) *out_start = best;
    return found;
}

static int is_assembly_file(const char* file) {
    const char* ext = strrchr(file, '.');
    return ext && strcmp(ext, ".s") == 0;
}

/* Source line whose address range holds pc (returns 1 if found, 0 if not).
 *
 * Takes any source file (C, PLANC .PLNC, assembly, ...). A line's range runs
 * from its own address up to the next line entry's address, so the answer is
 * the last line entry at or below pc. When several entries share that address
 * a high-level (non-.s) line is preferred over an assembly line.
 *
 * Function bound: when symbols are loaded, the entry must not lie below the
 * TEXT symbol that holds pc - an entry from an earlier function is not the
 * line of this pc. Without symbols there is no function bound, and a pc past
 * the last line entry reports that last line. */
int ndlib_symbols_source_for_pc(uint32_t pc, const char** out_file, int* out_line) {
    /* g_source_lines is sorted by address (ndlib_map_load). Binary search
     * for the first entry with address > pc. */
    int lo = 0;
    int hi = g_source_line_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (g_source_lines[mid].address <= pc) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) return 0;   /* pc is below every line entry */

    uint32_t line_addr = g_source_lines[lo - 1].address;

    uint32_t func_start = 0;
    if (text_symbol_start_at_or_below(pc, &func_start) && line_addr < func_start) {
        return 0;   /* nearest line belongs to an earlier function */
    }

    /* Among entries at line_addr, prefer the last non-assembly one */
    int pick = lo - 1;
    for (int i = lo - 1; i >= 0 && g_source_lines[i].address == line_addr; i--) {
        if (!is_assembly_file(g_source_lines[i].source_file)) {
            pick = i;
            break;
        }
    }
    if (out_file) *out_file = g_source_lines[pick].source_file;
    if (out_line) *out_line = g_source_lines[pick].line_number;
    return 1;
}

/* Get assembly source mapping for address (returns 1 if found, 0 if not) */
int ndlib_symbols_get_s_mapping(uint32_t addr, const char** out_file, int* out_line) {
    /* Search backwards to find the LAST .s entry for this address
     * (multiple entries can exist for same address; last is most specific) */
    for (int i = g_source_line_count - 1; i >= 0; i--) {
        if (g_source_lines[i].address == addr) {
            const char* ext = strrchr(g_source_lines[i].source_file, '.');
            if (ext && strcmp(ext, ".s") == 0) {
                if (out_file) *out_file = g_source_lines[i].source_file;
                if (out_line) *out_line = g_source_lines[i].line_number;
                return 1;
            }
        }
    }
    return 0;
}

/* Get address for source file:line (for breakpoints) */
int ndlib_symbols_addr_for_line(const char* file, int line, uint32_t* out_addr) {
    if (!file || !out_addr) return -1;

    for (int i = 0; i < g_source_line_count; i++) {
        if (g_source_lines[i].line_number == line &&
            strcmp(g_source_lines[i].source_file, file) == 0) {
            *out_addr = g_source_lines[i].address;
            return 0;
        }
    }
    return -1;  /* Not found */
}

/* Get all addresses for source file:line (for checking breakpoints across multiple mappings) */
int ndlib_symbols_get_addrs_for_line(const char* file, int line, uint32_t* out_addrs, int max_addrs) {
    if (!file || !out_addrs || max_addrs <= 0) return 0;

    int count = 0;
    for (int i = 0; i < g_source_line_count && count < max_addrs; i++) {
        if (g_source_lines[i].line_number == line &&
            strcmp(g_source_lines[i].source_file, file) == 0) {
            out_addrs[count++] = g_source_lines[i].address;
        }
    }
    return count;
}

/* Get first non-zero instruction address (for initial PC in object files) */
uint32_t ndlib_symbols_first_instruction_addr(void) {
    /* Source lines are sorted by address after map load */
    for (int i = 0; i < g_source_line_count; i++) {
        if (g_source_lines[i].address > 0) {
            return g_source_lines[i].address;
        }
    }
    return 0;  /* No instructions found, default to 0 */
}

/* ======================================================= */
/* SOURCE FILE CONTENT CACHE */
/* ======================================================= */

/* Store source file content in memory */
int ndlib_source_store(const char* filename, const char* content) {
    if (!filename || !content) return -1;
    if (g_source_file_count >= MAX_SOURCE_FILES) return -1;

    /* Check if already loaded */
    for (int i = 0; i < g_source_file_count; i++) {
        if (strcmp(g_source_files[i].filename, filename) == 0) {
            /* Replace existing */
            free(g_source_files[i].content);
            source_lines_free(g_source_files[i].lines, g_source_files[i].line_count);
            g_source_files[i].content = strdup(content);

            /* Split into lines */
            int line_count = 1;
            for (const char* p = content; *p; p++) {
                if (*p == '\n') line_count++;
            }

            g_source_files[i].lines = calloc(line_count + 1, sizeof(char*));
            g_source_files[i].line_count = line_count;

            char* copy = strdup(content);
            char* line = copy;
            int idx = 0;
            for (char* p = copy; *p; p++) {
                if (*p == '\n') {
                    *p = '\0';
                    g_source_files[i].lines[idx++] = strdup(line);
                    line = p + 1;
                }
            }
            /* Last line */
            if (*line) {
                g_source_files[i].lines[idx] = strdup(line);
            }
            free(copy);

            return 0;
        }
    }

    /* Add new */
    int idx = g_source_file_count++;
    g_source_files[idx].filename = strdup(filename);
    g_source_files[idx].content = strdup(content);

    /* Split into lines */
    int line_count = 1;
    for (const char* p = content; *p; p++) {
        if (*p == '\n') line_count++;
    }

    g_source_files[idx].lines = calloc(line_count + 1, sizeof(char*));
    g_source_files[idx].line_count = line_count;

    char* copy = strdup(content);
    char* line = copy;
    int i = 0;
    for (char* p = copy; *p; p++) {
        if (*p == '\n') {
            *p = '\0';
            g_source_files[idx].lines[i++] = strdup(line);
            line = p + 1;
        }
    }
    /* Last line */
    if (*line) {
        g_source_files[idx].lines[i] = strdup(line);
    }
    free(copy);

    return 0;
}

/* Get specific line from cached source file */
const char* ndlib_source_get_line(const char* filename, int line) {
    if (!filename || line < 1) return NULL;

    for (int i = 0; i < g_source_file_count; i++) {
        if (strcmp(g_source_files[i].filename, filename) == 0) {
            if (line <= g_source_files[i].line_count) {
                return g_source_files[i].lines[line - 1];
            }
            return NULL;
        }
    }
    return NULL;
}

/* Get full source file content */
const char* ndlib_source_get_content(const char* filename) {
    if (!filename) return NULL;

    for (int i = 0; i < g_source_file_count; i++) {
        if (strcmp(g_source_files[i].filename, filename) == 0) {
            return g_source_files[i].content;
        }
    }
    return NULL;
}

/* Get line count for a source file */
int ndlib_source_count_lines(const char* filename) {
    if (!filename) return 0;

    for (int i = 0; i < g_source_file_count; i++) {
        if (strcmp(g_source_files[i].filename, filename) == 0) {
            return g_source_files[i].line_count;
        }
    }
    return 0;
}


