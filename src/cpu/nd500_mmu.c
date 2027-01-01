/*
 * nd500_mmu.c - MMU three-level address translation and protection checks
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include "nd500_mmu.h"

/* The MMU's refusal messages must honour the MMU LOG LEVEL, not the instruction
 * trace mode. They used to use TRACE(), which is gated on
 * nd500_dbg_get_trace_mode() - so "show mmu errors" was silent and the only way
 * to learn WHY a translation was refused was to turn on full instruction
 * tracing. There are four distinct protect-violation causes and they are
 * indistinguishable from the outside; this is the level that tells them apart. */
#define MMU_ERR(...) do { \
    if (nd500_dbg_get_mmu_log_level() >= MMU_LOG_ERRORS) fprintf(stderr, __VA_ARGS__); \
} while (0)
#include "cpu_protos.h"
#include "nd500_page_bits.h"
#include "nd500_tlb.h"
extern unsigned long long g_tlb_hits, g_tlb_misses, g_tlb_flushes;
void nd500_mmu_tlb_stat_install(void);
#include "../machine/machine_protos.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/* Physical base where the flat a.out loader placed the DATA section (= a_text).
 * Declared here (not via ndlib.h) to keep the MMU free of a loader header
 * dependency. Used to de-alias I-space and D-space in the segment-0 identity
 * fallback below. [I/D-space fix] */
extern uint32_t ndlib_aout_get_data_base(void);
/* 1 when such a flat image was loaded at all; 0 for a domain run (ndlib.h). */
extern int ndlib_aout_image_loaded(void);

/*
 * ND-500 MMU Implementation
 * Based on C# RetroCore emulator CpuND500.MMU.cs
 */

// =======================================================
// MMU STATE - PER CPU, in Nd500Cpu.mmu (see Nd500MmuState in nd500_mmu.h)
// =======================================================
//
// These were file statics, with a standing note that Phase 3 would move them
// into the CPU. This is Phase 3. Sharing the PST, the PCB table and the I&D
// enable flags between two ND-5000s would mean one CPU's DMON switching on the
// other's data MMU and one CPU's capability edits landing in the other's
// address space.

/* When enabled (ND500X_MMU_GUEST_TABLES=1), translate() reads capabilities/PST
 * entries from the guest's REAL in-memory tables at DITBASE/PSTP instead of the
 * emulator shadow arrays - the architecturally-correct behaviour that lets the
 * kernel's runtime table edits (kpcbinit, __resume u-area remap, newproc) take
 * effect. Still WIP: it shifts demand-paging/page-fault handling to the kernel
 * (via the PGF trap + THA), which needs the trap/u-area path to work. Default
 * OFF so the current boot (mounts root) is unchanged. */
static _Atomic int g_mmu_guest_tables = -1;
static int mmu_use_guest_tables(void) {
    if (g_mmu_guest_tables < 0) g_mmu_guest_tables = nd500_settings()->mmu_guest_tables;
    return g_mmu_guest_tables;
}

/* Which segments translate through the GUEST's own DIT/PST instead of the
 * emulator shadow tables. Extracted so the trap-free diagnostic peek below
 * uses the SAME predicate as the real walk - a diagnostic that consulted a
 * different table than the CPU would report addresses the CPU never sees.
 *
 * THE DEFAULT IS THE ARCHITECTURE: real ND-500 hardware has no shadow tables, so
 * once the guest has published a DIT base and a physical segment table pointer,
 * every translation walks them. The shadow arrays are an emulator convenience for
 * cases where no guest has published tables at all - a directly loaded :DOM, the
 * conformance tests - and they remain in use exactly there, because DITBASE or
 * PSTP being zero means there is nothing to walk.
 *
 * WHICH SEGMENTS AN NDIX KERNEL WANTS ROUTED WHERE IS NOT THE CPU'S BUSINESS.
 * That policy used to live here as a list of segment numbers justified by Unix
 * kernel internals - locore.c's __resume remap, pcbfork, usrpt/Usrptmap,
 * Physbase's self-referential identity map, geteblk's buffer window. None of it
 * is an ND-500 fact and none of it applies to a SINTRAN guest. It now lives with
 * the NDIX boot code that knows why, and is installed through
 * nd500_mmu_set_guest_table_policy(). Moved on Ronny's instruction, 30-SEP-2026:
 * NDIX specifics belong in the NDIX boot path, not in the generic CPU.
 */
/* THE HARDWARE RULE, IN ONE PLACE: real ND-500 hardware has no shadow tables, so
 * once the guest has published a physical segment table there is a table to walk
 * and it is the one to walk. Stated here on its own because TWO walks need it -
 * the capability-rooted one for a virtual address, and the PSN-rooted one that
 * RPHS and WPHS use - and they must not answer it differently.
 *
 * They did. The PSN-rooted walk gated on the mmu_guest_tables SETTING, which
 * defaults off, so RPHS read the emulator's shadow PST while every other
 * translation read SINTRAN's real one. Measured on MONITOR J04: the swapper's
 * RPHS for physical segment 10 reported "PST entry 10 is ZERO" with use_guest=0,
 * while the guest table at PSTP 0x3A000 held 0x00000118 for that very entry -
 * both read paths agreeing on the value, and the walk simply looking elsewhere.
 *
 * RetroCore has no second predicate to get wrong: its
 * TranslatePhysicalSegmentAddress and its virtual path both funnel into
 * TranslateThroughPst -> ReadPstEntry, and CpuND500.ProcessControl.cs says of it
 * "ReadPstEntry is the one place that knows which. A second decoder in the ...".
 * This is that one place.
 */
static int mmu_guest_pst_published(const Nd500Cpu* cpu) {
    return (cpu != NULL) && (cpu->PSTP != 0);
}

static int mmu_use_guest_for(Nd500Cpu* cpu, uint8_t domain, int segment) {
    /* dit_configured, NOT DITBASE != 0: zero is a valid base. See the field's own
     * comment in cpu_protos.h for the measured cost of the other test. */
    if (!cpu || !cpu->machine || !cpu->dit_configured) {
        return 0;
    }

    /* A regime that wants a say - the NDIX boot - installs a policy and decides
     * per segment. Its own enable flag is inside the policy, so a regime with the
     * policy installed and the flag off keeps behaving exactly as before. */
    if (cpu->guest_table_policy) {
        return cpu->guest_table_policy(cpu->guest_table_policy_ctx, domain, segment);
    }

    /* No regime installed: the hardware rule. Nothing to walk without a PST. */
    return mmu_guest_pst_published(cpu);
}

/* THE DIRECTLY-LOADED KERNEL IMAGE: where a zero capability still means "RAM".
 *
 * The NDIX kernel is loaded flat into low physical memory and its low segments
 * (0/1) carry no PCB capability in this emulator - on real hardware a direct
 * kernel-text/data capability installed at boot covers them. So when the
 * referenced virtual address already lies inside the RAM that holds the loaded
 * image, it maps identity. DATA accesses are de-aliased from TEXT: the flat a.out
 * loader puts TEXT at physical 0 and DATA at physical data_base (= a_text), so a
 * data access to virtual V targets data_base + V while a program fetch stays V.
 * Falls back to identity when no a.out is loaded or the offset would leave RAM.
 *
 * NOT WHEN A TRAP SINK IS ATTACHED. With an ND-100 beside the CPU nothing is
 * loaded that way: memory_size is the shared pool, "inside RAM" is true of every
 * small wild pointer, and returning it would read or write shared memory with no
 * trap. The reference has no such fallback (MMS code 8, zero in the capability).
 * A free-running nd500x (trap_sink == NULL) keeps the identity mapping.
 *
 * ONE DEFINITION, TWO CALLERS: nd500_mmu_translate() and nd500_mmu_peek_space()
 * must agree about which addresses a zero capability still reaches, or a probe
 * reports "not resident" for an address the CPU then reads without trouble. That
 * disagreement is what made invoke_trap_handler()'s residency check stop NDIX at
 * its low-memory trap handler (commit 952441d moved that check from translate to
 * peek).
 *
 * @return 1 and the physical address in *phys when the fallback applies, else 0. */
/* 1 when the domain has any program or data capability set: its capability tables are
 * in use, and a zero entry in them means "no access". */
static int mmu_domain_has_capabilities(Nd500Cpu* cpu, int domain) {
    int seg;
    if (!cpu->mmu || !cpu->mmu->pcb_table || domain < 0 || domain >= MAXDOM) return 0;
    for (seg = 0; seg < MAXSEG; seg++) {
        if (cpu->mmu->pcb_table[domain].program_capabilities[seg] != 0 ||
            cpu->mmu->pcb_table[domain].data_capabilities[seg] != 0) return 1;
    }
    return 0;
}

static int mmu_flat_image_physical(Nd500Cpu* cpu, int domain, uint32_t virtual_addr,
                                   int is_instruction, uint32_t* phys) {
    if (cpu->trap_sink != NULL || !cpu->machine || virtual_addr >= cpu->machine->memory_size) {
        return 0;
    }
    /* Only for an image loaded flat into this emulator's RAM (NDIX a.out, a PSEG/DSEG
     * pair) or a bare machine whose domain has no capability at all. In a domain whose
     * capability tables are set, a zero capability is a protect violation:
     * ND-ND5000-08 page 3, "Protect Violation Trap Occurs If: The content of
     * CAPABILITY TABLE=0". */
    if (!ndlib_aout_image_loaded() && mmu_domain_has_capabilities(cpu, domain)) {
        return 0;
    }
    if (!is_instruction) {
        uint32_t data_base = ndlib_aout_get_data_base();
        if (data_base != 0) {
            uint32_t data_phys = virtual_addr + data_base;
            if (data_phys < cpu->machine->memory_size) {
                *phys = data_phys;
                return 1;
            }
        }
    }
    *phys = virtual_addr;
    return 1;
}

/* Segment-level demand mapping: when a DATA access references a work segment
 * that has no capability, allocate a backed (PS_ADI, demand-grown) segment on
 * the fly, mirroring how SINTRAN maps scratch segments on first use. The NC C
 * compiler's code generator references more work-segments (2..6) than it
 * explicitly allocates via GSWSP, and relies on this. Bounded to a plausible
 * work-segment range and gated so genuinely-wild accesses still trap. */
#define DEMAND_SEG_MIN_SEGMENT   1       /* 0=alias (identity-backed image); 1..30 demand-backed; 31=SINTRAN window */
#define DEMAND_SEG_MAX_SEGMENT   30    /* incl. 29=_Kstack/u-area, 30=UDATA; 31=SINTRAN window stays special */
#define DEMAND_SEG_INIT_BYTES    (128u*1024u)  /* grows on demand beyond this */
static _Atomic int mmu_demand_segments = -1;    /* -1 = read env once; default ON */

// Separate I&D (Instruction & Data) MMU enable flags live in Nd500MmuState:
// the ND-500 has independent MMU control for instruction and data accesses, and
// both are per CPU (DMON/DMOF and PMON/PMOF are instructions one CPU executes).

// =======================================================
// MMU INITIALIZATION
// =======================================================

/* Ensure MMU tables are allocated (lazy initialization) */
static void ensure_mmu_tables(Nd500Cpu* cpu) {
    if (!cpu || !cpu->mmu) return;
    /* Allocate PST (8192 entries * 8 bytes each) */
    if (!cpu->mmu->pst) {
        cpu->mmu->pst = (PhysicalSegmentTableEntry*)calloc(MAX_PST, sizeof(PhysicalSegmentTableEntry));
        if (!cpu->mmu->pst) {
            fprintf(stderr, "ND-500: Failed to allocate PST (%d entries)\n", MAX_PST);
            return;
        }
    }

    /* Allocate PCB table (256 domains * PCB size) */
    if (!cpu->mmu->pcb_table) {
        cpu->mmu->pcb_table = (ProcessControlBlock*)calloc(MAXDOM, sizeof(ProcessControlBlock));
        if (!cpu->mmu->pcb_table) {
            fprintf(stderr, "ND-500: Failed to allocate PCB table (%d domains)\n", MAXDOM);
            return;
        }
    }
}

Nd500MmuState* nd500_mmu_state_create(void) {
    /* The two tables stay lazily allocated (ensure_mmu_tables): a CPU that never
     * enables the MMU never pays for 8192 PST entries and 256 PCBs. */
    return (Nd500MmuState*)calloc(1, sizeof(Nd500MmuState));
}

void nd500_mmu_state_free(Nd500MmuState* state) {
    if (!state) return;
    free(state->pst);
    free(state->pcb_table);
    free(state);
}

void nd500_mmu_init(Nd500Cpu* cpu) {
    if (!cpu) return;

    /* Resolve the two read-once settings here, on the thread that creates the
     * CPU, so the first translation on a CPU thread does not write them. */
    (void)mmu_use_guest_tables();
    if (mmu_demand_segments < 0) mmu_demand_segments = nd500_settings()->demand_segments;

    ensure_mmu_tables(cpu);

    /* MMU starts disabled (both data and program) */
    cpu->mmu->data_enabled = 0;
    cpu->mmu->program_enabled = 0;
}

/* Every translation of this CPU and of the others on its memory is dropped. */
static void mmu_flush(Nd500Cpu* cpu) {
    if (cpu) nd500_mmu_tlb_flush(cpu->machine ? cpu->machine->share : NULL, cpu->tlb);
}

// =======================================================
// DATA MMU CONTROL (DMON/DMOF instructions)
// =======================================================

void nd500_mmu_enable_data(Nd500Cpu* cpu) {
    mmu_flush(cpu);   /* MMU enable state changes every translation */
    if (!cpu) return;
    cpu->mmu->data_enabled = 1;
    /* Also set machine->mmu_enabled so data access uses MMU translation */
    if (cpu->machine) cpu->machine->mmu_enabled = 1;
    /* STDOUT IS ONLY OURS WHEN WE ARE THE BINARY. Embedded in another machine
     * this stream is the HOST guest's console: measured 30-SEP-2026, this line
     * printed inside the ND-500 monitor's own "> Loading Swapper" output. So the
     * mode gate comes first and the operator's quiet flag second - they answer
     * different questions (who owns the stream, versus how much to say). */
    if (!nd500_embedded && !nd500_quiet) printf("ND-500: Data MMU enabled (DMON)\n");
}

void nd500_mmu_disable_data(Nd500Cpu* cpu) {
    mmu_flush(cpu);   /* MMU enable state changes every translation */
    if (!cpu) return;
    cpu->mmu->data_enabled = 0;
    /* Disable machine mmu_enabled only if both program AND data MMU are disabled */
    if (cpu->machine && !cpu->mmu->program_enabled) cpu->machine->mmu_enabled = 0;
    /* STDOUT IS ONLY OURS WHEN WE ARE THE BINARY. Embedded in another machine
     * this stream is the HOST guest's console: measured 30-SEP-2026, this line
     * printed inside the ND-500 monitor's own "> Loading Swapper" output. So the
     * mode gate comes first and the operator's quiet flag second - they answer
     * different questions (who owns the stream, versus how much to say). */
    if (!nd500_embedded && !nd500_quiet) printf("ND-500: Data MMU disabled (DMOF)\n");
}

int nd500_mmu_is_data_enabled(Nd500Cpu* cpu) {
    if (!cpu || !cpu->mmu) return 0;
    return cpu->mmu->data_enabled;
}

// =======================================================
// PROGRAM MMU CONTROL (PMON/PMOF instructions)
// =======================================================

void nd500_mmu_enable_program(Nd500Cpu* cpu) {
    mmu_flush(cpu);   /* MMU enable state changes every translation */
    if (!cpu) return;
    cpu->mmu->program_enabled = 1;
    /* Also set machine->mmu_enabled so instruction decode uses MMU translation */
    if (cpu->machine) cpu->machine->mmu_enabled = 1;
    /* STDOUT IS ONLY OURS WHEN WE ARE THE BINARY. Embedded in another machine
     * this stream is the HOST guest's console: measured 30-SEP-2026, this line
     * printed inside the ND-500 monitor's own "> Loading Swapper" output. So the
     * mode gate comes first and the operator's quiet flag second - they answer
     * different questions (who owns the stream, versus how much to say). */
    if (!nd500_embedded && !nd500_quiet) printf("ND-500: Program MMU enabled (PMON)\n");
}

void nd500_mmu_disable_program(Nd500Cpu* cpu) {
    mmu_flush(cpu);   /* MMU enable state changes every translation */
    if (!cpu) return;
    cpu->mmu->program_enabled = 0;
    /* Disable machine mmu_enabled only if both program AND data MMU are disabled */
    if (cpu->machine && !cpu->mmu->data_enabled) cpu->machine->mmu_enabled = 0;
    /* STDOUT IS ONLY OURS WHEN WE ARE THE BINARY. Embedded in another machine
     * this stream is the HOST guest's console: measured 30-SEP-2026, this line
     * printed inside the ND-500 monitor's own "> Loading Swapper" output. So the
     * mode gate comes first and the operator's quiet flag second - they answer
     * different questions (who owns the stream, versus how much to say). */
    if (!nd500_embedded && !nd500_quiet) printf("ND-500: Program MMU disabled (PMOF)\n");
}

int nd500_mmu_is_program_enabled(Nd500Cpu* cpu) {
    if (!cpu || !cpu->mmu) return 0;
    return cpu->mmu->program_enabled;
}

// =======================================================
// LEGACY FUNCTIONS (for compatibility)
// =======================================================

void nd500_mmu_enable(Nd500Cpu* cpu) {
    /* Enable BOTH data and program MMU (legacy behavior) */
    nd500_mmu_enable_data(cpu);
    nd500_mmu_enable_program(cpu);
}

void nd500_mmu_disable(Nd500Cpu* cpu) {
    /* Disable BOTH data and program MMU (legacy behavior) */
    nd500_mmu_disable_data(cpu);
    nd500_mmu_disable_program(cpu);
}

int nd500_mmu_is_enabled(Nd500Cpu* cpu) {
    /* Return true if EITHER MMU is enabled (legacy behavior) */
    if (!cpu || !cpu->mmu) return 0;
    return cpu->mmu->data_enabled || cpu->mmu->program_enabled;
}

// =======================================================
// MMU ADDRESS TRANSLATION
// =======================================================

/* ONE PAGE FAULT PER INSTRUCTION - sink-attached lane only.
 *
 * Ported from RetroCore
 * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.MMU.cs TriggerPageFault, lines
 * 1617-1650 ("ONE INSTRUCTION MUST RAISE AT MOST ONE PAGE FAULT", measured
 * there 2026-08-25).
 *
 * A non-ignorable trap does not unwind the instruction in this emulator either:
 * raise_trap sets cpu->instr_aborted and returns, and the instruction body runs
 * on. The memory helpers call nd500_mmu_translate BEFORE they test
 * instr_aborted (nd500_read_memory_8 in instruction_helpers.c, mmu_read8 in
 * cpu_instr.c), so every later operand access of the same instruction walked
 * the tables again and reached trap_page_fault again. The reference measured
 * what that does to a real swapper: on LED-FORTRAN-A01 the instruction at
 * 0x08000004 raised SIXTEEN page faults with one trapping P, the swapper was
 * handed sixteen page-fault messages for one instruction and gave up with
 * 0o2067.
 *
 * In this emulator each of those later raises also overwrites trap_saved_psn,
 * trap_saved_is_write, trap_saved_info, trap_saved_fault_addr and the global
 * trap state, and calls the trap sink again. The embedding composes the record
 * SINTRAN reads from those fields after the step returns, so the record
 * described the LAST walk of the aborted instruction and not the fault that
 * aborted it.
 *
 * So, as in the reference: once the instruction is already aborted, RECORD the
 * fault and do not RAISE it. The instruction restarts from P1 as a whole.
 *
 * WHAT IS RECORDED. The calling site has already written mmu_pgf_where,
 * mmu_pgf_psn and mmu_pgf_is_write - the reference calls SetMmuFault before
 * TriggerPageFault in the same order (CpuND500.MMU.cs:1089 then 1113, and the
 * same at every other page-fault site). In the aborted branch the reference
 * then clears MmuFaultWhere and nothing else (line 1648), so the same is done
 * here: mmu_pgf_where goes to 0, mmu_pgf_psn and mmu_pgf_is_write keep this
 * walk's reading. The trap_saved_* fields are not touched and stay the FIRST
 * fault's record, which is the purpose.
 *
 * PROTECT VIOLATIONS ARE DELIBERATELY NOT GUARDED. The reference says so at
 * CpuND500.MMU.cs:1643-1645 ("deliberately NOT changed here, to keep this
 * measurable in isolation"), so every protect-violation site in this file
 * still calls trap_protect_violation directly.
 *
 * ONLY WHEN THERE IS A SINK. A free-running nd500x keeps raising on every walk
 * exactly as before (Ronny's instruction, 04-OCT-2026 - see raise_trap in
 * cpu.c). test_mmu_translation Test 9 raises two page faults back to back with
 * no step in between and depends on that. */
static void mmu_raise_page_fault(Nd500Cpu* cpu, uint32_t virtual_addr) {
    if (cpu->trap_sink != NULL && cpu->instr_aborted) {
        cpu->mmu_pgf_where = 0u;
        return;
    }
    trap_page_fault(cpu, cpu->PC, virtual_addr);
}

/**
 * Translate virtual address to physical address
 * Implements three-level address translation:
 *   1. Virtual Address -> Capability (via PCB)
 *   2. Capability -> PST Entry (via PSN)
 *   3. PST Entry -> Physical Page (AZI/ASI/ADI modes)
 *
 * Based on C# CpuND500.MMU.cs TranslateVirtualAddress() (lines 282-448)
 */
/**
 * Core MMU translation with explicit domain parameter.
 *
 * Domain selection per ND-500 Reference Manual:
 * - Instruction fetch: always uses CED (Current Executing Domain)
 * - Data access without ALT: uses CED
 * - Data access with ALT prefix: uses CAD (Current Alternative Domain)
 *
 * The ALT prefix allows called routines to access caller's data when
 * crossing domain boundaries.
 */
/* ---------------------------------------------------------------------------
 * The PSN-rooted half of the translation: PST entry -> index mode -> page
 * tables -> physical address. Split out of nd500_mmu_translate_domain() so
 * that RPHS/WPHS (ND-05.009.4 16.31/16.32), which are handed a physical
 * segment number in I4 and must skip the capability lookup entirely, enter
 * the walk here instead of carrying a second copy of it.
 *
 * report_vaddr / report_segment / report_capability exist ONLY so fault
 * messages can say what was being translated. For a physical-segment access
 * report_segment is -1 and report_capability is 0, so a page fault from RPHS
 * cannot be misread as a capability walk that never happened.
 *
 * tlb_cacheable is 0 for the physical-segment path: the TLB is keyed on
 * (vpn, domain, is_instruction) and a PSN-rooted access has no logical
 * segment or domain to key on, so caching it there would alias.
 * ------------------------------------------------------------------------- */
static uint32_t nd500_mmu_walk_pst(Nd500Cpu* cpu,
                                   int psn, int l1_index, int l2_index, int offset,
                                   int is_write, int is_instruction, int use_guest,
                                   int tlb_cacheable, uint32_t tlb_idx, uint32_t tlb_key,
                                   uint32_t virtual_addr, int segment,
                                   uint16_t capability, uint8_t domain) {
    (void)domain;
    /* Get PST entry by reading the guest's REAL Physical Segment Table at PSTP
     * (struct pste, big-endian: ps_index@[31:30], ps_pfnum@[29:0]). The kernel
     * extends this table at runtime (newproc writes Pst[p_addr]); reading it here
     * is what lets __resume's u-area remap resolve to the new process. */
    PhysicalSegmentTableEntry pst_entry;
    if (use_guest && cpu->PSTP) {
        uint32_t pa = cpu->PSTP + (uint32_t)psn * 4u;
        nd500_tlb_note_xlat_page(cpu->machine->share, pa);             /* guest PST - invalidate on write */
        uint32_t w = ((uint32_t)nd500_bus_read8(cpu->machine, pa)     << 24)
                   | ((uint32_t)nd500_bus_read8(cpu->machine, pa + 1) << 16)
                   | ((uint32_t)nd500_bus_read8(cpu->machine, pa + 2) << 8)
                   |  (uint32_t)nd500_bus_read8(cpu->machine, pa + 3);
        pst_entry.index_mode   = (uint8_t)(w >> 30);
        pst_entry.physical_pfn = w & 0x3FFFFFFF;
    } else {
        pst_entry = cpu->mmu->pst[psn];
    }

    /* A ZERO PST ENTRY IS A PAGE FAULT - not a direct mapping of physical page 0.
     * ND-05.009.4 section 4.3: "If the Physical Segment Table entry is 0, this means
     * that no mapping exists for the logical address that needs translation. This is
     * a page fault trap condition."  Without this a zero entry decodes as PS_AZI with
     * pfn 0 and silently translates to physical page 0, which is never mappable.
     * Mirrors CpuND500.MMU.cs ReadPstEntry/pstEntryIsZero. [PST zero entry 2026-07-27] */
    if (pst_entry.index_mode == PS_AZI && pst_entry.physical_pfn == 0) {
        MMU_ERR("[MMU] TRAP: PST entry %d is ZERO - no mapping exists! vaddr=0x%08X\n",
                psn, virtual_addr);
        {   /* branch tag (env ND500X_PGFDBG): identify WHICH mmu branch raised
             * the silent second _Udata fault (no PTWDBG-L2/PST47 line). */
            static _Atomic int pgfd = -1;
            if (pgfd < 0) pgfd = nd500_settings()->pgfdbg;
            if (pgfd) fprintf(stderr, "[PGFSITE] PST-ZERO dom=%d seg=%d psn=%d va=0x%08X use_guest=%d\n",
                              domain, segment, psn, virtual_addr, use_guest);
        }
        /* MMS fault location: zero PST entry is PFZPST (NDIX machine/icb.h:76
         * "0 in PST entry for page fault" = 0xD), NOT the PFZ1/PFZ2 page-table
         * codes. Without setting it the previous fault's code was left in place -
         * usually PFZ2 from the routine demand-paging path - and NDIX's trap.c
         * (:510-511 test MMWHERE against PFZ2 and PFZ1) then classified a missing
         * segment as a second-level page-table miss. Matches CpuND500.MMU.cs
         * MM_PFZPST; these two must not diverge. */
        cpu->mmu_pgf_where = MMW_PFZPST | (is_instruction ? MMW_INST : 0u);
        cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = is_write ? 1 : 0;
        mmu_raise_page_fault(cpu, virtual_addr);
        return virtual_addr;
    }

    /* ---------------------------------------------------------
     * LEVEL 3: PST Entry -> Physical Address
     * Mode-dependent translation (AZI, ASI, ADI)
     * --------------------------------------------------------- */

    uint32_t physical_pfn;

    switch (pst_entry.index_mode) {
        case PS_AZI: {
            /* Mode 0: Direct Addressing (no paging) - single 2KB page only */
            /* For PS_AZI, both L1 and L2 indices must be 0 */
            if (l1_index != 0 || l2_index != 0) {
                MMU_ERR("[MMU] TRAP: PS_AZI page fault! L1=%d L2=%d must be 0! vaddr=0x%08X\n",
                      l1_index, l2_index, virtual_addr);
                {   static int pgfd = -1;
                    if (pgfd < 0) pgfd = nd500_settings()->pgfdbg;
                    if (pgfd) fprintf(stderr, "[PGFSITE] AZI-IDX dom=%d seg=%d psn=%d va=0x%08X pfn=0x%X\n",
                                      domain, segment, psn, virtual_addr, pst_entry.physical_pfn);
                }
                /* SAY WHERE, AND SAY WHICH SEGMENT. Without this the trap carries
                 * whatever the PREVIOUS fault left in mmu_pgf_where/mmu_pgf_psn, so the
                 * fault location and the physical segment number reported to SINTRAN are
                 * both stale. The oracle measured the same omission handing the swapper
                 * psn=0, which it rejected with "Illegal physical segment" -
                 * ND-05.017.01 Appendix A, error 22B PAGE_FAULT, "Illegal physical
                 * segment number in a page fault". psn=0 is exactly the illegal number
                 * that error names.
                 *
                 * INDEXERR is the right code: this file already uses it for the sibling
                 * condition "PSN out of range", and an address indexing past what the
                 * segment's indexing mode allows is the same class of error. */
                cpu->mmu_pgf_where = MMW_INDEXERR | (is_instruction ? MMW_INST : 0u);
                cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = is_write ? 1 : 0;
                mmu_raise_page_fault(cpu, virtual_addr);
                return virtual_addr;
            }
            /* Physical PFN comes directly from PST entry */
            physical_pfn = pst_entry.physical_pfn;
            break;
        }

        case PS_ASI: {
            /* Mode 1: Single-Level Paging (up to 512 pages = 1MB) */
            /* For PS_ASI, L1 must be 0; L2 selects page table entry */
            if (l1_index != 0) {
                MMU_ERR("[MMU] TRAP: PS_ASI page fault! L1=%d must be 0! vaddr=0x%08X\n",
                      l1_index, virtual_addr);
                {   static int pgfd = -1;
                    if (pgfd < 0) pgfd = nd500_settings()->pgfdbg;
                    if (pgfd) fprintf(stderr, "[PGFSITE] ASI-IDX dom=%d seg=%d psn=%d va=0x%08X\n",
                                      domain, segment, psn, virtual_addr);
                }
                /* Same omission as the PS_AZI boundary branch above, same fix, same
                 * reason - see the comment there for the measurement. The two branches
                 * are the same condition at a different indexing level, and there is no
                 * argument for one carrying a PSN and the other not. */
                cpu->mmu_pgf_where = MMW_INDEXERR | (is_instruction ? MMW_INST : 0u);
                cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = is_write ? 1 : 0;
                mmu_raise_page_fault(cpu, virtual_addr);
                return virtual_addr;
            }
            /* PST entry points to a page table */
            uint32_t page_table_base = pst_entry.physical_pfn << PGSHIFT;
            uint32_t pte_addr = page_table_base + (l2_index * 4);  /* Use L2 index */

            /* Read PTE from memory */
            nd500_tlb_note_xlat_page(cpu->machine->share, pte_addr);   /* PS_ASI page table - invalidate on write */
            PageTableEntry pte = nd500_mmu_read_pte(cpu, pte_addr);

            /* Check if page is present (valid bit must be set) */
            if (!pte.valid) {
                MMU_ERR("[MMU] TRAP: PS_ASI page not valid! vaddr=0x%08X pte_addr=0x%08X\n", virtual_addr, pte_addr);
                /* ONE-SHOT: show the table around the empty slot. A zero entry cannot
                 * say whether the table is in the wrong place, on the wrong stride, or
                 * genuinely unmapped, and the three call for different fixes. */
                {
                    static int shown = 0;
                    /* Gated on the same level as MMU_ERR. A bare fprintf here printed
                     * on the embedded lane with logging off, straight into the guest's
                     * SINTRAN session. */
                    if (!shown && nd500_dbg_get_mmu_log_level() >= MMU_LOG_ERRORS) {
                        shown = 1;
                        fprintf(stderr, "[MMU] page table 0x%08X around entry %d:\n",
                                page_table_base, l2_index);
                        for (int row = -2; row <= 2; row++) {
                            uint32_t a = pte_addr + (uint32_t)(row * 16);
                            fprintf(stderr, "[MMU]   0x%08X:", a);
                            for (int k = 0; k < 16; k += 4) {
                                uint32_t w = ((uint32_t)nd500_bus_read8(cpu->machine, a+k)   << 24)
                                           | ((uint32_t)nd500_bus_read8(cpu->machine, a+k+1) << 16)
                                           | ((uint32_t)nd500_bus_read8(cpu->machine, a+k+2) << 8)
                                           |  (uint32_t)nd500_bus_read8(cpu->machine, a+k+3);
                                fprintf(stderr, " %08X", w);
                            }
                            fprintf(stderr, "\n");
                        }
                        fprintf(stderr, "[MMU]   capability used: seg=%d psn=%d domain=%d is_instr=%d\n",
                                segment, psn, domain, is_instruction);
                    }
                }
                {   static int pgfd = -1;
                    if (pgfd < 0) pgfd = nd500_settings()->pgfdbg;
                    if (pgfd) fprintf(stderr, "[PGFSITE] ASI-PTE dom=%d seg=%d psn=%d va=0x%08X pte@0x%08X\n",
                                      domain, segment, psn, virtual_addr, pte_addr);
                }
                /* SET THE FAULT LOCATION. Without this the trap carried whatever the
                 * PREVIOUS fault left in mmu_pgf_where, which is the same defect the
                 * PFZPST site above records paying for: a missing page reported with a
                 * stale code, and the guest branching on it. In PS_ASI the single
                 * indexing level IS the last level, so a not-present entry here is
                 * PFZ2 - "0 in last level index entry" - and not PFZ1. */
                cpu->mmu_pgf_where = MMW_PFZ2 | (is_instruction ? MMW_INST : 0u);
                cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = is_write ? 1 : 0;
                mmu_raise_page_fault(cpu, virtual_addr);
                return virtual_addr;  /* Page not mapped - return virtual address, trap will stop execution */
            }

            /* PTE bit 31 is DATA-PAGE write protection on the LAST indexing
             * level, and in PS_ASI the single level IS the last level.
             * ND-05.009.4 Figure 14: "Bit 31 in an index page table entry is
             * reserved except on the last indexing level. That is, when the
             * page number part of the entry specifies a data page, then bit 31
             * is used for data page write protection."
             * It was previously gated on is_instruction, so a data write to a
             * read-only page succeeded here while the PS_ADI branch below
             * correctly rejected it - the two paths disagreed. The old comment
             * justified this with "C# reference creates all PTEs with
             * protection=1", which is no longer true of that code. */
            if (is_write && pte.protection != 0) {
                MMU_ERR("[MMU] TRAP: Instruction write to read-only page! vaddr=0x%08X pte_addr=0x%08X prot=%d\n",
                      virtual_addr, pte_addr, pte.protection);
                /* PVWVIOL: a write-protected PAGE, the recoverable case (see the
                 * DC_WRP site above). MMINST stays clear - this is a data write. */
                cpu->mmu_pgf_where = MMW_PVWVIOL;
                /* THE WHOLE RECORD, NOT JUST THE CODE - all lanes, record only.
                 * raise_trap copies mmu_pgf_psn and mmu_pgf_is_write into the
                 * trap record for a protect violation as well, and this site
                 * wrote neither, so the record carried the PREVIOUS walk's
                 * segment and direction. The reference sets all three here:
                 * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.MMU.cs:1235,
                 * SetMmuFault(MM_PVWVIOL, isWrite: true, psn). */
                cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = 1;
                trap_protect_violation(cpu, cpu->PC, virtual_addr);
                return virtual_addr;
            }

            physical_pfn = pte.physical_pfn;
            break;
        }

        case PS_ADI: {
            /* Mode 2: Two-Level Paging (up to 128*512 = 65536 pages = 128MB) */
            /* L1 selects L2 page table (0-127), L2 selects entry (0-511) */
            /* l1_index and l2_index already extracted correctly at top of function */
            uint32_t l1_table_base = pst_entry.physical_pfn << PGSHIFT;

            /* Read L1 PTE using l1_index */
            uint32_t l1_pte_addr = l1_table_base + (l1_index * 4);
            nd500_tlb_note_xlat_page(cpu->machine->share, l1_pte_addr);  /* PS_ADI L1 table - invalidate on write */
            PageTableEntry l1_pte = nd500_mmu_read_pte(cpu, l1_pte_addr);

            if (!l1_pte.valid) {
                /* A MON-connected segment (412B FSCNT / 422B GSWSP) is grown on
                 * demand, matching the manual's paged segment model - allocate
                 * the missing L2 table + page and re-read rather than trapping. */
                if (!is_instruction && nd500_segment_grow_on_fault(cpu, virtual_addr, domain)) {
                    l1_pte = nd500_mmu_read_pte(cpu, l1_pte_addr);
                }
            }
            if (!l1_pte.valid) {
                MMU_ERR("[MMU] TRAP: PS_ADI L1 page not valid! vaddr=0x%08X l1_pte_addr=0x%08X\n", virtual_addr, l1_pte_addr);
                /* PTWDBG: prove/refute the Physbase-linear-map (seg 2) round-trip.
                 * The kernel writes this very L1 table THROUGH the seg-2 linear map
                 * at virtual (Physbase + l1_table_base). If seg-2 maps that back to
                 * physical l1_table_base, the write and this read agree; if not, the
                 * kernel's PTE writes are landing on the wrong page - the real root. */
                {
                    if (nd500_settings()->ptwdbg) {
                        uint32_t phys_l1  = nd500_bus_read32(cpu->machine, l1_pte_addr);
                        uint32_t alias_va = 0x10000000u + l1_table_base; /* Physbase(seg2)+X */
                        /* Walk the GUEST seg-2 tables (DIT->PST->ADI) exactly as the
                         * CPU does - NOT nd500_mmu_peek (that reads the shadow tables). */
                        uint32_t s2 = (alias_va >> SGSHIFT) & 0x1F;
                        uint32_t s2_l1 = (alias_va >> L1_INDEX_SHIFT) & L1_INDEX_MASK;
                        uint32_t s2_l2 = (alias_va >> L2_INDEX_SHIFT) & L2_INDEX_MASK;
                        uint32_t s2_off = alias_va & (NBPG - 1);
                        uint32_t capA = cpu->DITBASE + 0u*256u + 64u + s2*2u;
                        uint16_t cap  = (uint16_t)((nd500_bus_read8(cpu->machine, capA) << 8)
                                                 |  nd500_bus_read8(cpu->machine, capA + 1));
                        uint32_t alias_psn = cap & PC_PSN;
                        uint32_t pstw = nd500_bus_read32(cpu->machine, cpu->PSTP + alias_psn*4u);
                        uint32_t pmode = pstw >> 30, ppfn = pstw & 0x3FFFFFFF;
                        uint32_t l1w = nd500_bus_read32(cpu->machine, (ppfn<<PGSHIFT) + s2_l1*4u);
                        uint32_t l2base = (l1w & 0x3FFFFFFF);
                        uint32_t l2w = nd500_bus_read32(cpu->machine, (l2base<<PGSHIFT) + s2_l2*4u);
                        uint32_t gphys = ((l2w & 0x3FFFFFFF)<<PGSHIFT) + s2_off;
                        uint32_t gval  = nd500_bus_read32(cpu->machine, gphys);
                        fprintf(stderr, "[PTWDBG] seg=%d usrpt L1@phys0x%08X=0x%08X | seg2 GUEST-walk "
                                "va=0x%08X cap=0x%04X psn=%u mode=%u l1=0x%08X l2=0x%08X -> gphys=0x%08X val=0x%08X\n",
                                segment, l1_pte_addr, phys_l1, alias_va, cap, psn, pmode, l1w, l2w, gphys, gval);
                    }
                }
                /* PFZ1: zero 1st-level page-table entry. MMINST (0x40) marks an
                 * I-channel (instruction fetch) fault - the NDIX kernel derives
                 * the fault SPACE from it (trap.c T_PGF+USER: access=(info&
                 * MMINST)>>5; segno+access classifies text vs data). Without it
                 * a text-fetch fault at va 0 pages in DATA page 0 instead. */
                cpu->mmu_pgf_where = MMW_PFZ1 | (is_instruction ? MMW_INST : 0u);
                cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = is_write ? 1 : 0;
                mmu_raise_page_fault(cpu, virtual_addr);
                return virtual_addr;  /* L1 page table not present - return virtual address, trap will stop execution */
            }

            /* L1 PTE points to L2 page table */
            uint32_t l2_table_base = l1_pte.physical_pfn << PGSHIFT;
            uint32_t l2_pte_addr = l2_table_base + (l2_index * 4);

            /* Read L2 PTE */
            nd500_tlb_note_xlat_page(cpu->machine->share, l2_pte_addr);  /* PS_ADI L2 table - invalidate on write */
            PageTableEntry l2_pte = nd500_mmu_read_pte(cpu, l2_pte_addr);

            /* PST47DBG: full walk chain for the shared user-data segment (PSN 47 =
             * icode p_addr+1). Shows whether PST[47] -> L1 -> L2 resolves to a page
             * or where the chain is empty (the _Udata / seg-30 boot blocker). */
            if (nd500_settings()->pst47dbg && psn == 47) {
                static uint64_t n47 = 0;
                if (n47++ < 40) {
                    uint32_t l1w = nd500_bus_read32(cpu->machine, l1_pte_addr);
                    uint32_t l2w = nd500_bus_read32(cpu->machine, l2_pte_addr);
                    fprintf(stderr,
                        "[PST47] dom=%d seg=%d va=0x%08X L1i=%d L2i=%d PC=0x%08X | "
                        "PST47{mode=%u pfn=0x%X} l1@0x%08X=0x%08X(pfn0x%X v=%d) "
                        "l2base=0x%08X l2@0x%08X=0x%08X(v=%d)\n",
                        domain, segment, virtual_addr, l1_index, l2_index, cpu->PC,
                        pst_entry.index_mode, pst_entry.physical_pfn,
                        l1_pte_addr, l1w, l1_pte.physical_pfn, l1_pte.valid,
                        l2_table_base, l2_pte_addr, l2w, l2_pte.valid);
                }
            }

            if (!l2_pte.valid) {
                /* Same demand-growth path as the L1 miss above. */
                if (!is_instruction && nd500_segment_grow_on_fault(cpu, virtual_addr, domain)) {
                    l2_pte = nd500_mmu_read_pte(cpu, l2_pte_addr);
                }
            }
            if (!l2_pte.valid) {
                /* A zero L2 PTE is the ROUTINE demand-paging fault in a paging
                 * OS (every text/data page of every exec'd program) - log it
                 * only at TRACE, not at the default ERRORS level, or the
                 * console drowns during normal NDIX operation. */
                if (nd500_dbg_get_mmu_log_level() >= MMU_LOG_TRACE)
                    fprintf(stderr, "[MMU] TRAP: PS_ADI L2 page not valid! vaddr=0x%08X l2_pte_addr=0x%08X\n", virtual_addr, l2_pte_addr);
                {
                    if (nd500_settings()->ptwdbg) {
                        fprintf(stderr, "[PTWDBG-L2] seg=%d va=0x%08X psn=%d pst_pfn=0x%X l1_pte@0x%08X=pfn0x%X "
                                "l2_pte_addr=0x%08X raw=0x%08X\n", segment, virtual_addr, psn,
                                pst_entry.physical_pfn, l1_pte_addr, l1_pte.physical_pfn, l2_pte_addr,
                                nd500_bus_read32(cpu->machine, l2_pte_addr));
                        fprintf(stderr, "[PTWDBG-L2] guest PST[13..21]:");
                        for (int q = 13; q <= 21; q++)
                            fprintf(stderr, " [%d]=0x%08X", q, nd500_bus_read32(cpu->machine, cpu->PSTP + q*4u));
                        fprintf(stderr, "\n[PTWDBG-L2] guest DIT dom0 seg2 data@0x%08X=0x%04X\n",
                                cpu->DITBASE + 64u + 2u*2u,
                                (nd500_bus_read8(cpu->machine, cpu->DITBASE+64u+4u)<<8)
                                | nd500_bus_read8(cpu->machine, cpu->DITBASE+64u+5u));
                    }
                }
                /* PFZ2: zero 2nd-level page-table entry (demand page). MMINST
                 * (0x40) marks an I-channel fault - see the PFZ1 site above. */
                cpu->mmu_pgf_where = MMW_PFZ2 | (is_instruction ? MMW_INST : 0u);
                cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = is_write ? 1 : 0;
                mmu_raise_page_fault(cpu, virtual_addr);
                return virtual_addr;  /* L2 page not mapped - return virtual address, trap will stop execution */
            }

            /* Write permission comes from the L2 entry only. ND-05.009.4
             * Figure 14: "Bit 31 in an index page table entry is reserved
             * except on the last indexing level." The L1 entry addresses
             * another table, not a data page, so its bit 31 is not a
             * protection bit. Checking it denied writes to every page beneath
             * a read-only L1 entry - nd500_segment_alloc.c had to force L1
             * entries writable to work around exactly that. */
            if (is_write && l2_pte.protection != 0) {
                MMU_ERR("[MMU] TRAP: PS_ADI write to read-only page! vaddr=0x%08X l1_prot=%d l2_prot=%d\n",
                      virtual_addr, l1_pte.protection, l2_pte.protection);
                /* Same detail the L2-not-valid branch prints. Knowing WHICH
                 * table entry carries the read-only bit is the whole question
                 * when a segment the guest believes is SG_RW refuses a write:
                 * with ND500X_MMU_GUEST_TABLES these are the GUEST's tables,
                 * so the address identifies whose PTE it is. */
                {
                    if (nd500_settings()->ptwdbg) {
                        fprintf(stderr, "[PTWDBG-RO] seg=%d va=0x%08X psn=%d pst_pfn=0x%X "
                                "l1_pte@0x%08X=pfn0x%X raw=0x%08X  l2_pte@0x%08X raw=0x%08X pfn=0x%X\n",
                                segment, virtual_addr, psn, pst_entry.physical_pfn,
                                l1_pte_addr, l1_pte.physical_pfn,
                                nd500_bus_read32(cpu->machine, l1_pte_addr),
                                l2_pte_addr, nd500_bus_read32(cpu->machine, l2_pte_addr),
                                l2_pte.physical_pfn);
                    }
                }
                /* PVWVIOL: write-protected data page (recoverable - see above). */
                cpu->mmu_pgf_where = MMW_PVWVIOL;
                /* Segment and direction too - all lanes, record only. Same
                 * omission and same fix as the PS_ASI site above. Reference:
                 * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.MMU.cs:1336,
                 * SetMmuFault(MM_PVWVIOL, isWrite: true, psn). */
                cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = 1;
                trap_protect_violation(cpu, cpu->PC, virtual_addr);
                return virtual_addr;  /* Write to read-only page - return virtual address, trap will stop execution */
            }


            physical_pfn = l2_pte.physical_pfn;
            break;
        }

        default:
            /* Invalid index mode */
            MMU_ERR("[MMU] TRAP: Invalid PST index mode %d! vaddr=0x%08X psn=%d\n",
                  pst_entry.index_mode, virtual_addr, psn);
            trap_illegal_operand(cpu, cpu->PC);
            return virtual_addr;  /* Invalid index mode - return virtual address, trap will stop execution */
    }

    /* ---------------------------------------------------------
     * Construct physical address: (PFN << 11) | Offset
     * --------------------------------------------------------- */

    uint32_t physical_addr = (physical_pfn << PGSHIFT) | offset;

    /* Cache this translation. Reached only by a walk that produced a physical
     * address - every fault path returned above - so nothing that traps is
     * ever cached. `writable` records whether the DC_WRP and PTE-protection
     * checks were actually satisfied on this pass: a read-only page cached by
     * a read must not let a later write through, so the lookup re-walks in
     * that case and the trap is raised properly. */
    if (cpu->tlb != NULL && cpu->tlb->on && tlb_cacheable) {
        if (cpu->tlb->stat) __atomic_fetch_add(&g_tlb_misses, 1u, __ATOMIC_RELAXED);
        TlbEntry* te = &cpu->tlb->entries[tlb_idx];
        te->tag      = tlb_key;
        te->pfn      = physical_pfn;
        te->writable = (uint8_t)(is_write != 0);
    }

    /* Hardware sets Page Used on any access and Written In Page on a write
     * (ND-05.009.4 16.17, 16.20). The swapper reads them back through
     * RPGU/RWIP. Marked here, at the one exit where a page walk actually
     * produced a physical address - every fault path returns before this, so a
     * page that was never reached is never marked.
     *
     * DELIBERATE LIMIT: the MMU-disabled and segment-alias exits earlier in
     * this function return without marking. NDIX only ever asks about page
     * frames it owns in its own page tables, and it reaches those through this
     * path, so the untranslated exits cannot change a swapper decision. */
    nd500_page_bits_mark(cpu->machine, physical_addr, is_write);

    /* Debug: show translation for high addresses (controlled by show mmu level) */
    if (nd500_dbg_get_mmu_log_level() >= MMU_LOG_ALL && virtual_addr >= 0x08000000) {
        fprintf(stderr, "[MMU] vaddr=0x%08X -> paddr=0x%08X (seg=%d L1=%d L2=%d cap=0x%04X psn=%d mode=%d pfn=0x%X)\n",
                virtual_addr, physical_addr, segment, l1_index, l2_index, capability, psn, pst_entry.index_mode, physical_pfn);
    }

    return physical_addr;
}

uint32_t nd500_mmu_translate_domain(Nd500Cpu* cpu, uint32_t virtual_addr, int is_write, int is_instruction, uint8_t domain) {
    /* Debug: trace all translations for high addresses */
    if (nd500_dbg_get_mmu_log_level() >= MMU_LOG_TRACE && virtual_addr >= 0x08000000 && is_write) {
        fprintf(stderr, "[MMU-TRACE] translate(vaddr=0x%08X, is_write=%d, is_instr=%d, domain=%d)\n",
                virtual_addr, is_write, is_instruction, domain);
    }

    if (!cpu) {
        return virtual_addr;
    }

    /* Check if appropriate MMU is enabled based on access type */
    if (is_instruction) {
        /* Instruction fetch: check program MMU */
        if (!cpu->mmu->program_enabled) {
            return virtual_addr;  /* Program MMU disabled - direct physical addressing */
        }
    } else {
        /* Data access: check data MMU */
        if (!cpu->mmu->data_enabled) {
            /* Debug: warn when data MMU is disabled but we're trying to translate */
            if (nd500_dbg_get_mmu_log_level() >= MMU_LOG_ERRORS && virtual_addr >= 0x08000000) {
                fprintf(stderr, "[MMU] Data MMU DISABLED! vaddr=0x%08X returned unchanged (DMON not executed?)\n", virtual_addr);
            }
            return virtual_addr;  /* Data MMU disabled - direct physical addressing */
        }
    }

    /* Sanity check tables */
    if (!cpu->mmu->pst || !cpu->mmu->pcb_table) {
        if (nd500_dbg_get_mmu_log_level() >= MMU_LOG_ERRORS) {
            fprintf(stderr, "[MMU] Tables not initialized! PST=%p PCB=%p\n", (void*)cpu->mmu->pst, (void*)cpu->mmu->pcb_table);
        }
        return virtual_addr;  /* MMU not initialized */
    }

    /* -- Translation cache lookup --------------------------------
     * Only fully-walked successes are ever stored (see the fill at the end),
     * so a hit means this exact (page, domain, space) resolved cleanly before
     * and nothing has written to any table page since. A write needs an entry
     * that was itself validated for writing, otherwise we re-walk so the
     * DC_WRP and PTE-protection checks actually run. */
    const uint32_t tlb_key  = nd500_tlb_tag(virtual_addr, domain, is_instruction);
    const uint32_t tlb_idx  = nd500_tlb_slot(tlb_key);
    if (cpu->tlb != NULL && !cpu->tlb->init) nd500_tlb_init_once(cpu->tlb);
    /* An access with the ALT prefix has one test more, the parameter access bit of the capability,
     * and the cache does not hold that bit. */
    const int alternative = (cpu->use_alternative_domain && !is_instruction) ? 1 : 0;
    if (cpu->tlb != NULL && cpu->tlb->on && !alternative) {
        const TlbEntry* te = &cpu->tlb->entries[tlb_idx];
        if (te->tag == tlb_key && (!is_write || te->writable)) {
            uint32_t hit_phys = (te->pfn << PGSHIFT) | (virtual_addr & (NBPG - 1));
            /* Page Used / Written In Page must still be set on a cache hit -
             * the swapper reads them back through RPGU/RWIP and a translation
             * that came from the cache is still an access to that page. */
            if (__builtin_expect(cpu->tlb->stat != 0, 0)) __atomic_fetch_add(&g_tlb_hits, 1u, __ATOMIC_RELAXED);
            nd500_page_bits_mark(cpu->machine, hit_phys, is_write);
            return hit_phys;
        }
    }

    /* ---------------------------------------------------------
     * LEVEL 1: Virtual Address -> Capability
     * --------------------------------------------------------- */

    /* Extract address components per ND-500 architecture (ND-05.009.4, p53-54):
     * [Segment(5) | L1 Index(7) | L2 Index(9) | Offset(11)] */
    int segment  = (virtual_addr >> SGSHIFT) & 0x1F;                      /* Bits 31-27 */
    int l1_index = (virtual_addr >> L1_INDEX_SHIFT) & L1_INDEX_MASK;      /* Bits 26-20 */
    int l2_index = (virtual_addr >> L2_INDEX_SHIFT) & L2_INDEX_MASK;      /* Bits 19-11 */
    int offset   = virtual_addr & (NBPG - 1);                             /* Bits 10-0 */

    /* Domain parameter is now passed explicitly - no need to read from cpu->CAD */
    /* Note: domain is uint8_t (0-255), MAXDOM is 256, so domain < MAXDOM is always true */

    int use_guest = mmu_use_guest_for(cpu, domain, segment);

    /* Get capability by reading the guest's REAL Domain Information Table at
     * DITBASE (like the hardware): DIT stride 256 bytes/domain; program table at
     * +0, data table at +64; each capability a 16-bit big-endian halfword indexed
     * by segment*2. This is what makes the kernel's runtime capability edits
     * (kpcbinit, __resume u-area remap, newproc) take effect. mmusetup mirrors its
     * initial setup and the demand allocator its segments into this same table. */
    uint16_t capability;
    if (use_guest) {
        uint32_t cap_addr = cpu->DITBASE + (uint32_t)domain * 256u
                          + (is_instruction ? 0u : 64u) + (uint32_t)segment * 2u;
        nd500_tlb_note_xlat_page(cpu->machine->share, cap_addr);       /* guest DIT - invalidate on write */
        capability = (uint16_t)(((uint32_t)nd500_bus_read8(cpu->machine, cap_addr) << 8)
                              |  (uint32_t)nd500_bus_read8(cpu->machine, cap_addr + 1));
    } else {
        /* Emulator-side shadow tables (default). */
        capability = is_instruction
            ? cpu->mmu->pcb_table[domain].program_capabilities[segment]
            : cpu->mmu->pcb_table[domain].data_capabilities[segment];
    }

    if (nd500_settings()->seg30dbg && domain == 0 && segment == 30 && !is_instruction) {
        static uint64_t n = 0;
        if (n++ < 12)
            fprintf(stderr, "[SEG30DBG] dom0 seg30 vaddr=0x%08X use_guest=%d cap=0x%04X (PSN=%u ind=%d) @PC=0x%08X\n",
                    virtual_addr, use_guest, capability, capability & 0x7FF,
                    (capability & 0x8000) ? 1 : 0, cpu->PC);
    }

    /* Kernel DATA-segment-aliased-as-segment-1 (domain 0). The NDIX kernel builds
     * its syscall Start Address Vector + low-level _domain_call code into its DATA
     * segment at offset 0 and maps that data segment as SEGMENT 1 (0x08000000) so the
     * user seg-31 syscall gate (PC_IND|1 -> dom0 seg1) resolves through it (locore.c
     * ZERO: SAV[0]=1, SAV[1]=_domain_call+0x08000000). The emulator's shadow/mmusetup
     * capability for dom0 seg1 points elsewhere (empty), so force the alias: dom0 seg1
     * offset X -> physical data_base + X, for BOTH the SAV data read AND the
     * _domain_call program fetch. This is the same physical data the kernel reads via
     * seg-0 (data_base+X), so it is consistent. [syscall seg1 alias] */
    if (domain == 0 && segment == 1 && cpu->machine) {
        uint32_t data_base = ndlib_aout_get_data_base();
        if (data_base != 0) {
            uint32_t phys = data_base + (virtual_addr & 0x07FFFFFFu);
            if (phys < cpu->machine->memory_size) return phys;
        }
    }

    /* Check if capability is valid (non-zero) */
    if (capability == 0) {
        /* Null-pointer DATA read/write (effective address == 0) is NOT a protect
         * violation on real ND-500. Per the ND-500 Reference Manual (ND-05.009.4
         * p73): "An address equal to zero will cause an Address Zero trap
         * condition." AZ (status bit 24) is IGNORABLE (p63): if it is not enabled
         * in the domain's Own Trap Enable, the condition is merely recorded and
         * execution continues - the access completes. Real ND software relies on
         * this: the ND Linker's HELP command sorts its command table and, for an
         * empty command slot, dereferences a null name pointer (reads data VA 0);
         * that domain has AZ disabled (OTE bit 24 clear) so real hardware
         * continues. raise_trap() with an ignorable, OTE-disabled bit only sets
         * the status bit and returns without stopping. We map the access to
         * physical 0 (the unused low page: reads as 0, writes are discarded). See
         * docs/HELP-CRASH-ADVANCED-CMD-REGISTRATION.md.
         *
         * NOTE: an absent capability for a NON-zero address remains handled as a
         * protect violation below (unchanged); the manual-correct trap there is a
         * page fault, tracked as a separate cleanup, not applied here. */
        if (!is_instruction && virtual_addr == 0) {
            raise_trap(cpu, TRAP_AZ, cpu->PC, virtual_addr);
            return 0;
        }
        /* Segment-level demand mapping (data work-segments only). SINTRAN maps a
         * scratch segment on first use; NC codegen touches work-segments it did
         * not explicitly GSWSP-allocate and relies on this. Allocate a backed
         * PS_ADI segment for this segment number, then re-read the capability and
         * fall through to translate. Bounded + logged so wild pointers to other
         * segments still trap. */
        if (mmu_demand_segments < 0) {
            mmu_demand_segments = nd500_settings()->demand_segments;
        }
        if (!is_instruction && mmu_demand_segments && cpu->machine &&
            /* NOT WHEN A REAL MACHINE IS ATTACHED. On the ND-5000/octobus lane an
             * nd100x running genuine SINTRAN owns segment allocation completely:
             * it keeps the physical segment table, it answers MON 422B GSWSP, and
             * a missing capability is a page fault IT must service. Backing the
             * segment here instead allocates memory behind its back, so its
             * tables and ours disagree from that point on.
             *
             * MEASURED 04-OCT-2026: this path fired on the octobus lane with
             * vaddr=0x467F0800 - a wild address - and reported "demand-mapped
             * data segment 8 (domain 0) psn=102", a psn outside the table, after
             * which SINTRAN halted in ERRFATAL. The fault should have been
             * reported to SINTRAN and never reached this allocator.
             *
             * The same gate as the monitor-call seam in nd500_indirect.c, and for
             * the same reason - see docs/INVESTIGATION-TRAPS.md section 6. A
             * standalone nd500x has no host and is unaffected, which is where
             * demand mapping is needed: NC codegen touches work-segments it never
             * GSWSP-allocated, and segment 29's u-area relies on it before the
             * NDIX kernel tables exist.
             *
             * This also closes the hole the domain==0 exemption below opens on
             * this lane. That exemption exists because kernel-domain segments
             * legitimately need demand mapping under NDIX - but SINTRAN runs CED
             * 0 for every process, so under SINTRAN it let EVERY wild pointer be
             * backed silently, which is the failure the comment warns about for
             * user domains. */
            cpu->mon_call_host == NULL &&
            /* KERNEL DOMAIN ONLY. User-domain (domain != 0) segments are
             * managed exclusively by the NDIX kernel's paging - a missing
             * capability there is a WILD POINTER and must fault to the
             * kernel (pagein -> SIGSEGV), not be silently backed. During the
             * ls -l crash the allocator quietly mapped 'data segment 13
             * (domain 4, vaddr=0x6C656182)' - ASCII garbage as an address -
             * masking the real corruption. Domain 0 keeps demand mapping
             * (seg 29 u-area & friends rely on it before the kernel tables
             * exist), as does single-domain SINTRAN (CED always 0). */
            domain == 0 &&
            segment >= DEMAND_SEG_MIN_SEGMENT && segment <= DEMAND_SEG_MAX_SEGMENT) {
            uint32_t assigned = 0;
            int rc = nd500_mon_allocate_segment(cpu, cpu->machine, domain,
                        (uint32_t)segment, DEMAND_SEG_INIT_BYTES, &assigned);
            if (rc == 0) {
                capability = cpu->mmu->pcb_table[domain].data_capabilities[segment];
                if (!nd500_quiet) {
                    /* Report the PSN and the physical page the segment landed
                     * on. Without it there is no way to tell whether the guest
                     * later reuses those pages for something else - the
                     * emulator allocates them from the same physical range
                     * FE_INIT hands NDIX as its free pool (sfree..sphys), and
                     * nothing arbitrates between the two. */
                    uint32_t psn = (uint32_t)(capability & DC_PSN);
                    uint32_t pfn = 0;
                    if (cpu->PSTP && psn < MAX_PST)
                        pfn = nd500_bus_read32(cpu->machine, cpu->PSTP + psn * 4u)
                              & 0x3FFFFFFFu;
                    printf("ND-500: demand-mapped data segment %d (domain %d, vaddr=0x%08X)"
                           " psn=%u pfn=0x%X phys=0x%08X\n",
                           segment, domain, virtual_addr, psn, pfn, pfn << PGSHIFT);
                }

                /* Publish the kernel u-area in the PST slot NDIX expects.
                 *
                 * FALLBACK PATH as of the `ndix-uarea` command. --ndix autoboot
                 * now builds this slot properly before the guest runs, as
                 * PS_ASI over a real page table - the shape NDIX's own vgetpt
                 * produces (vm_pt.c:85-89) and the one ps.c:1305-1350 reads
                 * back. Once that has run, segment 29 has a capability and this
                 * demand branch never fires for it. It still fires on the
                 * `load <kernel>` + <kernel>.init route, which has no
                 * ndix-uarea step, so this stays - but note it aliases a
                 * PS_ADI segment into the slot, which leaves the u-area
                 * unreadable to ps and pstat -u even though the kernel itself
                 * is fine (its own two-level walk resolves correctly).
                 *
                 * On real hardware the ND-100 loads the kernel and fills the
                 * segment table entries Pst[first_phys_seg+1 .. +12] (machdep.c
                 * "the 100 has loaded the kernel ... left us with a single
                 * contiguous area"). NDIX only DERIVES those indices - machdep.c:184
                 * computes stackindex and never assigns it - and
                 * sys/init_main.c:74 then makes proc0's u-area
                 *     p_addr = Pst[FIRST_PHYS_SEG].ps_pfnum + STACKINDEX
                 * nd500x has no ND-100 loader, so that slot kept mmusetup's identity
                 * value (pfn == psn) and resolved to kernel low memory. _resume
                 * (locore.c:960-970) swaps segment 29's capability for
                 * pstindex|0x8000, so it read B/L out of phys 0x8000 and its `retd`
                 * jumped to garbage - the intermittent 0x4700204D halt.
                 *
                 * Segment 29 IS the kernel u-area (`_u` at 0xE8000000), so once it is
                 * backed here, alias the same PST entry into Pst[stackindex]. Both
                 * the normal demand-backed capability and _resume's PST lookup then
                 * reach the same physical pages. */
                if (segment == 29 && cpu->PSTP) {
                    uint32_t fps = nd500_bus_read32(cpu->machine,
                                       cpu->PSTP + (uint32_t)FIRST_PHYS_SEG * 4u)
                                   & 0x3FFFFFFFu;
                    uint32_t stack_psn = fps + STACKINDEX;
                    uint32_t alloc_psn = (uint32_t)(capability & DC_PSN);
                    if (stack_psn && stack_psn < MAX_PST && alloc_psn < MAX_PST) {
                        uint32_t w = nd500_bus_read32(cpu->machine,
                                         cpu->PSTP + alloc_psn * 4u);
                        nd500_mmu_set_pst_entry(cpu, (int)stack_psn,
                                                (uint8_t)(w >> 30),
                                                w & 0x3FFFFFFFu);
                        if (!nd500_quiet)
                            printf("ND-500: kernel u-area published to PST[%u] "
                                   "(first_phys_seg=%u) from PSN %u = 0x%08X\n",
                                   stack_psn, fps, alloc_psn, w);
                    }
                }
            }
        }
        if (capability == 0) {
            /* Directly-loaded kernel image fallback (identity mapping).
             *
             * The NDIX kernel is loaded flat into low physical memory (text at 0x0,
             * plus its rodata/const pool). Those low-segment (0/1) DATA accesses have
             * no PCB capability because firmware/SINTRAN never set one up in this
             * emulator - on real hardware they are covered by a direct (PS_AZI)
             * kernel-text/data capability installed at boot.
             *
             * When the referenced virtual address already lies inside the physical
             * RAM we hold the loaded image in, map it identity (virtual == physical)
             * instead of trapping. This mirrors the pre-MMU identity behaviour the
             * emulator relied on for low addresses, while high kernel segments (e.g.
             * segment 29 = _Kstack/u-area at 0xE8000000, far beyond physical RAM)
             * still go through the demand-segment allocator above. Without this, a
             * legitimate read of a kernel constant (e.g. vaddr 0x00022924) would
             * spuriously protect-fault the moment the data MMU is enabled. */
            /* NOT WHEN A TRAP SINK IS ATTACHED - sink-attached lane only.
             *
             * The fallback above is a statement about a kernel image THIS
             * emulator loaded flat into its own RAM. With an ND-100 beside the
             * CPU nothing is loaded that way: machine->memory_size is the size
             * of the shared pool, so "the address lies inside physical RAM" is
             * true of every small wild pointer, and returning it as a physical
             * address reads or WRITES shared memory at that offset with no
             * trap at all. SINTRAN is never told.
             *
             * The reference has no such fallback. A zero capability that
             * demand mapping did not fill is a protect violation, MMS code 8
             * "zero in the capability":
             * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.MMU.cs:916-927.
             * With a sink attached this falls through to exactly that, the
             * ZEROCAP site just below.
             *
             * A free-running nd500x (cpu->trap_sink == NULL) keeps the
             * identity mapping unchanged. */
            {
                uint32_t image_phys;
                if (mmu_flat_image_physical(cpu, domain, virtual_addr, is_instruction, &image_phys)) {
                    return image_phys;
                }
            }
            MMU_ERR("[MMU] TRAP: No %s capability! domain=%d segment=%d vaddr=0x%08X\n",
                  is_instruction ? "program" : "data", domain, segment, virtual_addr);
            /* "Zero in the capability" - NOT a write protect violation. The NDIX
             * T_PV handler only attempts pagein() for PVWVIOL, so reporting the
             * truth here keeps a zero capability on the panic/SIGSEGV path where
             * it belongs (machine/trap.c: "the capability ... is zero" is listed
             * as a separate cause from a write protected page). */
            /* No psn is recorded here ON PURPOSE: the capability is zero, so it
             * names no physical segment. Writing one would be inventing it. */
            cpu->mmu_pgf_where = MMW_ZEROCAP | (is_instruction ? MMW_INST : 0u);
            cpu->mmu_pgf_psn = 0u;
            /* The direction IS known, and was not recorded - all lanes, record
             * only. Without it the trap record kept the PREVIOUS walk's
             * mmu_pgf_is_write. Reference:
             * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.MMU.cs:921,
             * SetMmuFault(MM_ZEROCAP | ..., isWrite, 0). */
            cpu->mmu_pgf_is_write = is_write ? 1 : 0;
            trap_protect_violation(cpu, cpu->PC, virtual_addr);
            return virtual_addr;  /* Return virtual address, trap will stop execution */
        }
    }

    /* ---------------------------------------------------------
     * LEVEL 2: Capability -> PST Entry
     * --------------------------------------------------------- */

    /* An INDIRECT program capability is not a PSN. Bit 15 of a PROGRAM capability
     * is PC_IND: the remaining bits are a target domain (PC_DOM) and segment
     * (PC_SEG) to be resolved by the CALL/CALLG indirect dispatch
     * (nd500_indirect.c), NOT a physical segment number. Reaching the translate
     * path with one set means an ordinary fetch is running through a gate
     * capability - the call resolution did not happen. Masking it with PC_PSN and
     * walking the PST is a garbage walk into whatever entry the domain/segment
     * bits happen to spell. The hardware traps, and the NDIX kernel names the two
     * cases in machine/trap.c mmtraptype[]: 6 = "Indirect capability to another
     * machine" (PC_OMC set, the SINTRAN/ND-100 side), 7 = "Indirect capability
     * within the machine".
     *
     * DATA capabilities are excluded on purpose: bit 15 of a data capability is
     * DC_WRP (write permitted), not an indirect-type bit, so a writable data
     * segment must not be diverted here. */
    if (is_instruction && (capability & PC_IND)) {
        MMU_ERR("[MMU] TRAP: indirect program capability on a plain fetch! "
                "domain=%d segment=%d cap=0x%04X vaddr=0x%08X\n",
                domain, segment, capability, virtual_addr);
        cpu->mmu_pgf_where = ((capability & PC_OMC) ? MMW_IND_OTHER : MMW_IND_SAME)
                           | MMW_INST;
        /* Segment and direction too - all lanes, record only. The low bits of
         * a gate capability are a target domain and segment, not a physical
         * segment number, so the segment recorded is 0 = "none", and the
         * direction is the access's own. Without these two lines the record
         * kept the PREVIOUS walk's values. Reference:
         * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.MMU.cs:949,
         * SetMmuFault(... | MM_INST, isWrite, 0) "gate cap - low bits are not
         * a PSN". */
        cpu->mmu_pgf_psn = 0u;
        cpu->mmu_pgf_is_write = is_write ? 1 : 0;
        trap_protect_violation(cpu, cpu->PC, virtual_addr);
        return virtual_addr;
    }

    /* Extract PSN (Physical Segment Number) from capability */
    int psn = capability & PC_PSN;  /* Lower 13 bits */

    if (psn >= MAX_PST) {
        MMU_ERR("[MMU] TRAP: PSN %d >= MAX_PST %d! vaddr=0x%08X\n", psn, MAX_PST, virtual_addr);
        cpu->mmu_pgf_where = MMW_INDEXERR | (is_instruction ? MMW_INST : 0u);
        cpu->mmu_pgf_psn = (uint32_t)psn;
                cpu->mmu_pgf_is_write = is_write ? 1 : 0;
        trap_protect_violation(cpu, cpu->PC, virtual_addr);
        return virtual_addr;  /* Invalid PSN - return virtual address, trap will stop execution */
    }

    /* "Parameter access to the segment on the alternative domain is required" (ND-05.009.4 8.14). */
    if (alternative && !(capability & DC_PAC)) {
        MMU_ERR("[MMU] TRAP: ALT access without DC_PAC! domain=%d segment=%d cap=0x%04X vaddr=0x%08X\n",
                domain, segment, capability, virtual_addr);
        cpu->mmu_pgf_where = MMW_ALTVIOL;
        cpu->mmu_pgf_psn = (uint32_t)psn;
        cpu->mmu_pgf_is_write = is_write ? 1 : 0;
        trap_protect_violation(cpu, cpu->PC, virtual_addr);
        return virtual_addr;
    }

    /* Check write permission (for data writes only) */
    if (!is_instruction && is_write) {
        /* Check DC_WRP flag: DC_WRP SET = Write Permitted, DC_WRP CLEAR = Read-only */
        if (!(capability & DC_WRP)) {
            MMU_ERR("[MMU] TRAP: WRITE DENIED! segment=%d missing DC_WRP flag! cap=0x%04X vaddr=0x%08X\n",
                  segment, capability, virtual_addr);
            /* PVWVIOL, MMINST clear (a data write by definition): this is the ONE
             * protect violation the NDIX kernel tries to recover from - T_PV and
             * T_PV+USER both call pagein() for it and only signal when that fails
             * (machine/trap.c:314, :360). Leaving cx_info at 0 made every such
             * write panic("Kernel Protect Violation") or SIGSEGV outright. */
            cpu->mmu_pgf_where = MMW_PVWVIOL;
            /* Segment and direction too - all lanes, record only. This site
             * wrote only the code, so the trap record kept the PREVIOUS
             * walk's mmu_pgf_psn and mmu_pgf_is_write. The reference records
             * the capability's own segment and "write":
             * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.MMU.cs:967,
             * SetMmuFault(MM_PVWVIOL, isWrite: true, capability & PC_PSN).
             * psn here is that same capability & PC_PSN. */
            cpu->mmu_pgf_psn = (uint32_t)psn;
            cpu->mmu_pgf_is_write = 1;
            trap_protect_violation(cpu, cpu->PC, virtual_addr);
            return virtual_addr;  /* Write to read-only segment - return virtual address, trap will stop execution */
        }
    }

    /* The rest of the walk is rooted at the PSN and is shared verbatim with
     * RPHS/WPHS, which are handed a PSN in I4 and must NOT do a capability
     * lookup. One copy only - this walk has been wrong four separate times
     * (PTE bit positions, zero-PST handling, ReadPhysical32 vs bus reads,
     * CED vs CAD) and a second copy would drift from the first. */
    return nd500_mmu_walk_pst(cpu, psn, l1_index, l2_index, offset,
                              is_write, is_instruction, use_guest,
                              /* tlb_cacheable */ 1, tlb_idx, tlb_key,
                              virtual_addr, segment, capability, domain);
}

/* ---------------------------------------------------------------------------
 * Translate an address on a PHYSICAL SEGMENT, for RPHS / WPHS.
 *
 * ND-05.009.4 16.31: "The physical segment number is used together with the
 * physical segment table pointer to find the physical page number of the
 * wanted data page or of the corresponding index page." So the segment is
 * GIVEN, not selected by the top bits of an address, and no capability is
 * consulted - which is why this enters the walk at the PST rather than going
 * through nd500_mmu_translate_domain().
 *
 * segment_relative_addr is decomposed exactly as a virtual address is, minus
 * the 5 segment-select bits, which are absent because the segment is given.
 *
 * ASSUMPTION, ours and not ND's: with the data MMU disabled this returns the
 * segment-relative address unchanged, mirroring what the virtual path does in
 * the same situation. The manuals describe RPHS/WPHS only in terms of the
 * physical segment table and say nothing about paging-off behaviour. The
 * alternative - walking an unconfigured PST - faults on a zero PSTP, which is
 * certainly wrong. RetroCore's TranslatePhysicalSegmentAddress carries the
 * same assumption, deliberately, so the two ports do not silently diverge.
 * ------------------------------------------------------------------------- */
uint32_t nd500_mmu_translate_physical_segment(Nd500Cpu* cpu, uint32_t psn,
                                              uint32_t segment_relative_addr,
                                              int is_write) {
    if (!cpu) return segment_relative_addr;
    if (!nd500_mmu_is_data_enabled(cpu)) return segment_relative_addr;

    if (psn >= (uint32_t)MAX_PST) {
        MMU_ERR("[MMU] TRAP: physical segment %u >= MAX_PST %d! addr=0x%08X\n",
                psn, MAX_PST, segment_relative_addr);
        cpu->mmu_pgf_where = MMW_INDEXERR;
        trap_protect_violation(cpu, cpu->PC, segment_relative_addr);
        return segment_relative_addr;
    }

    int l1_index = (segment_relative_addr >> L1_INDEX_SHIFT) & L1_INDEX_MASK;
    int l2_index = (segment_relative_addr >> L2_INDEX_SHIFT) & L2_INDEX_MASK;
    int offset   = segment_relative_addr & (NBPG - 1);

    /* WHICH TABLE: the same question the capability-rooted walk asks, answered the
     * same way. This used to test the mmu_guest_tables setting instead, and with
     * that setting off RPHS/WPHS walked the shadow PST while the rest of the MMU
     * walked the guest's - see mmu_guest_pst_published for the measurement.
     *
     * The per-segment policy hook is deliberately NOT consulted here: a policy
     * keyed on a logical segment has nothing to say about a walk whose PSN was
     * handed to it directly, and there is no logical segment in this path (it
     * reports segment -1 below). */
    int use_guest = mmu_guest_pst_published(cpu) && cpu->machine && cpu->dit_configured;

    /* segment -1 / capability 0: no logical segment and no capability were
     * involved, and a fault message must not imply otherwise. */
    return nd500_mmu_walk_pst(cpu, (int)psn, l1_index, l2_index, offset,
                              is_write, /* is_instruction */ 0, use_guest,
                              /* tlb_cacheable */ 0, 0, 0,
                              segment_relative_addr, -1, 0, (uint8_t)cpu->CED);
}

/**
 * Trap-free read-only translation for DIAGNOSTICS (harnesses/debugger).
 * Mirrors nd500_mmu_translate_domain's data-read path (is_write=0, is_instruction=0)
 * but NEVER raises a trap or mutates CPU/machine state. Returns the physical address,
 * or 0xFFFFFFFF if the address cannot be translated (unmapped/invalid). Use this to
 * inspect virtual memory without perturbing a running program (the real translate
 * calls trap_page_fault/trap_protect_violation as side effects).
 */
uint32_t nd500_mmu_peek(Nd500Cpu* cpu, uint32_t virtual_addr) {
    /* The current domain is what a debugger or a tracer wants: "what does this
     * address mean to the code running right now?" */
    return nd500_mmu_peek_domain(cpu, virtual_addr, cpu ? (uint8_t)cpu->CED : 0);
}

/*
 * Same walk, but for a domain you NAME rather than the one that happens to be
 * running.
 *
 * WHY THIS EXISTS: an asynchronous producer - the XMSG uplink poll, driven by
 * the 50 Hz clock tick - touches the ring buffers in the KERNEL's segment 6.
 * The tick fires wherever the guest happens to be, so with nd500_mmu_peek it
 * walked whichever user domain was current, found no capability for segment 6,
 * and the access failed. Measured 2026-08-10 with two containers under load:
 *     [MMU] TRAP: No data capability! domain=4 segment=6 vaddr=0x30000800
 * (0x30000800 is the response ring.) One idle guest sits in domain 0 nearly all
 * the time and never showed it; two busy ones did.
 *
 * Anything reached from an interrupt, a poll or a timer must name its domain.
 * Whatever the CPU was executing has nothing to do with where the data lives.
 */
uint32_t nd500_mmu_peek_domain(Nd500Cpu* cpu, uint32_t virtual_addr,
                               uint8_t domain) {
    /* Data space, which is what every existing caller wants. */
    return nd500_mmu_peek_space(cpu, virtual_addr, domain, 0);
}

uint32_t nd500_mmu_peek_space(Nd500Cpu* cpu, uint32_t virtual_addr, uint8_t domain,
                              int is_instruction) {
    return nd500_mmu_peek_access(cpu, virtual_addr, domain, is_instruction, NULL);
}

uint32_t nd500_mmu_peek_access(Nd500Cpu* cpu, uint32_t virtual_addr, uint8_t domain,
                               int is_instruction, int* writable) {
    int may_write = !is_instruction;
    if (writable) *writable = may_write;
    if (!cpu) return 0xFFFFFFFFu;
    /* The switch that governs THIS space - the two are independent on the ND-500
     * and a peek that tested the data flag for a program address reported an
     * identity mapping for a translated fetch. */
    if (!(is_instruction ? cpu->mmu->program_enabled : cpu->mmu->data_enabled)) {
        return virtual_addr; /* MMU off for this space: identity */
    }
    if (!cpu->mmu->pst || !cpu->mmu->pcb_table) return 0xFFFFFFFFu;

    int segment  = (virtual_addr >> SGSHIFT) & 0x1F;
    int l1_index = (virtual_addr >> L1_INDEX_SHIFT) & L1_INDEX_MASK;
    int l2_index = (virtual_addr >> L2_INDEX_SHIFT) & L2_INDEX_MASK;
    int offset   = virtual_addr & (NBPG - 1);

    /* Same DIT/PST choice the CPU makes for this segment. Under NDIX the
     * per-process segments (26/29/30/31), the page-table windows (3/4/5), the
     * no-cache buffer window (7), Physbase (2) and every user-domain segment
     * live ONLY in the guest tables - reading the shadow for those reported a
     * mapping the CPU never uses, or none at all. Physical reads only; this
     * function must not trap or write anything. */
    int use_guest = mmu_use_guest_for(cpu, domain, segment);

    uint16_t capability;
    if (use_guest) {
        /* The PROGRAM table is at +0 and the DATA table at +64 inside the same
         * 256-byte block - ND-05.020.01 ch.6, 64 bytes each, two bytes per
         * segment. Reading the data table for an instruction address names a
         * different physical segment entirely. */
        uint32_t cap_addr = cpu->DITBASE + (uint32_t)domain * 256u
                          + (is_instruction ? 0u : 64u)
                          + (uint32_t)segment * 2u;
        capability = (uint16_t)(((uint32_t)nd500_bus_read8(cpu->machine, cap_addr) << 8)
                              |  (uint32_t)nd500_bus_read8(cpu->machine, cap_addr + 1));
    } else {
        capability = is_instruction
                   ? cpu->mmu->pcb_table[domain].program_capabilities[segment]
                   : cpu->mmu->pcb_table[domain].data_capabilities[segment];
    }
    if (capability == 0) {
        /* The same answer translate() gives for a zero capability. */
        uint32_t image_phys;
        if (mmu_flat_image_physical(cpu, domain, virtual_addr, is_instruction, &image_phys)) {
            return image_phys;
        }
        return 0xFFFFFFFFu;
    }

    if (!(capability & DC_WRP)) may_write = 0;
    int psn = capability & PC_PSN;
    if (psn >= MAX_PST) return 0xFFFFFFFFu;

    PhysicalSegmentTableEntry pst_entry;
    if (use_guest && cpu->PSTP) {
        uint32_t pa = cpu->PSTP + (uint32_t)psn * 4u;
        uint32_t w = ((uint32_t)nd500_bus_read8(cpu->machine, pa)     << 24)
                   | ((uint32_t)nd500_bus_read8(cpu->machine, pa + 1) << 16)
                   | ((uint32_t)nd500_bus_read8(cpu->machine, pa + 2) << 8)
                   |  (uint32_t)nd500_bus_read8(cpu->machine, pa + 3);
        pst_entry.index_mode   = (uint8_t)(w >> 30);
        pst_entry.physical_pfn = w & 0x3FFFFFFF;
    } else {
        pst_entry = cpu->mmu->pst[psn];
    }
    /* A zero entry is "no mapping" (ND-05.009.4 4.3), not physical page 0. */
    if (pst_entry.index_mode == PS_AZI && pst_entry.physical_pfn == 0)
        return 0xFFFFFFFFu;
    uint32_t physical_pfn;

    switch (pst_entry.index_mode) {
        case PS_AZI:
            if (l1_index != 0 || l2_index != 0) return 0xFFFFFFFFu;
            physical_pfn = pst_entry.physical_pfn;
            break;
        case PS_ASI: {
            if (l1_index != 0) return 0xFFFFFFFFu;
            uint32_t pte_addr = (pst_entry.physical_pfn << PGSHIFT) + (l2_index * 4);
            PageTableEntry pte = nd500_mmu_read_pte(cpu, pte_addr);
            if (!pte.valid) return 0xFFFFFFFFu;
            if (pte.protection != 0) may_write = 0;
            physical_pfn = pte.physical_pfn;
            break;
        }
        case PS_ADI: {
            uint32_t l1_pte_addr = (pst_entry.physical_pfn << PGSHIFT) + (l1_index * 4);
            PageTableEntry l1_pte = nd500_mmu_read_pte(cpu, l1_pte_addr);
            if (!l1_pte.valid) return 0xFFFFFFFFu;
            uint32_t l2_pte_addr = (l1_pte.physical_pfn << PGSHIFT) + (l2_index * 4);
            PageTableEntry l2_pte = nd500_mmu_read_pte(cpu, l2_pte_addr);
            if (!l2_pte.valid) return 0xFFFFFFFFu;
            if (l2_pte.protection != 0) may_write = 0;
            physical_pfn = l2_pte.physical_pfn;
            break;
        }
        default:
            return 0xFFFFFFFFu;
    }
    if (writable) *writable = may_write;
    return (physical_pfn << PGSHIFT) | offset;
}

/**
 * MMU translation in the domain of the access: CED (Current Executing Domain), or CAD for a
 * data access while cpu->use_alternative_domain is on (see nd500_use_alternative_domain).
 */
uint32_t nd500_mmu_translate(Nd500Cpu* cpu, uint32_t virtual_addr, int is_write, int is_instruction) {
    /* CED, or CAD while the last access of an operand with the ALT prefix is made. */
    uint8_t domain = 0;
    if (cpu) {
        domain = (uint8_t)((cpu->use_alternative_domain && !is_instruction) ? cpu->CAD : cpu->CED);
    }
    return nd500_mmu_translate_domain(cpu, virtual_addr, is_write, is_instruction, domain);
}

/**
 * phyladr - Public wrapper for address translation
 * Used by debugger and system utilities
 */
uint32_t nd500_mmu_phyladr(Nd500Cpu* cpu, uint32_t virtual_addr) {
    /* Use translate with read access, not instruction fetch */
    return nd500_mmu_translate(cpu, virtual_addr, 0, 0);
}

// =======================================================
// PST ACCESSORS
// =======================================================

PhysicalSegmentTableEntry nd500_mmu_get_pst_entry(Nd500Cpu* cpu, int psn) {
    PhysicalSegmentTableEntry empty = {0, 0};

    ensure_mmu_tables(cpu);
    if (!cpu->mmu->pst || psn < 0 || psn >= MAX_PST) {
        return empty;
    }

    return cpu->mmu->pst[psn];
}

void nd500_mmu_set_pst_entry(Nd500Cpu* cpu, int psn, uint8_t index_mode, uint32_t pfn) {
    mmu_flush(cpu);   /* shadow-table edit - drop cached translations */
    ensure_mmu_tables(cpu);
    if (!cpu->mmu->pst || psn < 0 || psn >= MAX_PST) {
        return;
    }

    cpu->mmu->pst[psn].index_mode = index_mode;
    cpu->mmu->pst[psn].physical_pfn = pfn & 0x3FFFFFFF;  /* 30 bits */

    /* Mirror into the GUEST Physical Segment Table at PSTP so translate() can
     * read the real table (struct pste: ps_index@[31:30], ps_pfnum@[29:0]). */
    if (cpu && cpu->machine && cpu->PSTP) {
        uint32_t v = ((uint32_t)(index_mode & 0x3) << 30) | (pfn & 0x3FFFFFFF);
        uint32_t a = cpu->PSTP + (uint32_t)psn * 4u;
        nd500_bus_write8(cpu->machine, a,   (uint8_t)(v >> 24));
        nd500_bus_write8(cpu->machine, a+1, (uint8_t)(v >> 16));
        nd500_bus_write8(cpu->machine, a+2, (uint8_t)(v >> 8));
        nd500_bus_write8(cpu->machine, a+3, (uint8_t)v);
    }
}

/* Write a 16-bit capability into the GUEST Domain Information Table at DITBASE.
 * DIT stride 256 bytes/domain; data table at +64, program at +0; segno*2. */
static void mirror_capability_to_dit(Nd500Cpu* cpu, uint8_t domain, int segment,
                                     int is_data, uint16_t capability) {
    if (!cpu || !cpu->machine || !cpu->DITBASE) return;
    uint32_t a = cpu->DITBASE + (uint32_t)domain * 256u + (is_data ? 64u : 0u)
               + (uint32_t)segment * 2u;
    nd500_bus_write8(cpu->machine, a,   (uint8_t)(capability >> 8));
    nd500_bus_write8(cpu->machine, a+1, (uint8_t)capability);
}

// =======================================================
// PCB ACCESSORS
// =======================================================

ProcessControlBlock* nd500_mmu_get_pcb(Nd500Cpu* cpu, uint8_t domain) {
    ensure_mmu_tables(cpu);
    if (!cpu->mmu->pcb_table) {
        return NULL;
    }
    /* Note: domain is uint8_t (0-255), MAXDOM is 256, range check not needed */
    return &cpu->mmu->pcb_table[domain];
}

uint16_t nd500_mmu_get_program_capability(Nd500Cpu* cpu, uint8_t domain, int segment) {
    ensure_mmu_tables(cpu);
    if (!cpu->mmu->pcb_table || segment < 0 || segment >= MAXSEG) {
        return 0;
    }
    /* Note: domain is uint8_t (0-255), MAXDOM is 256, range check not needed */
    return cpu->mmu->pcb_table[domain].program_capabilities[segment];
}

/* Active program capability as the TRANSLATE path sees it: the guest DIT in
 * memory when guest-table routing applies to (domain, segment), else the
 * emulator shadow. The indirect CALL/CALLG dispatch must use this - a fork
 * child's new domain exists ONLY in the kernel-written DIT (kpcbinit/newproc
 * write _pcbtab through the seg-28 window onto DITBASE), so reading the
 * mmusetup shadow returned capability 0 for the child's seg-31 syscall gate
 * and its first syscall fell into the SINTRAN MON path (bogus MON LEAVE). */
uint16_t nd500_mmu_get_active_program_capability(Nd500Cpu* cpu, uint8_t domain, int segment) {
    ensure_mmu_tables(cpu);
    if (segment < 0 || segment >= MAXSEG) return 0;
    int use_guest = mmu_use_guest_tables() && cpu && cpu->machine && cpu->DITBASE
                 && (domain != 0
                     || segment == 2 || segment == 3 || segment == 4 || segment == 5
                     || segment == 7 || segment == 26 || segment == 29
                     || segment == 30 || segment == 31);
    if (use_guest) {
        uint32_t cap_addr = cpu->DITBASE + (uint32_t)domain * 256u + (uint32_t)segment * 2u;
        return (uint16_t)(((uint32_t)nd500_bus_read8(cpu->machine, cap_addr) << 8)
                        |  (uint32_t)nd500_bus_read8(cpu->machine, cap_addr + 1));
    }
    return cpu->mmu->pcb_table ? cpu->mmu->pcb_table[domain].program_capabilities[segment] : 0;
}

uint16_t nd500_mmu_get_data_capability(Nd500Cpu* cpu, uint8_t domain, int segment) {
    ensure_mmu_tables(cpu);
    if (!cpu->mmu->pcb_table || segment < 0 || segment >= MAXSEG) {
        return 0;
    }
    /* Note: domain is uint8_t (0-255), MAXDOM is 256, range check not needed */
    return cpu->mmu->pcb_table[domain].data_capabilities[segment];
}

void nd500_mmu_set_program_capability(Nd500Cpu* cpu, uint8_t domain, int segment, uint16_t capability) {
    mmu_flush(cpu);   /* shadow-table edit - drop cached translations */
    if (!cpu->mmu->pcb_table || segment < 0 || segment >= MAXSEG) {
        return;
    }
    /* Note: domain is uint8_t (0-255), MAXDOM is 256, range check not needed */
    cpu->mmu->pcb_table[domain].program_capabilities[segment] = capability;
    mirror_capability_to_dit(cpu, domain, segment, 0 /*program*/, capability);
}

void nd500_mmu_set_data_capability(Nd500Cpu* cpu, uint8_t domain, int segment, uint16_t capability) {
    mmu_flush(cpu);   /* shadow-table edit - drop cached translations */
    if (!cpu->mmu->pcb_table || segment < 0 || segment >= MAXSEG) {
        return;
    }
    /* Note: domain is uint8_t (0-255), MAXDOM is 256, range check not needed */
    cpu->mmu->pcb_table[domain].data_capabilities[segment] = capability;
    mirror_capability_to_dit(cpu, domain, segment, 1 /*data*/, capability);
}

// =======================================================
// PTE READ/WRITE (from physical memory)
// =======================================================

/**
 * Read a Page Table Entry from physical memory
 * PTE is 4 bytes: [31:2]=PFN, [1]=valid/present, [0]=protection
 */
PageTableEntry nd500_mmu_read_pte(Nd500Cpu* cpu, uint32_t physical_addr) {
    PageTableEntry pte = {0, 0, 0};

    if (!cpu || !cpu->machine) {
        return pte;
    }

    /* Read 4 bytes from physical memory (big endian - ND-500 is big endian) */
    uint8_t b0 = nd500_bus_read8(cpu->machine, physical_addr);
    uint8_t b1 = nd500_bus_read8(cpu->machine, physical_addr + 1);
    uint8_t b2 = nd500_bus_read8(cpu->machine, physical_addr + 2);
    uint8_t b3 = nd500_bus_read8(cpu->machine, physical_addr + 3);

    uint32_t pte_value = ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) | ((uint32_t)b2 << 8) | (uint32_t)b3;

    /* PTE format (ND-500 hardware, struct pte in machine/pte.h, big-endian):
     * [31]   = pg_prot  write protection (PR_RO=0x80000000; 1=read-only)
     * [30]   = reserved
     * [29:0] = pg_pfnum physical page frame number (PR_PPN=0x3FFFFFFF)
     * A zero entry means "no mapping" -> valid = (pfnum != 0).
     */
    pte.protection = (uint8_t)((pte_value >> 31) & 0x1);
    pte.physical_pfn = pte_value & 0x3FFFFFFF;
    pte.valid = (pte.physical_pfn != 0) ? 1 : 0;  /* Valid if PFN is non-zero */

    return pte;
}

/**
 * Write a Page Table Entry to physical memory
 * Format (matches C# CpuND500.MMU.cs):
 *   [31:2] = PFN (30 bits)
 *   [1]    = unused
 *   [0]    = protection (0=RW, 1=RO)
 * Written in big-endian (ND-500 native byte order)
 */
void nd500_mmu_write_pte(Nd500Cpu* cpu, uint32_t physical_addr, PageTableEntry pte) {
    mmu_flush(cpu);   /* shadow-table edit - drop cached translations */
    if (!cpu || !cpu->machine) {
        return;
    }

    /* ND-500 hardware format (machine/pte.h): pg_prot@31, pg_pfnum@[29:0]. */
    uint32_t pte_value = ((uint32_t)(pte.protection & 1) << 31) |
                         (pte.physical_pfn & 0x3FFFFFFF);

    /* Write big-endian */
    nd500_bus_write8(cpu->machine, physical_addr, (uint8_t)((pte_value >> 24) & 0xFF));
    nd500_bus_write8(cpu->machine, physical_addr + 1, (uint8_t)((pte_value >> 16) & 0xFF));
    nd500_bus_write8(cpu->machine, physical_addr + 2, (uint8_t)((pte_value >> 8) & 0xFF));
    nd500_bus_write8(cpu->machine, physical_addr + 3, (uint8_t)(pte_value & 0xFF));
}

// =======================================================
// CACHE CONTROL
// =======================================================

/**
 * DCTSB - Data Cache TSB Clear
 * Clear data cache Translation Storage Buffer
 * Must be called after modifying PTEs, PST, or PCB capabilities
 */
void nd500_mmu_clear_data_cache_tsb(Nd500Cpu* cpu) {
    /* In a full implementation, this would clear TLB entries */
    /* For now, it's a no-op since we don't cache translations */
    if (cpu) {
        if (!nd500_quiet) printf("ND-500: DCTSB - Data cache TSB cleared\n");
    }
}

/**
 * PCTSB - Program Cache TSB Clear
 * Clear program (instruction) cache Translation Storage Buffer
 * Must be called after modifying code
 */
void nd500_mmu_clear_program_cache_tsb(Nd500Cpu* cpu) {
    /* In a full implementation, this would clear instruction TLB */
    if (cpu) {
        if (!nd500_quiet) printf("ND-500: PCTSB - Program cache TSB cleared\n");
    }
}

// =======================================================
// MMU TABLE STATE SNAPSHOT (for nested UECOM runs)
// =======================================================

/* Snapshot/restore of the C-side MMU tables (cpu->mmu->pst + cpu->mmu->pcb_table), mirroring
 * nd500_segment_alloc_state_save/_restore. A nested 317B UECOM DOM load
 * overwrites PST entries and capabilities the CALLER's domain still
 * references; the caller's RAM/CPU snapshot alone does not cover these
 * tables, so without this the caller resumes with a wrong virtual-to-
 * physical translation (heap vars, THA vector, stack limits all read from
 * another domain's pages). See
 * docs/SINTRAN-SHELL-SPEC.md, "The NC-A06 stack-overflow trap after a compile (settled)". */

typedef struct {
    PhysicalSegmentTableEntry pst[MAX_PST];
    ProcessControlBlock       pcb[MAXDOM];
} MmuStateBlob;

void* nd500_mmu_state_save(Nd500Cpu* cpu) {
    if (!cpu || !cpu->mmu) return NULL;
    ensure_mmu_tables(cpu);
    if (!cpu->mmu->pst || !cpu->mmu->pcb_table) return NULL;
    MmuStateBlob* b = (MmuStateBlob*)malloc(sizeof(MmuStateBlob));
    if (!b) return NULL;
    memcpy(b->pst, cpu->mmu->pst, MAX_PST * sizeof(PhysicalSegmentTableEntry));
    memcpy(b->pcb, cpu->mmu->pcb_table, MAXDOM * sizeof(ProcessControlBlock));
    return b;
}

void nd500_mmu_state_restore(Nd500Cpu* cpu, void* blob) {
    if (!blob) return;
    if (!cpu || !cpu->mmu) { free(blob); return; }
    /* A nested UECOM run puts back a whole different PST + capability set;
     * every cached translation belongs to the other one. */
    mmu_flush(cpu);
    MmuStateBlob* b = (MmuStateBlob*)blob;
    if (cpu->mmu->pst)
        memcpy(cpu->mmu->pst, b->pst, MAX_PST * sizeof(PhysicalSegmentTableEntry));
    if (cpu->mmu->pcb_table)
        memcpy(cpu->mmu->pcb_table, b->pcb, MAXDOM * sizeof(ProcessControlBlock));
    free(blob);
}

void nd500_mmu_set_guest_table_policy(Nd500Cpu* cpu,
                                      int (*policy)(void *ctx, uint8_t domain, int segment),
                                      void *ctx) {
    if (!cpu) return;
    cpu->guest_table_policy = policy;
    cpu->guest_table_policy_ctx = ctx;
}

void nd500_mmu_declare_dit_base(Nd500Cpu* cpu, uint32_t base) {
    if (!cpu) return;
    cpu->DITBASE = base;
    cpu->dit_configured = 1;
}

int nd500_mmu_declare_process_segment(Nd500Cpu* cpu, uint32_t ps, uint32_t* out_base) {
    if (!cpu || !cpu->machine || cpu->PSTP == 0 || ps == 0 || ps >= MAX_PST) {
        return -1;
    }

    /* PST entry ps, read at the ND-5000's WORD width. ND-05.020.01 section 6.6:
     * "This register points to an element of the Physical Segment Table. The PST
     * element addresses the process segment of the process." */
    uint32_t cell = cpu->PSTP + ps * 4u;
    uint32_t raw  = ((uint32_t)nd500_bus_read8(cpu->machine, cell)     << 24)
                  | ((uint32_t)nd500_bus_read8(cpu->machine, cell + 1) << 16)
                  | ((uint32_t)nd500_bus_read8(cpu->machine, cell + 2) << 8)
                  |  (uint32_t)nd500_bus_read8(cpu->machine, cell + 3);
    if (raw == 0) {
        return -1;
    }

    uint8_t  mode = (uint8_t)(raw >> 30);
    uint32_t pfn  = raw & 0x3FFFFFFFu;
    uint32_t base;

    /* ND-05.020.01 chapter 11, nanostate PSCAPT: "The indexing for this physical
     * segment has two levels. This is not allowed for a process segment." So
     * DIRECT and SINGLE resolve and DOUBLE is refused rather than walked. */
    if (mode == PS_AZI) {
        base = pfn << PGSHIFT;
    } else if (mode == PS_ASI) {
        /* One index level. The capability a process needs lies in the first page
         * of the process segment - CED*256 + 64 + segment*2 is at most 0xFF7F for
         * 256 domains, and a domain number that large has no capability table -
         * so entry 0 of the index page is the one that matters here. */
        PageTableEntry pte = nd500_mmu_read_pte(cpu, pfn << PGSHIFT);
        if (!pte.valid) {
            return -1;
        }
        base = pte.physical_pfn << PGSHIFT;
    } else {
        return -1;
    }

    cpu->DITBASE = base;
    cpu->dit_configured = 1;
    if (out_base) { *out_base = base; }
    return 0;
}
