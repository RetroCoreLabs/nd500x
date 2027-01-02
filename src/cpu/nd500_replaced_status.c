/*
 * nd500_replaced_status.c - status bits that an instruction sets or resets
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * ND-05.009.4, 6.5.1: "In the description of the instruction set, the effect on
 * the data status bits are listed with every instruction. Bits that are set, reset
 * or left unaffected are mentioned explicitly. All data status bits not mentioned
 * are reset." The data status bits are Z C S O IVO DZ FU FO BO (Table 7).
 *
 * 6.5.3.1 says the same of three trap conditions: IOV "is set/reset in all
 * instructions where a limit is given for the operand values", DR "at the end of
 * all string instructions", STU "at each return from a stack subroutine".
 *
 * A bit left on is more than a wrong status word: check_pending_traps takes a trap
 * for every enabled bit that is on, whichever instruction set it.
 *
 * An instruction that is not in the table resets nothing: chapter 13 and most of
 * chapters 15 and 16 say "Data status bits: Unaffected". ST1:= and SETE, CLTE,
 * OTE1:=, IF ST GO look at the old bits, so they do their part themselves
 * (instructions/MOVE/St1Set.c, instruction_helpers.c nd500_load_own_trap_enable).
 */

#include "nd500_replaced_status.h"

#include <stddef.h>

#include "cpu_protos.h"
#include "instruction_helpers.h"
#include "instructions_protos.h"

#define TRAP_DATA_BITS (ND500_FLAG_IVO | ND500_FLAG_DZ | ND500_FLAG_FU | ND500_FLAG_FO | (1u << 15))
#define DATA_BITS      (ND500_FLAG_Z | ND500_FLAG_C | ND500_FLAG_S | ND500_FLAG_O | TRAP_DATA_BITS)
/* ADDC, SUBC and INVC take the old carry as an operand and write a new one. */
#define DATA_BITS_CARRY_IN (DATA_BITS & ~ND500_FLAG_C)
#define IOV_BIT        (1u << 16)
#define DR_BIT         (1u << 25)
#define STU_BIT        (1u << 28)

typedef struct
{
    InstrExecFunc handler;
    uint32_t bits;
} ReplacedStatus;

// clang-format off
static const ReplacedStatus s_replaced[] = {
    /* Chapter 9, moves. PS:=, CAD:= and ST1=: are not here: no word of theirs writes the
     * status (ND-5000 microprogram MICRO-5800-B30, 012247B and 001024B, 004610B). */
    {nd500_instr_A1Get, DATA_BITS},            {nd500_instr_A1Set, DATA_BITS},
    {nd500_instr_A2Get, DATA_BITS},            {nd500_instr_A2Set, DATA_BITS},
    {nd500_instr_A3Get, DATA_BITS},            {nd500_instr_A3Set, DATA_BITS},
    {nd500_instr_A4Get, DATA_BITS},            {nd500_instr_A4Set, DATA_BITS},
    {nd500_instr_E1Get, DATA_BITS},            {nd500_instr_E1Set, DATA_BITS},
    {nd500_instr_E2Get, DATA_BITS},            {nd500_instr_E2Set, DATA_BITS},
    {nd500_instr_E3Get, DATA_BITS},            {nd500_instr_E3Set, DATA_BITS},
    {nd500_instr_E4Get, DATA_BITS},            {nd500_instr_E4Set, DATA_BITS},
    {nd500_instr_AssignFrom, DATA_BITS},       {nd500_instr_AssignTo, DATA_BITS},
    {nd500_instr_AssignBaseRegTo, DATA_BITS},  {nd500_instr_AssignToBaseReg, DATA_BITS},
    {nd500_instr_AssignRecordRegTo, DATA_BITS}, {nd500_instr_AssignToRecordReg, DATA_BITS},
    {nd500_instr_Move, DATA_BITS},             {nd500_instr_Swap, DATA_BITS},
    {nd500_instr_Bmove, DATA_BITS},            {nd500_instr_Clr, DATA_BITS},
    {nd500_instr_Stz, DATA_BITS},
    /* 16.7 and 16.8, special registers. */
    {nd500_instr_LGet, DATA_BITS},             {nd500_instr_LSet, DATA_BITS},
    {nd500_instr_HlGet, DATA_BITS},            {nd500_instr_HlSet, DATA_BITS},
    {nd500_instr_LlGet, DATA_BITS},            {nd500_instr_LlSet, DATA_BITS},
    {nd500_instr_TosGet, DATA_BITS},           {nd500_instr_TosSet, DATA_BITS},
    {nd500_instr_ThaGet, DATA_BITS},           {nd500_instr_ThaSet, DATA_BITS},
    {nd500_instr_CadGet, DATA_BITS},           {nd500_instr_CedGet, DATA_BITS},
    {nd500_instr_CesGet, DATA_BITS},           {nd500_instr_CasGet, DATA_BITS},
    {nd500_instr_PGet, DATA_BITS},             {nd500_instr_PsGet, DATA_BITS},
    {nd500_instr_Cte1Get, DATA_BITS},          {nd500_instr_Cte2Get, DATA_BITS},
    {nd500_instr_Mte1Get, DATA_BITS},          {nd500_instr_Mte2Get, DATA_BITS},
    {nd500_instr_Temm1Get, DATA_BITS},         {nd500_instr_Temm2Get, DATA_BITS},
    {nd500_instr_Ote1Get, DATA_BITS},          {nd500_instr_Ote2Get, DATA_BITS},
    {nd500_instr_Ote1Set, DATA_BITS | IOV_BIT}, {nd500_instr_Ote2Set, DATA_BITS | IOV_BIT},
    {nd500_instr_Sete, IOV_BIT},               {nd500_instr_Clte, IOV_BIT},
    /* Comparison. */
    {nd500_instr_Comp, DATA_BITS},             {nd500_instr_Comp2, DATA_BITS},
    {nd500_instr_Test, DATA_BITS},             {nd500_instr_Set1, DATA_BITS},
    {nd500_instr_Tset, DATA_BITS},             {nd500_instr_Pcomp, DATA_BITS | DR_BIT},
    /* Chapter 10, arithmetic, logic and shifts. */
    {nd500_instr_Abs, DATA_BITS},              {nd500_instr_Neg, DATA_BITS},
    {nd500_instr_Add, DATA_BITS},              {nd500_instr_Subtract, DATA_BITS},
    {nd500_instr_Multiply, DATA_BITS},         {nd500_instr_Divide, DATA_BITS},
    {nd500_instr_Add2, DATA_BITS},             {nd500_instr_Add3, DATA_BITS},
    {nd500_instr_Sub2, DATA_BITS},             {nd500_instr_Sub3, DATA_BITS},
    {nd500_instr_Mul2, DATA_BITS},             {nd500_instr_Mul3, DATA_BITS},
    {nd500_instr_Mul4, DATA_BITS},             {nd500_instr_Div2, DATA_BITS},
    {nd500_instr_Div3, DATA_BITS},             {nd500_instr_Div4, DATA_BITS},
    {nd500_instr_Umul, DATA_BITS},             {nd500_instr_Udiv, DATA_BITS},
    {nd500_instr_Incr, DATA_BITS},             {nd500_instr_Decr, DATA_BITS},
    {nd500_instr_Mulad, DATA_BITS},            {nd500_instr_Psum, DATA_BITS},
    {nd500_instr_Rem, DATA_BITS},              {nd500_instr_Int, DATA_BITS},
    {nd500_instr_Intr, DATA_BITS},             {nd500_instr_Entier, DATA_BITS},
    {nd500_instr_Addc, DATA_BITS_CARRY_IN},    {nd500_instr_Subc, DATA_BITS_CARRY_IN},
    {nd500_instr_Invc, DATA_BITS_CARRY_IN},    {nd500_instr_Inv, DATA_BITS},
    {nd500_instr_And, DATA_BITS},              {nd500_instr_Or, DATA_BITS},
    {nd500_instr_Xor, DATA_BITS},
    {nd500_instr_Shl, DATA_BITS | IOV_BIT},    {nd500_instr_Sha, DATA_BITS | IOV_BIT},
    {nd500_instr_Shr, DATA_BITS | IOV_BIT},
    {nd500_instr_Getbi, DATA_BITS | IOV_BIT},  {nd500_instr_Putbi, DATA_BITS | IOV_BIT},
    {nd500_instr_Setbi, DATA_BITS | IOV_BIT},  {nd500_instr_Clebi, DATA_BITS | IOV_BIT},
    {nd500_instr_Getbf, DATA_BITS | IOV_BIT},  {nd500_instr_Putbf, DATA_BITS | IOV_BIT},
    /* Chapter 11, data type conversion. */
    {nd500_instr_Biconv, DATA_BITS},           {nd500_instr_Byconv, DATA_BITS},
    {nd500_instr_Hconv, DATA_BITS},            {nd500_instr_Wconv, DATA_BITS},
    {nd500_instr_Fconv, DATA_BITS},            {nd500_instr_Dconv, DATA_BITS},
    {nd500_instr_Byconr, DATA_BITS},           {nd500_instr_Hconr, DATA_BITS},
    {nd500_instr_Wconr, DATA_BITS},            {nd500_instr_Fconr, DATA_BITS},
    /* Chapter 12, mathematical functions. AXI and IXI name an illegal exponent. */
    {nd500_instr_Axi, DATA_BITS | IOV_BIT},    {nd500_instr_Ixi, DATA_BITS | IOV_BIT},
    {nd500_instr_Poly, DATA_BITS},             {nd500_instr_Sqrt, DATA_BITS},
    {nd500_instr_Sin, DATA_BITS},              {nd500_instr_Asin, DATA_BITS},
    {nd500_instr_Cos, DATA_BITS},              {nd500_instr_Acos, DATA_BITS},
    {nd500_instr_Tan, DATA_BITS},              {nd500_instr_Atan, DATA_BITS},
    {nd500_instr_Atan2, DATA_BITS},            {nd500_instr_Exp, DATA_BITS},
    {nd500_instr_Alog, DATA_BITS},             {nd500_instr_Alog2, DATA_BITS},
    {nd500_instr_Alog10, DATA_BITS},
    /* Chapter 13: the loops write Z and S, a <step> of 0 is IOV, CHAIN is 15.7. */
    {nd500_instr_Loopi, DATA_BITS},            {nd500_instr_Loopd, DATA_BITS},
    {nd500_instr_Loop, DATA_BITS | IOV_BIT},   {nd500_instr_Chain, DATA_BITS | IOV_BIT},
    {nd500_instr_Ret, STU_BIT},                {nd500_instr_Retk, STU_BIT},
    {nd500_instr_Retb, STU_BIT},               {nd500_instr_Retbk, STU_BIT},
    {nd500_instr_Retd, STU_BIT},
    /* Chapter 14, strings, and SCOMP. */
    {nd500_instr_Smove, DATA_BITS | DR_BIT},   {nd500_instr_Smvwh, DATA_BITS | DR_BIT},
    {nd500_instr_Smvun, DATA_BITS | DR_BIT},   {nd500_instr_Smvtr, DATA_BITS | DR_BIT},
    {nd500_instr_Smvtu, DATA_BITS | DR_BIT},   {nd500_instr_Smovn, DATA_BITS | DR_BIT},
    {nd500_instr_Sfill, DATA_BITS | DR_BIT},   {nd500_instr_Sfilln, DATA_BITS | DR_BIT},
    {nd500_instr_Scomp, DATA_BITS | DR_BIT},   {nd500_instr_Scotr, DATA_BITS | DR_BIT},
    {nd500_instr_Scopa, DATA_BITS | DR_BIT},   {nd500_instr_Scopt, DATA_BITS | DR_BIT},
    {nd500_instr_Sskip, DATA_BITS | DR_BIT},   {nd500_instr_Sloca, DATA_BITS | DR_BIT},
    {nd500_instr_Sscan, DATA_BITS | DR_BIT},   {nd500_instr_Sspan, DATA_BITS | DR_BIT},
    {nd500_instr_Smatch, DATA_BITS | DR_BIT},
    {nd500_instr_Sspar, DATA_BITS | DR_BIT | IOV_BIT},
    {nd500_instr_Schpar, DATA_BITS | DR_BIT | IOV_BIT},
    /* Chapter 15, addresses, indices and packed decimal. */
    {nd500_instr_Laddr, DATA_BITS},            {nd500_instr_Rladdr, DATA_BITS},
    {nd500_instr_Bladdr, DATA_BITS},           {nd500_instr_Lind, DATA_BITS},
    {nd500_instr_Cind, DATA_BITS},             {nd500_instr_Plccn, DATA_BITS},
    {nd500_instr_Clread, DATA_BITS},
    /* The first word of every decimal instruction has K,1IFZ, which resets DR: 001022B to 001040B
     * on the ND-500, 002044B to 002100B on the ND-5000. PCOMP is above. */
    {nd500_instr_Padd, DATA_BITS | DR_BIT},             {nd500_instr_Paddr, DATA_BITS | DR_BIT},
    {nd500_instr_Psub, DATA_BITS | DR_BIT},             {nd500_instr_Psubr, DATA_BITS | DR_BIT},
    {nd500_instr_Pmpy, DATA_BITS | DR_BIT},             {nd500_instr_Pmpyr, DATA_BITS | DR_BIT},
    {nd500_instr_Pshift, DATA_BITS | DR_BIT},           {nd500_instr_Pshiftr, DATA_BITS | DR_BIT},
    {nd500_instr_Ppack, DATA_BITS | DR_BIT},            {nd500_instr_Ppackr, DATA_BITS | DR_BIT},
    {nd500_instr_Pupack, DATA_BITS | DR_BIT},           {nd500_instr_Pupackr, DATA_BITS | DR_BIT},
    {nd500_instr_Pwconv, DATA_BITS | DR_BIT},           {nd500_instr_Wpconv, DATA_BITS | DR_BIT},
    /* Chapter 16, reads of the machine's own state. */
    {nd500_instr_Rdus, DATA_BITS},             {nd500_instr_Wdus, DATA_BITS},
    {nd500_instr_Rwip, DATA_BITS},             {nd500_instr_Rpgu, DATA_BITS},
    {nd500_instr_Rphs, DATA_BITS},             {nd500_instr_Wphs, DATA_BITS},
    {nd500_instr_Svers, DATA_BITS},            {nd500_instr_Scpuno, DATA_BITS},
};
// clang-format on

uint32_t nd500_replaced_status_of(InstrExecFunc handler)
{
    for (size_t i = 0; i < sizeof s_replaced / sizeof s_replaced[0]; i++)
    {
        if (s_replaced[i].handler == handler)
        {
            return s_replaced[i].bits;
        }
    }
    return 0;
}
