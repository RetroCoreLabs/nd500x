/*
 * nd500_dump_load.h - the dump of an ended program read into a machine, for the debugger
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * The file is ndmonlib's (mon_dump.h, docs/dump-files.md); nd500_dump.c writes the CPU's part.
 */
#ifndef ND500_DUMP_LOAD_H
#define ND500_DUMP_LOAD_H

#include <stddef.h>
#include <stdint.h>

#include "../cpu/cpu_protos.h"
#include "../machine/machine_protos.h"

/* What nd500_dump_load gives; nd500_dump_unload takes it back. */
typedef struct Nd500LoadedDump
{
    char text[8192];    /* why the program ended, one line or several */
    char program[64];   /* its name */
    int cut;            /* not all of its memory is here (the size limit) */
    uint32_t pages;     /* physical pages in `here` */
    uint8_t *here;      /* a bit for every physical page the dump holds */
} Nd500LoadedDump;

/**
 * @brief Read a dump into a machine that has been started and has run nothing
 *        (nd500_run_machine_start): memory, tables, MMU switches, registers; P is the instruction
 *        that failed.
 *
 * @param path    The host path of the file.
 * @param m       The machine, its CPU linked.
 * @param out     What was read.
 * @param why     Filled when it is refused.
 * @param why_max Its size.
 * @return 0, or -1 (why; the machine may hold a part of the dump and is to be ended).
 */
int nd500_dump_load(const char *path, Nd500Machine *m, Nd500LoadedDump *out, char *why,
                    size_t why_max);

/**
 * @brief Give back what nd500_dump_load allocated.
 * @param d May be empty.
 */
void nd500_dump_unload(Nd500LoadedDump *d);

/**
 * @brief Whether the dump holds a physical page.
 * @param dump          An Nd500LoadedDump (the form nd500_dap_add_dump takes).
 * @param physical_page Page number, 2,048 bytes each.
 * @return 1 or 0.
 */
int nd500_dump_has_page(const void *dump, uint32_t physical_page);

#endif /* ND500_DUMP_LOAD_H */
