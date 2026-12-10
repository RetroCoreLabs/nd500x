/*
 * io.c - machine init, byte-addressed memory bus and the PTE write-watch diagnostic
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "machine_protos.h"
#include "breakpoints.h"
#include "../cpu/nd500_mmu.h"
#include "../cpu/nd500_phys_alloc.h"
#include "../cpu/nd500_page_bits.h"
#include "../cpu/nd500_tlb.h"
#include "../cpu/nd500_mon_sintran.h"   /* SINTRAN MON seam - no ndmonlib here */
#include "nd500_settings.h"   /* emulator knobs, as plain fields */
#include "../ndbus/ndbus_pool.h" /* ndbus_pool_r8 / _w8 - the relaxed-atomic rule */

/* ------------------------------------------------------------------ *
 * PTE write-watch (env ND500X_PTEWATCH). Diagnostic only: logs every
 * physical write that either (a) targets the watched L2 page-table page
 * [ND500X_PTEWATCH_PAGE, default 0x48A000, one 2KB page] or (b) carries the
 * watched page-frame number in its low 30 bits [ND500X_PTEWATCH_PFN, default
 * 0x091d]. Used to find WHERE the NDIX kernel's user-stack PTE write actually
 * lands vs the emulator's PST-derived L2 slot. Physical addresses only.
 * ------------------------------------------------------------------ */
static int      ptewatch_on   = -1;
static uint32_t ptewatch_page = 0x48A000u;
static uint32_t ptewatch_page2 = 0xFFFFFFFFu;   /* second watched page (optional) */
static uint32_t ptewatch_pfn  = 0x091du;
static unsigned long ptewatch_seq = 0;
/* A window of LOGICAL addresses, watched independently of ptewatch_on: a
 * physical watch cannot be aimed at a guest variable whose physical home the
 * run decides, and this one can. */
static uint32_t vwatch_base = 0;
static uint32_t vwatch_len  = 0;
static void ptewatch_init(void) {
    if (ptewatch_on >= 0) return;
    const Nd500Settings* cfg = nd500_settings();
    ptewatch_on = cfg->ptewatch;
    vwatch_base = cfg->vwatch_base;
    vwatch_len  = cfg->vwatch_len;
    if (cfg->ptewatch_page)  ptewatch_page  = cfg->ptewatch_page;
    if (cfg->ptewatch_page2) ptewatch_page2 = cfg->ptewatch_page2;
    if (cfg->ptewatch_pfn)   ptewatch_pfn   = cfg->ptewatch_pfn;
}
static int ptewatch_in_page(uint32_t addr) {
    if (addr >= ptewatch_page && addr < ptewatch_page + 0x800u) return 1;
    if (ptewatch_page2 != 0xFFFFFFFFu && addr >= ptewatch_page2 && addr < ptewatch_page2 + 0x800u) return 2;
    return 0;
}
/* PC-aware write watch: logs any CPU write (any width) to a watched page, with
 * the instruction PC and a global ordering sequence number, so the timeline of
 * writes to two page-table entries can be compared in a single run. */
void nd500_ptewatch_wr(uint32_t pc, uint32_t vaddr, uint32_t paddr, uint32_t value, int size) {
    ptewatch_init();
    if (vwatch_len != 0 && vaddr >= vwatch_base && vaddr < vwatch_base + vwatch_len) {
        fprintf(stderr, "[VWATCH #%lu] PC=0x%08X w%d vaddr=0x%08X paddr=0x%08X value=0x%08X\n",
                ptewatch_seq++, pc, size, vaddr, paddr, value);
    }
    if (!ptewatch_on) return;
    int p = ptewatch_in_page(paddr);
    int has_pfn = ((value & 0x3FFFFFFFu) == ptewatch_pfn);
    if (p || has_pfn)
        fprintf(stderr, "[PTEWR #%lu] PC=0x%08X w%d vaddr=0x%08X paddr=0x%08X value=0x%08X%s%s\n",
                ptewatch_seq++, pc, size, vaddr, paddr, value,
                p == 1 ? " [PG1]" : p == 2 ? " [PG2]" : "", has_pfn ? " [PFN]" : "");
}
static void nd500_ptewatch32(uint32_t addr, uint32_t val) {
    ptewatch_init();
    if (!ptewatch_on) return;
    int in_page = (addr >= ptewatch_page && addr < ptewatch_page + 0x800u);
    int has_pfn = ((val & 0x3FFFFFFFu) == ptewatch_pfn);
    if (in_page || has_pfn)
        fprintf(stderr, "[PTEWATCH] w32 phys=0x%08X val=0x%08X%s%s\n", addr, val,
                in_page ? " [L2-PAGE]" : "", has_pfn ? " [PFN]" : "");
}
static void nd500_ptewatch8(uint32_t addr, uint8_t val) {
    ptewatch_init();
    if (!ptewatch_on) return;
    if (addr >= ptewatch_page && addr < ptewatch_page + 0x800u)
        fprintf(stderr, "[PTEWATCH] w8  phys=0x%08X val=0x%02X [L2-PAGE]\n", addr, val);
}
/* CPU-store-level watch: called from nd500_write_memory_32 with the full
 * virtual addr, translated physical addr, and 32-bit value. */
void nd500_ptewatch_store(uint32_t vaddr, uint32_t paddr, uint32_t value) {
    ptewatch_init();
    if (!ptewatch_on) return;
    int in_page = (paddr >= ptewatch_page && paddr < ptewatch_page + 0x800u);
    int has_pfn = ((value & 0x3FFFFFFFu) == ptewatch_pfn);
    if (in_page || has_pfn)
        fprintf(stderr, "[PTEWATCH] store vaddr=0x%08X paddr=0x%08X value=0x%08X%s%s\n",
                vaddr, paddr, value, in_page ? " [L2-PAGE]" : "", has_pfn ? " [PFN]" : "");
}
void nd500_ptewatch_read(uint32_t vaddr, uint32_t paddr, uint32_t value) {
    ptewatch_init();
    if (!ptewatch_on) return;
    if ((value & 0x3FFFFFFFu) == ptewatch_pfn)
        fprintf(stderr, "[PTEWATCH] READ  vaddr=0x%08X paddr=0x%08X value=0x%08X [PFN]\n",
                vaddr, paddr, value);
}

/* Convert stop reason enum to string */
const char* nd500_stop_reason_str(StopReason reason) {
    switch (reason) {
        case STOP_NONE:                     return "none";
        case STOP_USER_REQUESTED:           return "user requested";
        case STOP_BREAKPOINT:               return "breakpoint";
        case STOP_STEP:                     return "step";
        case STOP_WATCHPOINT_READ:          return "watchpoint (read)";
        case STOP_WATCHPOINT_WRITE:         return "watchpoint (write)";
        case STOP_WATCHPOINT_REGISTER:      return "watchpoint (register)";
        case STOP_TRAP_PAGE_FAULT:          return "page fault";
        case STOP_TRAP_PROTECTION_VIOLATION: return "protection violation";
        case STOP_TRAP_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case STOP_TRAP_ILLEGAL_OPERAND:     return "illegal operand";
        case STOP_TRAP_DIVIDE_BY_ZERO:      return "divide by zero";
        case STOP_TRAP_FLOATING_OVERFLOW:   return "floating overflow";
        case STOP_TRAP_FLOATING_UNDERFLOW:  return "floating underflow";
        case STOP_TRAP_INVALID_OPERATION:   return "invalid floating operation";
        case STOP_TRAP_STACK_OVERFLOW:      return "stack overflow";
        case STOP_TRAP_STACK_UNDERFLOW:     return "stack underflow";
        case STOP_TRAP_INTEGER_OVERFLOW:    return "integer overflow";
        case STOP_TRAP_OTHER:               return "trap";
        case STOP_INVALID_INSTRUCTION_00:   return "invalid instruction 0x00";
        case STOP_MON_HALT:                 return "MON halt";
        case STOP_MON_UNIMPLEMENTED:        return "unimplemented MON";
        case STOP_WAIT_INPUT:               return "waiting for input";
        case STOP_FAULTS_WITHOUT_END:       return "faults without end";
        case STOP_INSTRUCTION_NOT_BUILT:    return "instruction not built";
        default:                            return "unknown";
    }
}

void nd500_machine_init(Nd500Machine* m, uint32_t mem_size) {
    if (!m) return;
    memset(m, 0, sizeof(*m));  /* Zero all fields first */
    m->memory_size = mem_size;
    m->memory = (uint8_t*)calloc(1, mem_size);
    m->owns_memory = 1;        /* this machine allocated it, so it frees it */
    m->share = nd500_memory_share_new();
    m->owns_share = 1;
    m->run_flag = 0;
    m->stop_reason = STOP_NONE;
    m->stop_addr = 0;
    m->stop_data = 0;
    m->mmu_enabled = 0;  /* MMU starts disabled */

    /* Initialize breakpoint manager */
    nd500_cpu_lock_init(m);
    m->bp_mgr = (BreakpointManager*)calloc(1, sizeof(BreakpointManager));
    if (m->bp_mgr) {
        bp_mgr_init(m->bp_mgr);
    }
}

/*
 * A machine that runs out of memory it does not own - the shared MFbus pool.
 *
 * The ND-5000 has no private RAM: it executes out of the pool, and so does
 * every other ND-5000 on the bus (ND-05.020.01 T40). So the machine is given
 * the pool's bytes rather than a copy, and nd500_machine_free() leaves them
 * alone - freeing them would pull the memory out from under every other CPU and
 * out from under the ND-100's MPM-5 window.
 *
 * `memory` is the pool's base. ND-500 physical address 0 is pool offset 0; where
 * that lands in ND-100 physical memory is the bank table's business, not this
 * machine's.
 */
void nd500_machine_init_shared(Nd500Machine* m, uint8_t* memory, uint32_t mem_size,
                               Nd500MemoryShare* share) {
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->memory_size = mem_size;
    m->memory = memory;
    m->owns_memory = 0;        /* borrowed - do NOT free */
    m->share = share;
    m->run_flag = 0;
    m->stop_reason = STOP_NONE;
    m->mmu_enabled = 0;

    nd500_cpu_lock_init(m);
    m->bp_mgr = (BreakpointManager*)calloc(1, sizeof(BreakpointManager));
    if (m->bp_mgr) {
        bp_mgr_init(m->bp_mgr);
    }
}

void nd500_machine_free(Nd500Machine* m) {
    if (!m) return;
    /* Release the CPU's translation cache and take it out of the shootdown
     * registry FIRST. A CPU left registered after its memory is gone would be
     * handed a shootdown through a freed pointer the next time any other CPU
     * edited a page table - which, with one CPU, never happens, and with two
     * happens at a moment that has nothing to do with this teardown. */
    if (m->cpu) nd500_cpu_free(m->cpu);
    nd500_phys_alloc_reset(m);   /* drop the page-ownership map */
    {
        /* Did this run reach the swap path at all? NDIX calls rpgu/rwip only
         * from the pageout daemon and dirty(), so all-zero counts mean it
         * never paged - see ND500X_MEMTOP in nd500_fecall.c for the knob that
         * makes it. */
        if (nd500_settings()->pgudbg) nd500_page_bits_report(m);
    }
    {
        /* How much physical memory did the emulator itself take? Demand
         * segments grow on fault, so the answer is not the initial
         * allocation - and it decides how much must be withheld from a guest
         * that does its own allocation over the same range. */
        if (nd500_settings()->physdbg) nd500_phys_alloc_report(m);
    }
    nd500_segment_alloc_reset(m);
    nd500_page_bits_reset(m);    /* drop the PGU/WIP bitmaps */
    /* Only memory this machine allocated. A shared pool belongs to whoever
     * created it and outlives every CPU that ran out of it. */
    if (m->owns_memory) {
        free(m->memory);
    }
    if (m->owns_share) {
        nd500_memory_share_release(m->share);
    }
    m->share = NULL;
    m->memory = NULL;
    m->memory_size = 0;
    m->run_flag = 0;

    nd500_cpu_lock_free(m);

    /* Free breakpoint manager */
    if (m->bp_mgr) {
        free(m->bp_mgr);
        m->bp_mgr = NULL;
    }
}

static inline int in_range(Nd500Machine* m, uint32_t addr, uint32_t size) {
    return m && m->memory && (addr + size) <= m->memory_size;
}

/* wp_should_break_on_{read,write} walk mgr->watchpoints[] and return false
 * immediately when wp_count is 0 - which is every access of a normal run, since
 * watchpoints only exist while someone is debugging. Testing wp_count here is
 * exactly equivalent (an empty loop cannot match) but keeps it a load and a
 * branch instead of a cross-translation-unit call on every single byte of
 * memory traffic. */
static inline int wp_any(Nd500Machine* m) {
    return m->bp_mgr && m->bp_mgr->wp_count > 0;
}

uint8_t nd500_bus_read8(Nd500Machine* m, uint32_t addr) {
    /*
     * NOTE: MMU translation for CPU-initiated accesses should happen BEFORE
     * calling this function (in the CPU instruction implementations).
     * This function provides raw physical memory access used by:
     * - CPU after address translation
     * - MMU for reading PTEs (nd500_mmu_read_pte uses physical addresses)
     * - Debugger for direct memory inspection
     */

    if (!in_range(m, addr, 1)) return 0;

    /* Check watchpoints on read */
    if (wp_any(m) && wp_should_break_on_read(m->bp_mgr, addr)) {
        m->run_flag = 0;
        m->stop_reason = STOP_WATCHPOINT_READ;
        m->stop_addr = addr;
        printf("[STOP] Watchpoint read at 0x%08X\n", addr);
    }

    /* RELAXED ATOMIC, not a plain dereference.
     *
     * With several ND-5000s the memory behind this pointer is shared between
     * host threads, and C11 makes a plain access to it a data race - which lets
     * the compiler tear, fuse, duplicate or invent the access, whatever the
     * hardware would have done. ndbus_pool_r8 is the same __ATOMIC_RELAXED
     * builtin the pool uses, and on x86-64 and AArch64 it emits exactly the same
     * instruction as the dereference did: defined behaviour, identical machine
     * code, no lock. The rule and its reasoning are in ndbus_pool.h.
     *
     * Bulk paths - image load, DMA, memcpy - deliberately do NOT go through
     * this: no other CPU is looking at a range while a program image is being
     * loaded into it. */
    return ndbus_pool_r8(&m->memory[addr]);
}

/*
 * HOW A STORE REACHES THE MEMORY, per host thread.
 *
 * nd500_bus_write8 is where every physical-write watch and the translation-cache
 * shootdown live, so every store funnels through it byte by byte. Two things
 * need the final memory operation to be something other than "store this byte":
 *
 *  DEFER    bus_write16/32 on a naturally aligned address run the per-byte
 *           hooks and then make ONE host store of the whole word, because an
 *           aligned word is one memory cycle on the real MPM and a
 *           test-and-set's exchange must not be able to land between its bytes.
 *
 *  EXCHANGE the TSET instruction: the store becomes an atomic exchange and the
 *           old contents are collected, high byte first, for the instruction to
 *           set its status bits from. See nd500_bus_exchange_begin().
 *
 * Thread-local: each CPU runs on its own host thread and the mode belongs to the
 * instruction that thread is executing.
 */
enum { BUS_STORE_NORMAL = 0, BUS_STORE_DEFER = 1, BUS_STORE_EXCHANGE = 2 };
static _Thread_local int      t_store_mode = BUS_STORE_NORMAL;
static _Thread_local uint64_t t_xchg_old   = 0;   /* old contents, big-endian accumulate */
static _Thread_local unsigned t_xchg_bytes = 0;   /* how many bytes were exchanged */

void nd500_bus_exchange_begin(void) {
    t_store_mode = BUS_STORE_EXCHANGE;
    t_xchg_old   = 0;
    t_xchg_bytes = 0;
}

/* Ends exchange mode. Returns how many bytes the stores since _begin exchanged
 * (0 when the store never reached memory - a fault, or an address outside it)
 * and their previous contents in *old. */
unsigned nd500_bus_exchange_end(uint64_t* old) {
    t_store_mode = BUS_STORE_NORMAL;
    if (old) *old = t_xchg_old;
    return t_xchg_bytes;
}

void nd500_bus_write8(Nd500Machine* m, uint32_t addr, uint8_t val) {
    /* ND500X_FRAMEWATCH=<hex page base>: log every physical write into that
     * 2KB page, with the CPU PC. Written to find WHO zeroes a text frame
     * after its pagein DMA has already filled it. */
    {
        static int fw_init = 0; static uint32_t fw_base = 0; static unsigned fw_n = 0;
        if (!fw_init) { fw_init = 1; fw_base = nd500_settings()->framewatch; }
        if (fw_base && addr >= fw_base && addr < fw_base + 2048 && val == 0 && fw_n < 4000) {
            Nd500Cpu* c = m ? m->cpu : 0;
            fw_n++;
            fprintf(stderr, "[FRAMEWATCH] phys 0x%08X <- 0x%02X  PC=0x%08X CED=%u\n",
                    addr, val, c ? c->PC : 0, c ? c->CED : 0);
        }
    }

    /* ND500X_PWATCH=<hex phys addr>[:<len>]: log EVERY physical byte write in
     * that range, whatever the source (CPU store through any window, MMU, DMA
     * that funnels through the bus). Unlike FRAMEWATCH this does not filter on
     * value, so it catches a partial overwrite of a live word. */
    {
        static int pw_init = 0; static uint32_t pw_base = 0, pw_len = 0; static unsigned pw_n = 0;
        if (!pw_init) { pw_init = 1;
                        pw_base = nd500_settings()->pwatch_base;
                        pw_len  = nd500_settings()->pwatch_len; }
        if (pw_len && addr >= pw_base && addr < pw_base + pw_len && pw_n < 4000) {
            Nd500Cpu* c = m ? m->cpu : 0;
            pw_n++;
            fprintf(stderr, "[PWATCH] phys 0x%08X <- 0x%02X (was 0x%02X)  PC=0x%08X CED=%u B=0x%08X\n",
                    addr, val, in_range(m, addr, 1) ? ndbus_pool_r8(&m->memory[addr]) : 0xFF,
                    c ? c->PC : 0, c ? c->CED : 0, c ? c->B : 0);
        }
    }

    /*
     * NOTE: MMU translation for CPU-initiated accesses should happen BEFORE
     * calling this function (in the CPU instruction implementations).
     * This function provides raw physical memory access used by:
     * - CPU after address translation
     * - MMU for writing PTEs (if needed)
     * - Debugger for direct memory modification
     */

    if (!in_range(m, addr, 1)) {
        /* Out-of-range physical writes were dropped SILENTLY, which hid a
         * class of translation bugs (a bogus PTE sends a kernel store past
         * memory_size and the data just vanishes - reads then return 0).
         * Log the first few drops (env ND500X_DROPDBG). */
        static _Atomic int dropd = -1;
        if (dropd < 0) dropd = nd500_settings()->dropdbg;
        if (dropd) {
            static unsigned n = 0;
            if (n++ < 40)
                fprintf(stderr, "[DROP] w8 phys=0x%08X val=0x%02X beyond memory_size=0x%X\n",
                        addr, val, m ? m->memory_size : 0);
        }
        return;
    }

    /* If this store lands on a page some translation walk read a DIT entry,
     * PST entry or PTE out of, every cached translation may now be stale -
     * drop them all. This is what makes the translation cache correct without
     * trusting the guest to issue dctsb/pctsb. Every physical store in the
     * emulator reaches here, so there is no way around it. */
    nd500_tlb_on_phys_write(m->share, addr);

    /* DIT1DBG: watch writes to the domain-1 DIT (DITBASE=0x90000, +256..+512 =
     * domain-1 program+data capabilities). newproc must populate these when it
     * creates proc1/init; if NOTHING writes here, proc1 was never created (the
     * NDIX-boot 0x844 idle regression: proc1 never scheduled). Env-gated. */
    {
        static _Atomic int dit1 = -1;
        if (dit1 < 0) dit1 = nd500_settings()->dit1dbg;
        if (dit1 && addr >= 0x90100u && addr < 0x90200u && val != 0) {
            static unsigned n = 0;
            if (n++ < 128)
                fprintf(stderr, "[DIT1] NONZERO write DITBASE+dom1 off=0x%X (addr=0x%08X) = 0x%02X\n",
                        addr - 0x90000u, addr, val);
        }
    }

    /* L2WATCH: watch writes to the init process's data/stack L2 page-table pages
     * (PST[47] data L2 @0x489000, seg-1 stack L2 @0x48A000) - to see whether/where
     * the guest kernel installs the data-page-0 ("/etc/init") and stack PTEs that
     * the seg-30/_Udata (0xF0000000) and seg-1 (0x08000014) walks read as empty. */
    {
        static _Atomic int l2w = -1;
        if (l2w < 0) l2w = nd500_settings()->l2watch;
        if (l2w && ((addr >= 0x489000u && addr < 0x489020u) || (addr >= 0x48A000u && addr < 0x48A020u))) {
            /* Zero-clears are noise (the 2KB page wipe): sample the first few.
             * NONZERO writes are the PTE installs we hunt: log them all. */
            static unsigned nz = 0, z = 0;
            if (val != 0) {
                if (nz++ < 200)
                    fprintf(stderr, "[L2WATCH] NONZERO write phys=0x%08X = 0x%02X\n", addr, val);
            } else if (z++ < 8) {
                fprintf(stderr, "[L2WATCH] zero write phys=0x%08X\n", addr);
            }
        }
    }

    /* Check watchpoints on write */
    if (wp_any(m) && wp_should_break_on_write(m->bp_mgr, addr, val)) {
        m->run_flag = 0;
        m->stop_reason = STOP_WATCHPOINT_WRITE;
        m->stop_addr = addr;
        m->stop_data = val;
        printf("[STOP] Watchpoint write at 0x%08X (val=0x%02X)\n", addr, val);
    }

    nd500_ptewatch8(addr, val);
    /* DCODEDBG (env ND500X_DCODEDBG): detect the "/etc" byte sequence being
     * written to CONSECUTIVE physical addresses through ANY path (CPU store,
     * word/halfword funnel, fecall DMA) - finds where init's dcode
     * ("/etc/init") physically lands during the boot. */
    {
        static _Atomic int dcd = -1;
        if (dcd < 0) dcd = nd500_settings()->dcodedbg;
        if (dcd) {
            static uint32_t match_addr = 0; static int match_len = 0;
            static const uint8_t pat[4] = { 0x2F, 0x65, 0x74, 0x63 }; /* "/etc" */
            if (val == pat[match_len] && (match_len == 0 || addr == match_addr + 1)) {
                match_addr = addr; match_len++;
                if (match_len == 4) {
                    static unsigned hits = 0;
                    if (hits++ < 40)
                        fprintf(stderr, "[DCODEDBG] \"/etc\" written ending at phys=0x%08X\n", addr);
                    match_len = 0;
                }
            } else {
                match_len = (val == pat[0]) ? 1 : 0;
                match_addr = addr;
            }
        }
    }
    /* Caller-capture for the specific Usrptmap[7] corruption byte (env
     * ND500X_PTECATCH=<hexaddr>): print the C return address of whoever writes
     * this exact physical byte, so a non-CPU (emulator-internal) writer can be
     * identified and resolved with addr2line. */
    {
        static _Atomic long catch_addr = -2;
        if (catch_addr == -2) catch_addr = nd500_settings()->ptecatch;
        if (catch_addr >= 0 && addr == (uint32_t)catch_addr) {
            long delta = (char*)__builtin_return_address(0) - (char*)&nd500_bus_write8;
            fprintf(stderr, "[PTECATCH] write phys=0x%08X val=0x%02X ret=%p delta_from_bus_write8=0x%lx\n",
                    addr, val, __builtin_return_address(0), delta);
        }
    }
    if (t_store_mode == BUS_STORE_NORMAL) {
        ndbus_pool_w8(&m->memory[addr], val);
    } else if (t_store_mode == BUS_STORE_EXCHANGE) {
        t_xchg_old = (t_xchg_old << 8) | ndbus_pool_x8(&m->memory[addr], val);
        t_xchg_bytes++;
    }
    /* BUS_STORE_DEFER: the caller makes the one store of the whole word. */
}

uint16_t nd500_bus_read16(Nd500Machine* m, uint32_t addr) {
    uint16_t v = 0;
    if (!in_range(m, addr, 2)) return 0;
    /* Built out of the byte accessors, and it MAY TEAR - which is correct. The
     * ND-500 is byte-addressed, so a multi-byte reference can land unaligned,
     * and the real MPM is 32 bits wide with interleave (ND-10.004.01 T21-T22):
     * an unaligned reference is more than one memory cycle there too, and
     * another port can land between them. A lock here would be LESS faithful. */
    v = ((uint16_t)ndbus_pool_r8(&m->memory[addr]) << 8) |
        (uint16_t)ndbus_pool_r8(&m->memory[addr + 1]);
    return v;
}

void nd500_bus_write16(Nd500Machine* m, uint32_t addr, uint16_t val) {
    if (!in_range(m, addr, 2)) return;
    /* Funnel through bus_write8 so the physical write-watches (L2WATCH,
     * ptewatch, PTECATCH, debugger watchpoints) see EVERY physical store,
     * including the cpu_instr.c mmu_write16 path and fecall DMA which
     * previously bypassed them. Byte order identical (big-endian). */
    if (ndbus_pool_aligned(&m->memory[addr], 2u)) {
        /* One memory cycle: hooks per byte, then one store (or one exchange). */
        int mode = t_store_mode;
        t_store_mode = BUS_STORE_DEFER;
        nd500_bus_write8(m, addr,     (uint8_t)((val >> 8) & 0xFF));
        nd500_bus_write8(m, addr + 1, (uint8_t)(val & 0xFF));
        t_store_mode = mode;
        if (mode == BUS_STORE_EXCHANGE) {
            t_xchg_old = (t_xchg_old << 16) | ndbus_pool_x16(&m->memory[addr], val);
            t_xchg_bytes += 2;
        } else if (mode == BUS_STORE_NORMAL) {
            ndbus_pool_w16(&m->memory[addr], val);
        }
        return;
    }
    nd500_bus_write8(m, addr,     (uint8_t)((val >> 8) & 0xFF));
    nd500_bus_write8(m, addr + 1, (uint8_t)(val & 0xFF));
}

uint32_t nd500_bus_read32(Nd500Machine* m, uint32_t addr) {
    uint32_t v = 0;
    if (!in_range(m, addr, 4)) return 0;
    v = ((uint32_t)ndbus_pool_r8(&m->memory[addr]) << 24) |
        ((uint32_t)ndbus_pool_r8(&m->memory[addr + 1]) << 16) |
        ((uint32_t)ndbus_pool_r8(&m->memory[addr + 2]) << 8) |
        (uint32_t)ndbus_pool_r8(&m->memory[addr + 3]);
    return v;
}

void nd500_bus_write32(Nd500Machine* m, uint32_t addr, uint32_t val) {
    if (!in_range(m, addr, 4)) return;
    nd500_ptewatch32(addr, val);
    /* Funnel through bus_write8 (see bus_write16) so all physical watches
     * cover this path too (mmu_write32 + DMA previously bypassed them). */
    if (ndbus_pool_aligned(&m->memory[addr], 4u)) {
        /* One memory cycle - see nd500_bus_write16. */
        int mode = t_store_mode;
        t_store_mode = BUS_STORE_DEFER;
        nd500_bus_write8(m, addr,     (uint8_t)((val >> 24) & 0xFF));
        nd500_bus_write8(m, addr + 1, (uint8_t)((val >> 16) & 0xFF));
        nd500_bus_write8(m, addr + 2, (uint8_t)((val >> 8) & 0xFF));
        nd500_bus_write8(m, addr + 3, (uint8_t)(val & 0xFF));
        t_store_mode = mode;
        if (mode == BUS_STORE_EXCHANGE) {
            t_xchg_old = (t_xchg_old << 32) | ndbus_pool_x32(&m->memory[addr], val);
            t_xchg_bytes += 4;
        } else if (mode == BUS_STORE_NORMAL) {
            ndbus_pool_w32(&m->memory[addr], val);
        }
        return;
    }
    nd500_bus_write8(m, addr,     (uint8_t)((val >> 24) & 0xFF));
    nd500_bus_write8(m, addr + 1, (uint8_t)((val >> 16) & 0xFF));
    nd500_bus_write8(m, addr + 2, (uint8_t)((val >> 8) & 0xFF));
    nd500_bus_write8(m, addr + 3, (uint8_t)(val & 0xFF));
}


