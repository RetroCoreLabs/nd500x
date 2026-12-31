/*
 * nd500_replaced_status.h - status bits that an instruction sets or resets
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#ifndef ND500_REPLACED_STATUS_H
#define ND500_REPLACED_STATUS_H

#include <stdint.h>

#include "nd500_instructions.h"

/**
 * @brief The ST1 bits that an instruction replaces (ND-05.009.4, 6.5.1 and 6.5.3.1).
 *
 * nd500_execute_decoded resets them before the instruction runs; the instruction
 * sets those that it finds.
 *
 * @param handler The instruction, as in g_instr_exec_table.
 * @return The bits, or 0 for an instruction that leaves the status alone.
 */
uint32_t nd500_replaced_status_of(InstrExecFunc handler);

#endif /* ND500_REPLACED_STATUS_H */
