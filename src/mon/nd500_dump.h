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
