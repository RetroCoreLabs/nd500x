/*
 * nd500_domain.h - domain system: the starting domain and the domain numbers in use
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#ifndef ND500_DOMAIN_H
#define ND500_DOMAIN_H
#include <stdint.h>

/*
 * The domain a CPU starts in (CED and CAD, the current executing and alternative domain) and
 * which domain numbers are in use. A call into another domain goes through an indirect segment
 * (nd500_indirect.c); the per-domain table the machine reads, the DIT (256 bytes a domain at
 * DITBASE, ND-05.009.4 section 4.2.3.3 Table 6), is read in cpu.c (the NDIX DIT accessors) and
 * nd500_mmu.c. The functions and the 16-byte-a-domain DIT and PCB layout that used to be
 * declared here had no caller and described a table the machine does not have; they were
 * removed on the owner's decision of 2026-12-03 (nd-lang BUGS.md P30).
 */

// =======================================================
// DOMAIN CONSTANTS
// =======================================================

#define KERNEL_DOMAIN       0           /* Domain 0 is always kernel */
#define MAX_DOMAINS         256         /* Maximum domains per process */

// Forward declaration of CPU type
typedef struct Nd500Cpu Nd500Cpu;

// =======================================================
// DOMAIN FUNCTION DECLARATIONS
// =======================================================

/* CED and CAD to domain 0 */
void nd500_domain_init(Nd500Cpu* cpu);

/* Domain numbers in use (like C# AllocateDomain/FreeDomain) */
int nd500_domain_allocate(Nd500Cpu* cpu);    /* Returns domain 1-255, or -1 if none free */
void nd500_domain_free(Nd500Cpu* cpu, uint8_t domain);

#endif /* ND500_DOMAIN_H */
