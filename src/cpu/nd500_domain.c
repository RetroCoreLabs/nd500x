/*
 * nd500_domain.c - domain system: the starting domain and the domain numbers in use
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include "nd500_domain.h"
#include "nd500_mmu.h"
#include "cpu_protos.h"
#include "../machine/machine_protos.h"
#include <stdio.h>
#include <string.h>

/*
 * What is left of the domain system here: the domain a CPU starts in, and which domain
 * numbers are in use. A call into another domain goes through an indirect segment
 * (nd500_indirect.c); the per-domain table the machine reads (DIT, 256 bytes a domain at
 * DITBASE: capabilities, trap state, TOS/LL/HL/THA) is read in cpu.c (the NDIX DIT accessors)
 * and nd500_mmu.c. Twenty-one functions that worked on a 16-byte-a-domain table no code
 * called, and that would have written over the 256-byte table if called, were removed on
 * the owner's decision of 2026-12-03 (nd-lang BUGS.md P30).
 */

// =======================================================
// DOMAIN SYSTEM INITIALIZATION
// =======================================================

/**
 * Initialize domain system
 * Sets initial domain to 0 (kernel domain)
 */
void nd500_domain_init(Nd500Cpu* cpu) {
    if (!cpu) return;

    /* Start in domain 0 (kernel) */
    cpu->CED = KERNEL_DOMAIN;  /* Current Executing Domain */
    cpu->CAD = KERNEL_DOMAIN;  /* Current Alternative Domain */
}

// =====================================================
// DOMAIN ALLOCATION (like C# AllocateDomain/FreeDomain)
// =====================================================

/**
 * Allocate a free domain number (1-255)
 * Domain 0 is reserved for kernel.
 *
 * @param cpu CPU structure
 * @return Allocated domain number (1-255), or -1 if no free domains
 */
int nd500_domain_allocate(Nd500Cpu* cpu) {
    if (!cpu) return -1;

    /* Ensure domain 0 is always marked as in use (kernel) */
    cpu->domains_in_use[0] = 1;

    /* Search domains 1-255 (skip 0 = kernel) */
    for (int domain = 1; domain < MAX_DOMAINS; domain++) {
        if (!cpu->domains_in_use[domain]) {
            cpu->domains_in_use[domain] = 1;
            if (!nd500_quiet) printf("ND-500: Allocated domain %d\n", domain);
            return domain;
        }
    }

    fprintf(stderr, "ND-500: No free domains available (all 255 user domains in use)\n");
    return -1;
}

/**
 * Free a domain for reuse
 *
 * @param cpu CPU structure
 * @param domain Domain number to free (1-255)
 */
void nd500_domain_free(Nd500Cpu* cpu, uint8_t domain) {
    if (!cpu) return;

    if (domain == 0) {
        fprintf(stderr, "ND-500: Cannot free domain 0 (kernel)\n");
        return;
    }

    /* domain is 8-bit and MAX_DOMAINS is 256, so every value 1..255 is a valid number. */
    _Static_assert(MAX_DOMAINS == 256, "an 8-bit domain number covers every domain");

    cpu->domains_in_use[domain] = 0;
    if (!nd500_quiet) printf("ND-500: Freed domain %d\n", domain);
}
