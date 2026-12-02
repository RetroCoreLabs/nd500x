/*
 * nd500_dump.h - the CPU's part of the dump of a program that a fault ended
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * The file and its form are ndmonlib's (mon_dump.h, ndmonlib docs/dump-files.md);
 * nd500_run_execute makes the dump (docs/RUN-PROGRAM-LIBRARY.md).
 */
#ifndef ND500_DUMP_H
#define ND500_DUMP_H

#include "nd500_run.h"
#include <ndmon/mon_dump.h>

/* The MAP block. Version 2 (2026-12-02) has the 'F' entry; version 1 did not say what was on. */
#define ND500_DUMP_MAP_VERSION      2u
#define ND500_DUMP_MAP_PROGRAM_ON   1u /* the MMU of the program space (PMON) */
#define ND500_DUMP_MAP_DATA_ON      2u /* the MMU of the data space (DMON) */
#define ND500_DUMP_MAP_MACHINE_ON   4u /* Nd500Machine.mmu_enabled */
#define ND500_DUMP_MAP_GUEST_TABLES 8u /* a domain information table in memory was declared */

/**
 * @brief Give the dump the registers, the frames, the last addresses, the tables and the memory of
 *        the program that has just stopped.
 *
 * On the thread that ran the CPU, with the CPU lock held and before nd500_run_release. Makes no
 * ndmonlib call that touches a session.
 *
 * @param d    The dump.
 * @param cpu  The CPU, standing where the program stopped.
 * @param res  The run's result: end, steps and text are used.
 */
void nd500_dump_cpu(MonDump *d, Nd500Cpu *cpu, const Nd500RunResult *res);

#endif /* ND500_DUMP_H */
