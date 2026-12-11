/*
 * nd500_segment_alloc.c - segment allocation for MON calls (PST entries, page tables, PCB capabilities)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include <stdlib.h>
/*
 * ND-500 Segment Allocation for MON Calls
 *
 * Implements segment allocation callback for MON library handlers.
 * Used by MON 422B GetScratchSegment to allocate physical memory,
 * create page tables, set up PST entries, and configure PCB capabilities.
 *
 * Reference: ndlib/ndlib_dom_loader.c for allocation pattern
 */

#include "nd500_mmu.h"
#include "nd500_page_bits.h"
#include "nd500_phys_alloc.h"
#include "cpu_protos.h"
#include "../machine/machine_protos.h"
#include <stdio.h>
#include <string.h>
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/* SINTRAN error codes */
#define ERR_SUCCESS               0
#define ERR_SEGMENT_IN_USE        124  /* 174 octal, 422B on a used segment (lane 2, G42D) */
#define ERR_NO_PHYS_MEM           247  /* 367 octal */
#define ERR_NO_PST_INDEX          248  /* 370 octal */
#define ERR_ILLEGAL_SEGMENT       249  /* 371 octal */
#define ERR_ILLEGAL_ADDRESS       250  /* 372 octal */

/* -------------------------------------------------------------------------
 * Demand-grown segments (MON 412B FSCNT / 422B GSWSP)
 *
 * The ND-500 Reference Manual (ND-05.009.4, line 1237) describes a physical
 * segment as "any size from 2**11 to 2**27 bytes in units of 2k bytes (1 page)"
 * whose "pages can be moved (swapped) between main memory and secondary storage
 * as the need arises" - i.e. real hardware demand-pages a segment rather than
 * committing its whole extent at connect time.
 *
 * We previously sized a segment to the backing file's CURRENT length and mapped
 * every page up front in PS_ASI mode. That is wrong twice over for MON 412B
 * AccessType 1 ("uninitialized empty file", per 412B_FileAsSegment.yaml): the
 * file is empty BY DEFINITION, so its length says nothing about how much the
 * caller will address, and PS_ASI caps a segment at 512 pages (1 MB) because L1
 * must be 0. The ND linker connects its output domain that way and then writes
 * ~4.2 MB into it, faulting at the first address past the mapped pages:
 *     [MMU] TRAP: PS_ASI page fault! L1=4 must be 0! vaddr=0x18402004
 *
 * So MON-allocated segments are now built in PS_ADI (two-level) mode, which
 * spans the architectural 128 MB (L1 = 7 bits = 128 tables, L2 = 9 bits = 512
 * pages each), with only the pages that are actually needed mapped at creation.
 * A data fault inside such a segment allocates the missing page on the spot and
 * lets the access retry. Pages never touched cost nothing.
 * ------------------------------------------------------------------------- */

#define GROWABLE_MAX_SEGMENTS 64

typedef struct {
    int      in_use;
    uint8_t  domain;
    uint32_t segment;        /* logical segment number within the domain */
    uint32_t l1_table_base;  /* physical byte address of the L1 table */
    int      writable;       /* PTE protection to install on grown pages */
    /* 1 when every page reachable through l1_table_base was allocated by this
     * module and may be freed on release; 0 when the segment adopted pages it
     * does not own (loader DATA) or aliases another slot's tables. */
    int      owns_pages;
} GrowableSegment;

/* The machine's growable segments, made at first use (Nd500Machine.growable): two machines both have a
 * domain 1, and neither may see the other's segments. NULL: no memory. */
static GrowableSegment* growable_table(Nd500Machine* m) {
    if (!m->growable) m->growable = calloc(GROWABLE_MAX_SEGMENTS, sizeof(GrowableSegment));
    return (GrowableSegment*)m->growable;
}

void nd500_segment_alloc_reset(Nd500Machine* m) {
    free(m->growable);
    m->growable = NULL;
}

/* Take one free physical page, zeroed, charged to the innermost allocation
 * arena (see nd500_phys_alloc.h). Returns 0 if memory is exhausted - PFN 0 is
 * never a valid allocation, the PTE format uses PFN==0 to mean "not present".
 *
 * This used to be a module-private monotonic watermark that had no record of
 * what the DOM loader had already taken, and therefore re-derived a starting
 * point by scanning guest page tables. The allocator now owns every page, so
 * there is nothing to derive and nothing to guess. */
static uint32_t alloc_page(Nd500Machine* m) {
    return nd500_phys_alloc_pages(m, 1, /*zero=*/1);
}

/* Install a PTE. Hardware pte.h format: pg_prot@31, pg_pfnum@[29:0] (0=RW,1=RO);
 * a PFN of 0 means "not present". */
static void write_pte(Nd500Machine* m, uint32_t table_base, uint32_t index,
                      uint32_t pfn, uint32_t prot) {
    nd500_bus_write32(m, table_base + (index * 4),
                      ((prot & 1u) << 31) | (pfn & 0x3FFFFFFFu));
}

static uint32_t read_pte_pfn(Nd500Machine* m, uint32_t table_base, uint32_t index) {
    uint32_t pte_addr = table_base + (index * 4);
    uint32_t v = ((uint32_t)nd500_bus_read8(m, pte_addr) << 24)
               | ((uint32_t)nd500_bus_read8(m, pte_addr + 1) << 16)
               | ((uint32_t)nd500_bus_read8(m, pte_addr + 2) << 8)
               |  (uint32_t)nd500_bus_read8(m, pte_addr + 3);
    return v & 0x3FFFFFFFu;
}

/* Map one page of a growable segment, creating its L2 table if needed.
 * Returns the physical PFN mapped, or 0 on failure. */
static uint32_t growable_map_page(Nd500Machine* m, GrowableSegment* g,
                                  uint32_t l1_index, uint32_t l2_index) {
    uint32_t prot = g->writable ? 0u : 1u;

    uint32_t l2_pfn = read_pte_pfn(m, g->l1_table_base, l1_index);
    if (l2_pfn == 0) {
        l2_pfn = alloc_page(m);   /* 512 entries * 4B = one page exactly */
        if (l2_pfn == 0) return 0;
        /* Bit 31 of an L1 entry is RESERVED and must be 0. ND-05.009.4 Figure
         * 14: "Bit 31 in an index page table entry is reserved except on the
         * last indexing level" - the L1 entry addresses another table, not a
         * data page, so it carries no protection. (This used to be described as
         * forcing the entry writable to work around the PS_ADI walk consulting
         * both levels; that walk was corrected in 5dabb1d and now takes write
         * permission from the L2 entry alone. The value written is unchanged.) */
        write_pte(m, g->l1_table_base, l1_index, l2_pfn, 0);
    }

    uint32_t l2_table_base = l2_pfn << PGSHIFT;
    uint32_t data_pfn = read_pte_pfn(m, l2_table_base, l2_index);
    if (data_pfn == 0) {
        data_pfn = alloc_page(m);
        if (data_pfn == 0) return 0;
        /* A page just given to the segment holds what the file (or zero) says, nothing the
         * program wrote: its Written In Page bit is cleared, as the swapper does with ZWIP
         * after it has read a page in from disk (ND-05.009.4 16.18). The frame may have
         * been written by an earlier owner. The preload of a file's bytes below goes to
         * physical memory, not through the MMU, so it sets no WIP bit. */
        nd500_page_bits_clear_bit(m, ND500_PAGE_TABLE_WIP, data_pfn);
        write_pte(m, l2_table_base, l2_index, data_pfn, prot);
    }
    return data_pfn;
}

/* Free every page a self-owned segment holds: the mapped data pages, then the
 * L2 tables that described them, then the L1 table. Walked from the tables
 * themselves, so demand-grown pages are covered without a separate record. */
static void growable_free_pages(Nd500Machine* m, GrowableSegment* g) {
    if (!m || !g || g->l1_table_base == 0) return;

    for (uint32_t l1 = 0; l1 <= L1_INDEX_MASK; l1++) {
        uint32_t l2_pfn = read_pte_pfn(m, g->l1_table_base, l1);
        if (l2_pfn == 0) continue;              /* whole 1 MB range unmapped */
        uint32_t l2_base = l2_pfn << PGSHIFT;

        for (uint32_t l2 = 0; l2 <= L2_INDEX_MASK; l2++) {
            uint32_t pfn = read_pte_pfn(m, l2_base, l2);
            if (pfn != 0) nd500_phys_free_pages(m, pfn, 1);
        }
        nd500_phys_free_pages(m, l2_pfn, 1);
    }
    nd500_phys_free_pages(m, g->l1_table_base >> PGSHIFT, 1);
    g->l1_table_base = 0;
}

_Static_assert(MAXDOM == 256, "an 8-bit domain number covers every domain");

static GrowableSegment* growable_find(Nd500Machine* m, uint8_t domain, uint32_t segment) {
    GrowableSegment* t = (GrowableSegment*)m->growable;
    for (int i = 0; t && i < GROWABLE_MAX_SEGMENTS; i++) {
        if (t[i].in_use && t[i].domain == domain && t[i].segment == segment) {
            return &t[i];
        }
    }
    return NULL;
}

/* A slot not in use, or NULL. */
static GrowableSegment* growable_free_slot(Nd500Machine* m) {
    GrowableSegment* t = growable_table(m);
    for (int i = 0; t && i < GROWABLE_MAX_SEGMENTS; i++) {
        if (!t[i].in_use) return &t[i];
    }
    return NULL;
}

/**
 * Called from the MMU when a data access faults, BEFORE the trap is raised.
 * If the address falls inside a demand-grown segment, the missing page (and its
 * L2 table) is allocated and mapped so the access can be retried.
 *
 * Returns 1 if the fault was resolved, 0 to let the caller trap as usual.
 */
int nd500_segment_grow_on_fault(void* cpu_ptr, uint32_t virtual_addr, uint8_t domain) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine) return 0;
    Nd500Machine* m = cpu->machine;

    uint32_t segment  = (virtual_addr >> SGSHIFT) & 0x1F;
    uint32_t l1_index = (virtual_addr >> L1_INDEX_SHIFT) & L1_INDEX_MASK;
    uint32_t l2_index = (virtual_addr >> L2_INDEX_SHIFT) & L2_INDEX_MASK;

    GrowableSegment* g = growable_find(m, domain, segment);
    if (!g) return 0;

    return growable_map_page(m, g, l1_index, l2_index) != 0;
}

/**
 * Build a DOM DATA segment as PS_ADI (two-level) + demand-growable, ADOPTING the
 * loader's already-loaded initialized pages. See the header for the full
 * rationale (PS_ASI capped DATA at 1 MB and crashed the NC/CAT-500 code gen).
 *
 * Returns 0 on success, -1 on failure.
 */
int nd500_segment_adopt_growable_data(void* cpu_ptr, void* machine_ptr,
    uint8_t domain, uint32_t segment, int psn,
    uint32_t data_phys_base, uint32_t data_pages)
{
    if (!cpu_ptr || !machine_ptr) return -1;
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    Nd500Machine* m = (Nd500Machine*)machine_ptr;

    /* Claim a growable slot. */
    GrowableSegment* g = growable_free_slot(m);
    if (!g) return -1;

    uint32_t l1_pfn = alloc_page(m);
    if (l1_pfn == 0) return -1;

    g->in_use = 1;
    g->domain = domain;
    g->segment = segment;
    g->l1_table_base = l1_pfn << PGSHIFT;
    g->writable = 1;   /* DATA is RW */
    g->owns_pages = 0; /* the initialized DATA pages belong to the loader */

    /* Map the already-loaded initialized pages by ADOPTING their existing PFNs
     * (do NOT allocate fresh pages - the bytes are already in place). Pages the
     * program touches beyond data_pages are demand-mapped by grow_on_fault. */
    uint32_t data_base_pfn = data_phys_base >> PGSHIFT;
    for (uint32_t p = 0; p < data_pages; p++) {
        uint32_t l1_index = (p >> 9) & L1_INDEX_MASK;
        uint32_t l2_index = p & L2_INDEX_MASK;

        uint32_t l2_pfn = read_pte_pfn(m, g->l1_table_base, l1_index);
        if (l2_pfn == 0) {
            l2_pfn = alloc_page(m);   /* one page = 512 L2 entries */
            if (l2_pfn == 0) { g->in_use = 0; return -1; }
            /* Bit 31 of an L1 entry is reserved and must be 0 - it addresses a
             * table, not a data page. See growable_map_page. */
            write_pte(m, g->l1_table_base, l1_index, l2_pfn, 0);
        }
        uint32_t l2_base = l2_pfn << PGSHIFT;
        write_pte(m, l2_base, l2_index, data_base_pfn + p, 0 /*RW*/);
    }

    nd500_mmu_set_pst_entry(cpu, psn, PS_ADI, l1_pfn);
    return 0;
}

/**
 * Map a DOM DATA segment as BOUNDED PS_ADI two-level: adopt the loaded
 * initialized pages + eagerly map a contiguous zeroed reserve, and do NOT
 * register the segment as growable. Any access past data_pages+reserve_pages
 * then TRAPS (TRAP_PGF to the guest THA) exactly like the old PS_ASI path -
 * the fault boundary NC's codegen deliberately relies on (it probes seg-0 at
 * 34 MB and recovers in its own PGF handler; silently demand-growing there
 * was the 951237d regression). Unlike PS_ASI the owned extent may exceed 512
 * pages (L1 > 0), which real DOMs need: FILE-COMPARE ships 1003 pages (2 MB)
 * of initialized seg-1 DATA whose upper half (including its THA vector) was
 * unreachable under the PS_ASI cap. Design + evidence:
 * PLAN-nd500x-growable-DATA-option2-redesign-2026-07-26.md (option b).
 *
 * Returns the PS_ADI L1 table PFN (>0) on success so the caller can share the
 * tables via a plain capability alias, or 0 on failure.
 */
uint32_t nd500_segment_map_bounded_data(void* cpu_ptr, void* machine_ptr,
    int psn, uint32_t data_phys_base, uint32_t data_pages,
    uint32_t reserve_pages)
{
    if (!cpu_ptr || !machine_ptr) return 0;
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    Nd500Machine* m = (Nd500Machine*)machine_ptr;

    static _Atomic int bmdbg = -1;
    if (bmdbg < 0) bmdbg = nd500_settings()->allocdbg;
    if (bmdbg)
        fprintf(stderr, "[BMDBG] psn=%d data_pages=%u reserve=%u free_pages=%u mem_pages=%u\n",
                psn, data_pages, reserve_pages, nd500_phys_pages_free(m),
                (uint32_t)(m->memory_size >> PGSHIFT));

    uint32_t l1_pfn = alloc_page(m);
    if (l1_pfn == 0) return 0;
    uint32_t l1_base = l1_pfn << PGSHIFT;

    uint32_t data_base_pfn = data_phys_base >> PGSHIFT;
    uint32_t total_pages = data_pages + reserve_pages;

    for (uint32_t p = 0; p < total_pages; p++) {
        uint32_t l1_index = (p >> 9) & L1_INDEX_MASK;
        uint32_t l2_index = p & L2_INDEX_MASK;

        uint32_t l2_pfn = read_pte_pfn(m, l1_base, l1_index);
        if (l2_pfn == 0) {
            l2_pfn = alloc_page(m);   /* one page = 512 L2 entries */
            if (l2_pfn == 0) return 0;
            /* Bit 31 of an L1 entry is reserved and must be 0 - it addresses a
             * table, not a data page. See growable_map_page. */
            write_pte(m, l1_base, l1_index, l2_pfn, 0);
        }
        uint32_t pfn;
        if (p < data_pages) {
            pfn = data_base_pfn + p;            /* adopt loaded content */
        } else {
            pfn = alloc_page(m);      /* fresh zeroed reserve page */
            if (pfn == 0) return 0;
        }
        write_pte(m, l2_pfn << PGSHIFT, l2_index, pfn, 0 /*RW*/);
    }

    nd500_mmu_set_pst_entry(cpu, psn, PS_ADI, l1_pfn);
    /* Deliberately NO growable entry: growable_find() must fail for this
     * segment so grow_on_fault declines and the MMU traps past the bound. */
    return l1_pfn;
}

/**
 * Register a growable ALIAS: make demand-growth for `alias_segment` reuse the
 * SAME two-level tables as an existing growable `source_segment`. Needed for the
 * DOM loader's FORTRAN/compiler compatibility alias, where segment 0 is capability
 * aliased to segment 1's DATA and the program addresses it via segment-0 VAs
 * (0x00xxxxxx / 0x02xxxxxx). grow_on_fault() keys on the VA's segment field, so
 * without this the alias segment has no growable slot and a fault past the loaded
 * pages cannot be resolved. Returns 0 on success, -1 if source not found / full.
 */
int nd500_segment_register_growable_alias(Nd500Machine* m, uint8_t domain, uint32_t alias_segment,
                                          uint32_t source_segment)
{
    GrowableSegment* src = growable_find(m, domain, source_segment);
    if (!src) return -1;

    /* If an alias slot already exists (idempotent), just refresh it. */
    GrowableSegment* g = growable_find(m, domain, alias_segment);
    if (!g) {
        g = growable_free_slot(m);
        if (!g) return -1;
    }
    g->in_use        = 1;
    g->domain        = domain;
    g->segment       = alias_segment;
    g->l1_table_base = src->l1_table_base;  /* SAME tables - true alias */
    g->owns_pages    = 0;  /* the source slot owns them; never free through an alias */
    g->writable      = src->writable;
    return 0;
}

/**
 * Write a connected segment's contents back to its host file (MON 413B FSCDNT,
 * and file close while still connected).
 *
 * SINTRAN's "connect a file as a segment" is a MAPPING, not a copy: the program
 * reads and writes the FILE through ordinary memory accesses to the segment.
 * Without a write-back, everything a program builds in a writable mapped file is
 * lost. The ND Linker builds an entire :DOM that way - LOAD/CLOSE never issue a
 * single 120B WFILE for the domain body - so before this existed a linked domain
 * came out as 6,312,168 bytes containing just 8 non-zero bytes, and would not
 * run because even its start-address field at header offset 0xD8 was zero.
 *
 * Only pages the program WROTE INTO are written: those whose Written In Page bit
 * is set (ND-05.009.4 16.17: the hardware sets it when a page is written into, and
 * the swapper reads it with RWIP to decide what must go to disk). A page that is
 * only mapped - the one page an empty file gets at 412B, a page read and not
 * written - leaves the file as it is. Before, every mapped page was written:
 * COBOL-85-K01 connects its listing as a segment, writes every line to the FILE
 * with 504B and never writes the segment, and at CLOSE the segment's zeroed page
 * went over the first 2048 bytes of the listing (nd-lang BUGS.md P15). A demand-
 * grown segment's untouched pages stay holes, so the file keeps the sparse shape
 * the program built. A written page is written whole, at its file offset, and its
 * WIP bit is cleared after it (the page on disk now holds it; that the swapper
 * clears it after the write is an inference, 16.18 names only the read-in case).
 *
 * Returns 1 if at least one page was written, 0 if there was nothing to write
 * (not a tracked segment, mapped read-only, or no page written into), negative on
 * a write error. Callers must distinguish 1 from 0 before reporting a write-back -
 * saying "written back" when nothing was written is a false report.
 */
int nd500_segment_writeback(void* cpu_ptr, uint8_t domain, uint32_t segment,
                            const char* host_path)
{
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine || !host_path) return 0;
    Nd500Machine* m = cpu->machine;

    GrowableSegment* g = growable_find(m, domain, segment);
    if (!g || !g->writable) return 0;   /* not ours, or read-only: nothing to flush */

    FILE* fp = NULL;
    int wrote = 0;

    /* Walk the two-level tables and write every page written into at its file offset. */
    for (uint32_t l1 = 0; l1 <= L1_INDEX_MASK; l1++) {
        uint32_t l2_pfn = read_pte_pfn(m, g->l1_table_base, l1);
        if (l2_pfn == 0) continue;                  /* whole 1 MB range unmapped */
        uint32_t l2_base = l2_pfn << PGSHIFT;

        for (uint32_t l2 = 0; l2 <= L2_INDEX_MASK; l2++) {
            uint32_t pfn = read_pte_pfn(m, l2_base, l2);
            if (pfn == 0) continue;                 /* page never touched */
            if (!nd500_page_bits_read_bit(m, ND500_PAGE_TABLE_WIP, pfn)) {
                continue;                           /* mapped, never written into */
            }
            if (!fp) {
                fp = fopen(host_path, "r+b");
                if (!fp) {
                    fp = fopen(host_path, "w+b");
                    if (!fp) return -1;
                }
            }

            uint32_t page_index = (l1 << 9) | l2;
            long     offset = (long)page_index * NBPG;
            uint32_t phys = pfn << PGSHIFT;

            uint8_t buf[NBPG];
            for (uint32_t i = 0; i < NBPG; i++) {
                buf[i] = nd500_bus_read8(m, phys + i);
            }
            if (fseek(fp, offset, SEEK_SET) != 0 ||
                fwrite(buf, 1, NBPG, fp) != NBPG) {
                fclose(fp);
                return -1;
            }
            nd500_page_bits_clear_bit(m, ND500_PAGE_TABLE_WIP, pfn);
            wrote = 1;
        }
    }

    if (!fp) return 0;
    fflush(fp);
    fclose(fp);
    return wrote;
}

/**
 * Release a connected segment. Call after the write-back when a file is
 * disconnected, so the logical segment number can be reused.
 *
 * Clears the domain's DATA CAPABILITY and the PST entry as well as the
 * registry slot: a later re-connect of the same (or another) file to the same
 * logical segment goes through alloc_backed_segment(), which refuses any
 * segment whose capability is still set. CONVERT-DOM-A03 closes and re-opens
 * LED-B03:LINK mid-conversion and re-connects it to the SAME logical segment;
 * without the capability clear the second FSCNT failed with 371B (ILLEGAL
 * SEGMENT) and the conversion aborted with Sintran error 174B.
 *
 * domain 0xFF means "current executing domain" (the callers are MON handlers
 * that do not know the domain) - resolve it here; the registry stores the
 * REAL domain, so an unresolved 0xFF also never matched the slot and leaked it.
 */
void nd500_segment_release(void* cpu_ptr, uint8_t domain, uint32_t segment)
{
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (cpu && domain == 0xFF) {  /* 0xFF = current domain; MAXDOM is 256 so no other value is out of range */
        domain = (uint8_t)cpu->CED;
    }
    GrowableSegment* g = (cpu && cpu->machine) ? growable_find(cpu->machine, domain, segment) : NULL;
    if (g) {
        /* Return the segment's physical pages. Only for segments this module
         * built from scratch (MON GSWSP/FSCNT): a segment that ADOPTED the DOM
         * loader's initialized DATA pages does not own them, and an alias shares
         * another slot's tables - freeing either would pull memory out from
         * under a live domain. Those are reclaimed when their arena is popped. */
        if (g->owns_pages) {
            growable_free_pages(cpu->machine, g);
        }
        g->in_use = 0;
        g->owns_pages = 0;
    }

    if (cpu) {
        uint16_t dc = nd500_mmu_get_data_capability(cpu, domain, segment);
        if (dc != 0) {
            uint32_t psn = dc & DC_PSN;
            nd500_mmu_set_pst_entry(cpu, (int)psn, 0, 0);
            nd500_mmu_set_data_capability(cpu, domain, segment, 0);
        }
    }
}

/**
 * Find a free PSN starting from start_psn.
 * Returns the first free PSN found, or -1 if none available.
 */
static int find_free_psn(Nd500Cpu* cpu, int start_psn) {
    for (int psn = start_psn; psn < MAX_PST; psn++) {
        PhysicalSegmentTableEntry pst = nd500_mmu_get_pst_entry(cpu, psn);

        /* Check if PSN is free */
        if (pst.index_mode == 0 && pst.physical_pfn == 0) {
            return psn;
        }
    }

    return -1;  /* No free PSN found */
}

/**
 * MON callback: Allocate a scratch segment
 *
 * Parameters:
 *   cpu                  - CPU pointer (opaque void*)
 *   machine              - Machine pointer (opaque void*)
 *   domain               - Domain number (from cpu->CED)
 *   requested_segment    - Requested segment number (0 = auto-assign)
 *   segment_size_bytes   - Size in bytes
 *   out_assigned_segment - Returns assigned segment number
 *
 * Returns: 0 on success, SINTRAN error code on failure
 */
/* Shared core: allocate an MMU/PST-backed data segment and wire the caller
 * domain's data capability. `writable` selects RW (DC_WRP + PTE prot 0) vs RO
 * (no DC_WRP + PTE prot 1). Returns the physical base of the segment via
 * out_phys_base so a caller (FSCNT) can pre-load file bytes. Used by both
 * nd500_mon_allocate_segment (empty scratch, 422B GSWSP) and
 * nd500_mon_connect_file_as_segment (file-backed, 412B FSCNT). */
static int alloc_backed_segment(void* cpu_ptr, void* machine_ptr, uint8_t domain,
    uint32_t requested_segment, uint32_t first_auto_segment, uint32_t segment_size_bytes,
    int writable, uint32_t* out_assigned_segment, uint32_t* out_phys_base)
{
    if (!cpu_ptr || !machine_ptr || !out_assigned_segment) {
        return ERR_ILLEGAL_ADDRESS;
    }

    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    Nd500Machine* m = (Nd500Machine*)machine_ptr;

    /* Validate segment number */
    if (requested_segment > 31) {
        return ERR_ILLEGAL_SEGMENT;
    }

    /* Get current domain from CPU if sentinel value (0xFF) was passed */
    if (domain == 0xFF) {  /* MAXDOM is 256: an 8-bit domain is never out of range */
        domain = (uint8_t)cpu->CED;  /* Use current executing domain */
    }

    /* Determine segment number to use */
    uint32_t assigned_segment;
    if (requested_segment == 0) {
        /* Auto-assign: the lowest free segment from first_auto_segment on. SINTRAN III
         * VSX/500 L gave, to PLANC-500 programs whose domain holds segment 1 only (nd-lang
         * probes G42A, G42B, G42C, lane 2): 422B segments 0, 2, 3 in turn, whatever the
         * size; 412B segment 2 with 0 free, and the next free one after 422B had taken 0.
         * So 422B starts at 0 and 412B at 1. LINKER-B01 (segment 22 only) got 1 from 412B
         * for the new :DOM: its link information holds pointers 08xxxxxxH into it. It was
         * 2 for both, and the ND Linker wrote 18xxxxxxH (nd-lang
         * docs/measurements/nc-hello-2026-11-30.md). */
        int found = 0;
        for (uint32_t seg = first_auto_segment; seg < MAXSEG; seg++) {
            uint16_t dc = nd500_mmu_get_data_capability(cpu, domain, seg);
            if (dc == 0) {
                assigned_segment = seg;
                found = 1;
                break;
            }
        }
        if (!found) {
            return ERR_ILLEGAL_SEGMENT;  /* No free segments */
        }
    } else {
        assigned_segment = requested_segment;

        /* Check if segment is already allocated */
        uint16_t dc = nd500_mmu_get_data_capability(cpu, domain, assigned_segment);
        if (dc != 0) {
            return ERR_ILLEGAL_SEGMENT;  /* Segment already allocated */
        }
    }

    /* Validate size */
    if (segment_size_bytes == 0) {
        return ERR_ILLEGAL_ADDRESS;
    }

    /* Number of pages to map up front. Growth beyond this happens on demand in
     * nd500_segment_grow_on_fault(), so this is a starting point, not a cap. */
    uint32_t rounded_size = (segment_size_bytes + (NBPG - 1)) & ~(uint32_t)(NBPG - 1);
    uint32_t num_pages = rounded_size / NBPG;
    if (num_pages == 0) num_pages = 1;

    /* Claim a growable-segment slot before committing any memory. */
    GrowableSegment* g = growable_free_slot(m);
    if (!g) {
        return ERR_ILLEGAL_SEGMENT;  /* too many connected segments */
    }

    /* Find free PSN (start from 102, after DOM loader uses 100-101) */
    int psn = find_free_psn(cpu, 102);
    if (psn < 0) {
        return ERR_NO_PST_INDEX;
    }

    /* PS_ADI (two-level) so the segment can reach the architectural 128 MB:
     * L1 = 7 bits (128 tables) x L2 = 9 bits (512 pages) x 2 KB. The L1 table
     * is 128 entries * 4 bytes = 512 bytes, so one page holds it. */
    uint32_t l1_pfn = alloc_page(m);
    if (l1_pfn == 0) {
        return ERR_NO_PHYS_MEM;
    }

    g->in_use = 1;
    g->domain = domain;
    g->segment = assigned_segment;
    g->l1_table_base = l1_pfn << PGSHIFT;
    g->writable = writable;
    g->owns_pages = 1;  /* built entirely from allocator pages - freeable */

    /* Map the initial pages. */
    for (uint32_t i = 0; i < num_pages; i++) {
        uint32_t l1_index = (i >> 9) & L1_INDEX_MASK;
        uint32_t l2_index = i & L2_INDEX_MASK;
        if (growable_map_page(m, g, l1_index, l2_index) == 0) {
            growable_free_pages(m, g);   /* undo the partial mapping */
            g->in_use = 0;
            g->owns_pages = 0;
            return ERR_NO_PHYS_MEM;
        }
    }

    nd500_mmu_set_pst_entry(cpu, psn, PS_ADI, l1_pfn);

    /* Configure PCB data capability. DC_WRP set = write permitted. */
    uint16_t data_cap = (uint16_t)(psn | (writable ? DC_WRP : 0));
    nd500_mmu_set_data_capability(cpu, domain, assigned_segment, data_cap);

    *out_assigned_segment = assigned_segment;
    /* Pages are no longer physically contiguous, so there is no single base a
     * caller could memcpy into. Callers that need to preload content use
     * nd500_segment_write_bytes(), which walks the mapping page by page. */
    if (out_phys_base) *out_phys_base = 0;

    /* Opt-in layout dump (ND500X_SEG_DUMP) to hunt physical overlap between GSWSP segments. */
    {
        static _Atomic int dbg = -1;
        if (dbg < 0) dbg = nd500_settings()->seg_dump;
        if (dbg) {
            uint32_t vbase = (uint32_t)assigned_segment << 27; /* VA seg field */
            fprintf(stderr, "[SEG] ic=%llu CED=%u dom=%u seg=%u vbase=%08X reqBytes=%u rounded=%u initPages=%u "
                    "mode=ADI l1tbl=%08X psn=%d freePages=%u\n",
                    (unsigned long long)cpu->instruction_count, (unsigned)cpu->CED, domain, assigned_segment, vbase,
                    segment_size_bytes, rounded_size, num_pages,
                    g->l1_table_base, psn, nd500_phys_pages_free(m)); (void)0;
            fflush(stderr);
        }
    }

    return ERR_SUCCESS;
}

/**
 * Write bytes into a demand-grown segment at a segment-relative offset,
 * mapping pages as it goes. Used by FSCNT to preload a file's contents now that
 * a segment's pages are not physically contiguous.
 *
 * Returns 0 on success, or a SINTRAN error code.
 */
static int nd500_segment_write_bytes(Nd500Machine* m, GrowableSegment* g,
                                     uint32_t offset, const uint8_t* data, uint32_t len)
{
    uint32_t written = 0;
    while (written < len) {
        uint32_t seg_off  = offset + written;
        uint32_t page_idx = seg_off / NBPG;
        uint32_t in_page  = seg_off % NBPG;
        uint32_t chunk    = NBPG - in_page;
        if (chunk > len - written) chunk = len - written;

        uint32_t l1_index = (page_idx >> 9) & L1_INDEX_MASK;
        uint32_t l2_index = page_idx & L2_INDEX_MASK;
        uint32_t pfn = growable_map_page(m, g, l1_index, l2_index);
        if (pfn == 0) return ERR_NO_PHYS_MEM;

        uint32_t phys = (pfn << PGSHIFT) + in_page;
        for (uint32_t i = 0; i < chunk; i++) {
            nd500_bus_write8(m, phys + i, data[written + i]);
        }
        written += chunk;
    }
    return ERR_SUCCESS;
}

/**
 * MON callback: Allocate an EMPTY scratch segment (422B GSWSP). Thin wrapper
 * over the shared core with a writable capability.
 */
int nd500_mon_allocate_segment(void* cpu_ptr, void* machine_ptr, uint8_t domain,
    uint32_t requested_segment, uint32_t segment_size_bytes,
    uint32_t* out_assigned_segment)
{
    uint32_t phys_base = 0;
    /* 422B for a logical segment that is already in use: SINTRAN III VSX/500 L gave error
     * 174B and left RetLogSegmentNo unwritten (nd-lang probe G42D on lane 2: segment 2 asked
     * for twice, once with 764000 then 454000 and 1000 bytes). 412B in the same case is not
     * measured and keeps the allocator's own code. */
    if (cpu_ptr && requested_segment != 0 && requested_segment <= 31) {
        Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
        uint8_t dom = (domain == 0xFF) ? (uint8_t)cpu->CED : domain;  /* MAXDOM is 256 */
        if (nd500_mmu_get_data_capability(cpu, dom, requested_segment) != 0)
            return ERR_SEGMENT_IN_USE;
    }
    return alloc_backed_segment(cpu_ptr, machine_ptr, domain, requested_segment,
        /*first_auto_segment=*/0u, segment_size_bytes, /*writable=*/1,
        out_assigned_segment, &phys_base);
}

/**
 * MON callback: Connect an open FILE as a data segment (412B FSCNT). Allocates
 * an MMU/PST-backed segment (same wiring as GSWSP) then pre-loads the file's
 * bytes into its physical pages.
 *
 *   access_type: 0 = initial data (load file), 1 = uninitialized (zero),
 *                2 = primarily sequential (load), 3 = combination 1+2 (load).
 *   writable:    RO vs RW capability comes from the FILE's open mode, passed by
 *                the handler (NOT from access_type).
 * The segment is zeroed by the core allocator; for load types we overwrite the
 * head with the file bytes (raw byte stream - copied verbatim, no byte-swap).
 * Returns 0 on success, SINTRAN error code otherwise.
 */
int nd500_mon_connect_file_as_segment(void* cpu_ptr, void* machine_ptr, uint8_t domain,
    uint32_t requested_segment, uint32_t access_type, int writable,
    const char* host_path, uint32_t file_size_bytes,
    uint32_t* out_assigned_segment)
{
    if (!cpu_ptr || !machine_ptr || !out_assigned_segment || !host_path) {
        return ERR_ILLEGAL_ADDRESS;
    }
    Nd500Machine* m = (Nd500Machine*)machine_ptr;

    /* If the size is unknown (scratch may report 0), measure the host file. */
    uint32_t load_bytes = file_size_bytes;
    long fsz = -1;
    FILE* fp = fopen(host_path, "rb");
    if (fp) {
        if (fseek(fp, 0, SEEK_END) == 0) { fsz = ftell(fp); }
        if (fsz >= 0 && (load_bytes == 0 || (uint32_t)fsz < load_bytes)) {
            load_bytes = (uint32_t)fsz;
        }
    }
    /* Segment must be at least one page even for an empty file. */
    uint32_t seg_bytes = (load_bytes == 0) ? 1u : load_bytes;

    uint32_t phys_base = 0;
    int rc = alloc_backed_segment(cpu_ptr, machine_ptr, domain, requested_segment,
        /*first_auto_segment=*/1u, seg_bytes, writable, out_assigned_segment, &phys_base);
    if (rc != ERR_SUCCESS) { if (fp) fclose(fp); return rc; }

    /* access_type 1 = uninitialized: leave the (already zeroed) pages. */
    if (access_type == 1 || !fp || load_bytes == 0) {
        if (fp) fclose(fp);
        return ERR_SUCCESS;
    }

    /* Load types (0/2/3): copy the file's bytes into the segment verbatim.
     * The segment's pages are not physically contiguous (demand-grown, PS_ADI),
     * so this goes through the mapping rather than a flat physical base. Every
     * page allocated by the core allocator is already zeroed. */
    GrowableSegment* g = growable_find(m, domain == 0xFF ? (uint8_t)((Nd500Cpu*)cpu_ptr)->CED : domain,
                                       *out_assigned_segment);
    if (!g) { fclose(fp); return ERR_ILLEGAL_SEGMENT; }

    rewind(fp);
    uint8_t buf[NBPG];
    uint32_t off = 0;
    while (off < load_bytes) {
        uint32_t want = load_bytes - off;
        if (want > sizeof(buf)) want = sizeof(buf);
        size_t got = fread(buf, 1, want, fp);
        if (got == 0) break;
        int wrc = nd500_segment_write_bytes(m, g, off, buf, (uint32_t)got);
        if (wrc != ERR_SUCCESS) { fclose(fp); return wrc; }
        off += (uint32_t)got;
    }
    fclose(fp);
    return ERR_SUCCESS;
}


/* -------------------------------------------------------------------------
 * Per-run allocation scope.
 *
 * A DOM run (and a nested DOM started with MON 317B UECOM, or a new command)
 * opens a scope before it loads and closes it when it exits. Closing frees
 * every physical page the run took - loader segments, page tables and MON
 * segments alike - and restores the growable-segment registry to what the
 * caller had, so nothing the run created survives into its caller.
 *
 * The registry snapshot is a plain copy because scopes strictly nest: an inner
 * run can only add slots on top of the outer run's, so restoring the outer
 * copy is exactly right. The pages themselves are reclaimed by arena id, not
 * by copying a counter back - the previous version restored a watermark and
 * left the pages above it still described by live page tables.
 * ------------------------------------------------------------------------- */
typedef struct {
    GrowableSegment growable[GROWABLE_MAX_SEGMENTS];
    int             had_table;   /* the machine had a growable table, copied above */
    Nd500Machine*   machine;
    uint32_t        arena;
} SegAllocStateBlob;

void* nd500_segment_alloc_state_save(void* machine_ptr) {
    SegAllocStateBlob* b = (SegAllocStateBlob*)malloc(sizeof(SegAllocStateBlob));
    if (!b) return NULL;
    b->machine = (Nd500Machine*)machine_ptr;
    b->had_table = b->machine && b->machine->growable;
    if (b->had_table) memcpy(b->growable, b->machine->growable, sizeof(b->growable));
    b->arena   = b->machine ? nd500_phys_arena_push(b->machine) : 0;
    return b;
}

void nd500_segment_alloc_state_restore(void* blob) {
    if (!blob) return;
    SegAllocStateBlob* b = (SegAllocStateBlob*)blob;
    if (b->machine && b->arena) {
        nd500_phys_arena_pop(b->machine, b->arena);
    }
    if (b->machine && b->machine->growable) {
        if (b->had_table) memcpy(b->machine->growable, b->growable, sizeof(b->growable));
        else              memset(b->machine->growable, 0, sizeof(b->growable));
    }
    free(blob);
}
