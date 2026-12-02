/*
 * nd500_tlb.c - translation cache (TSB / TLB): storage and invalidation
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Deliberately its OWN translation unit with no dependency beyond stdlib:
 * nd500_phys_alloc.c, machine_loader.c and debug_api.c all need to flush, and
 * if the flush lived in nd500_mmu.c every target that links libnd500_cpu
 * would drag that object - and its debug_api references - in with it.
 *
 * The design, and why this is safe, is documented in nd500_tlb.h.
 */
#include "nd500_tlb.h"
#include <stdlib.h>
#include <stdio.h>
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/* Counted in every cache together, and only with ND500X_TLBSTAT. */
unsigned long long g_tlb_hits, g_tlb_misses, g_tlb_flushes;

/* Defined at the bottom of this file but called from tlb_init_once() above it.
 * GCC 11 let the implicit declaration slide with a warning; GCC 14 and later
 * make it a hard error, so say it properly. */
void nd500_mmu_tlb_stat_install(void);

static void share_lock(Nd500MemoryShare *s) {
    while (__atomic_exchange_n(&s->busy, 1, __ATOMIC_ACQUIRE)) { }
}
static void share_unlock(Nd500MemoryShare *s) {
    __atomic_store_n(&s->busy, 0, __ATOMIC_RELEASE);
}

Nd500MemoryShare *nd500_memory_share_new(void) {
    Nd500MemoryShare *s = (Nd500MemoryShare *)calloc(1, sizeof(*s));
    if (s != NULL) s->owned = 1;
    return s;
}

/* Frees the record when nobody uses it any more. Called with the lock held, gives it up. */
static void share_unlock_or_free(Nd500MemoryShare *s) {
    const bool last = !s->owned && s->count == 0;
    share_unlock(s);
    if (last) free(s);
}

void nd500_memory_share_release(Nd500MemoryShare *share) {
    if (share == NULL) return;
    share_lock(share);
    share->owned = 0;
    share_unlock_or_free(share);
}

/* Recompute the hot-path gate: non-zero while any cache of the memory is on. Lock held. */
static void tlb_recount_active(Nd500MemoryShare *s) {
    int active = 0;
    for (int i = 0; i < s->count; i++)
        if (s->tlbs[i]->on)
            active = 1;
    __atomic_store_n(&s->active, active, __ATOMIC_RELAXED);
}

bool nd500_tlb_register(Nd500MemoryShare *share, Nd500Tlb *tlb) {
    if (share == NULL || tlb == NULL) return false;
    share_lock(share);
    for (int i = 0; i < share->count; i++) {
        if (share->tlbs[i] == tlb) {                    /* already attached */
            share_unlock(share);
            return true;
        }
    }
    if (share->count >= ND500_TLB_MAX_CPUS) {
        share_unlock(share);
        /* Refused, not dropped silently: a CPU that is not in the registry
         * never receives a shootdown and would run on stale translations
         * forever, which shows up as impossible memory contents much later. */
        fprintf(stderr, "ND-500: TLB registry full (%d CPUs on one memory) - CPU not attached\n",
                ND500_TLB_MAX_CPUS);
        return false;
    }
    share->tlbs[share->count++] = tlb;
    tlb->share = share;
    tlb_recount_active(share);
    share_unlock(share);
    return true;
}

void nd500_tlb_unregister(Nd500Tlb *tlb) {
    Nd500MemoryShare *s = tlb ? tlb->share : NULL;
    if (s == NULL) return;
    share_lock(s);
    for (int i = 0; i < s->count; i++) {
        if (s->tlbs[i] != tlb) continue;
        for (int j = i; j < s->count - 1; j++)
            s->tlbs[j] = s->tlbs[j + 1];
        s->tlbs[--s->count] = NULL;
        break;
    }
    tlb->share = NULL;
    tlb_recount_active(s);
    share_unlock_or_free(s);
}

void nd500_tlb_flush_one(Nd500Tlb *tlb) {
    if (tlb == NULL || !tlb->init) return;
    if (tlb->stat) __atomic_fetch_add(&g_tlb_flushes, 1u, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < ND500_TLB_SIZE; i++)
        tlb->entries[i].tag = ND500_TLB_EMPTY;
}

void nd500_mmu_tlb_flush(Nd500MemoryShare *share, Nd500Tlb *own) {
    nd500_tlb_flush_one(own);
    if (share == NULL) return;
    share_lock(share);
    for (int i = 0; i < share->count; i++)
        if (share->tlbs[i] != own)
            __atomic_store_n(&share->tlbs[i]->flush_pending, 1u, __ATOMIC_RELAXED);
    share_unlock(share);
}

void nd500_tlb_signal_flush(Nd500MemoryShare *share) {
    /* Set the flag in EVERY attached cache, INCLUDING the writer's own. The
     * writing CPU is just as capable of holding a translation it has now
     * invalidated as any other. Relaxed: the flag only has to arrive, and each
     * CPU re-reads it at the top of every instruction. */
    share_lock(share);
    for (int i = 0; i < share->count; i++)
        __atomic_store_n(&share->tlbs[i]->flush_pending, 1u, __ATOMIC_RELAXED);
    share_unlock(share);
}

void nd500_tlb_init_once(Nd500Tlb *tlb) {
    if (tlb == NULL || tlb->init) return;
    tlb->init = 1;
    for (uint32_t i = 0; i < ND500_TLB_SIZE; i++)
        tlb->entries[i].tag = ND500_TLB_EMPTY;
    tlb->on = nd500_settings()->tlb_enabled;
    tlb->stat = nd500_settings()->tlbstat;
    if (tlb->share != NULL) {
        share_lock(tlb->share);
        tlb_recount_active(tlb->share);
        share_unlock(tlb->share);
    }
    nd500_mmu_tlb_stat_install();
    if (!tlb->on)
        printf("ND-500: translation cache DISABLED (ND500X_NOTLB)\n");
}

/* ND500X_TLBSTAT=1: hit/miss/flush counts at exit. A translation cache that
 * is flushed constantly is worse than none, so this is the number that
 * decides whether the design works, not a guess about it. */
static void tlb_report(void) {
    if (!nd500_settings()->tlbstat) return;
    unsigned long long tot = g_tlb_hits + g_tlb_misses;
    fprintf(stderr, "[TLBSTAT] hits=%llu misses=%llu (%.1f%% hit) flushes=%llu\n",
            g_tlb_hits, g_tlb_misses,
            tot ? 100.0 * (double)g_tlb_hits / (double)tot : 0.0, g_tlb_flushes);
}
void nd500_mmu_tlb_stat_install(void) {
    static int done = 0;
    if (!__atomic_exchange_n(&done, 1, __ATOMIC_RELAXED)) atexit(tlb_report);
}
