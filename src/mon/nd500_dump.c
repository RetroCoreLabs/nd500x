/*
 * nd500_dump.c - the dump of a program that a fault ended (nd500_dump.h)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Everything here is read by peek (nd500_mmu_peek_space): nothing raises a trap, and no guest
 * address is followed that was not checked against the machine's memory first.
 */
#include "nd500_dump.h"

#include <stdio.h>
#include <string.h>

#include "../cpu/cpu_protos.h"
#include "../cpu/nd500_mmu.h"
#include "../disasm/nd500_disasm.h"
#include "../machine/machine_protos.h"

#ifndef ND500X_COMMIT
#define ND500X_COMMIT "unknown"
#endif

#define DUMP_FRAMES 64u
#define SPACE_PAGES (1u << (32 - PGSHIFT))
#define SEGMENT_PAGES (NBSG >> PGSHIFT)

/* The physical address of a virtual one when the page is all in memory, else 0xFFFFFFFF. */
static uint32_t physical(Nd500Cpu *cpu, uint32_t address, uint8_t domain, int program)
{
    const uint32_t p = nd500_mmu_peek_space(cpu, address, domain, program);
    if (p == 0xFFFFFFFFu || (p | PGOFSET) >= cpu->machine->memory_size)
    {
        return 0xFFFFFFFFu;
    }
    return p;
}

static int peek_word(Nd500Cpu *cpu, uint32_t address, uint32_t *out)
{
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4u; i++)
    {
        const uint32_t p = physical(cpu, address + i, (uint8_t)cpu->CED, 0);
        if (p == 0xFFFFFFFFu)
        {
            return -1;
        }
        v = (v << 8) | cpu->machine->memory[p];
    }
    *out = v;
    return 0;
}

/* The page `address` is on. 1 when the size limit is reached. */
static int one_page(MonDump *d, Nd500Cpu *cpu, char space, uint8_t domain, int program,
                    uint32_t address)
{
    const uint32_t p = physical(cpu, address & ~(uint32_t)PGOFSET, domain, program);
    if (p == 0xFFFFFFFFu)
    {
        return 0;
    }
    return mon_dump_page(d, space, address >> PGSHIFT, p >> PGSHIFT, &cpu->machine->memory[p]) != 0;
}

static int data_around(MonDump *d, Nd500Cpu *cpu, uint32_t address)
{
    return one_page(d, cpu, 'D', (uint8_t)cpu->CED, 0, address) ||
           one_page(d, cpu, 'D', (uint8_t)cpu->CED, 0, address - NBPG) ||
           one_page(d, cpu, 'D', (uint8_t)cpu->CED, 0, address + NBPG);
}

/* All pages of one space of one domain, the segments with a capability only (or all of them on
 * a machine with that MMU off, where the space is the physical memory). */
static int space_pages(MonDump *d, Nd500Cpu *cpu, char space, uint8_t domain, int program)
{
    for (uint32_t segment = 0; segment < MAXSEG; segment++)
    {
        const uint32_t base = segment << SGSHIFT;
        for (uint32_t i = 0; i < SEGMENT_PAGES; i++)
        {
            if (one_page(d, cpu, space, domain, program, base + (i << PGSHIFT)))
            {
                return 1;
            }
        }
    }
    return 0;
}

static void registers(MonDump *d, const Nd500Cpu *cpu, uint32_t at)
{
    char name[16];
    mon_dump_register(d, "P", at, true);
    mon_dump_register(d, "L", cpu->L, true);
    mon_dump_register(d, "B", cpu->B, true);
    mon_dump_register(d, "R", cpu->R, true);
    for (int i = 0; i < 4; i++)
    {
        (void)snprintf(name, sizeof name, "I%d", i + 1);
        mon_dump_register(d, name, cpu->I[i], true);
    }
    for (int i = 0; i < 4; i++)
    {
        (void)snprintf(name, sizeof name, "A%d", i + 1);
        mon_dump_register(d, name, cpu->A[i], true);
    }
    for (int i = 0; i < 4; i++)
    {
        (void)snprintf(name, sizeof name, "E%d", i + 1);
        mon_dump_register(d, name, cpu->E[i], true);
    }
    mon_dump_register(d, "ST1", cpu->ST1, true);
    mon_dump_register(d, "ST2", cpu->ST2, true);
    mon_dump_register(d, "TOS", cpu->TOS, true);
    mon_dump_register(d, "LL", cpu->LL, true);
    mon_dump_register(d, "HL", cpu->HL, true);
    mon_dump_register(d, "THA", cpu->THA, true);
    mon_dump_register(d, "PC", cpu->PC, false); /* where the emulator would go on */
    mon_dump_register(d, "OTE1", cpu->OTE1, false);
    mon_dump_register(d, "OTE2", cpu->OTE2, false);
    mon_dump_register(d, "CTE1", cpu->CTE1, false);
    mon_dump_register(d, "CTE2", cpu->CTE2, false);
    mon_dump_register(d, "MTE1", cpu->MTE1, false);
    mon_dump_register(d, "MTE2", cpu->MTE2, false);
    mon_dump_register(d, "TEMM1", cpu->TEMM1, false);
    mon_dump_register(d, "TEMM2", cpu->TEMM2, false);
    mon_dump_register(d, "CED", cpu->CED, false);
    mon_dump_register(d, "CAD", cpu->CAD, false);
    mon_dump_register(d, "PS", cpu->PS, false);
    mon_dump_register(d, "FLAGS", cpu->FLAGS, false);
    mon_dump_register(d, "PSTP", cpu->PSTP, false);
    mon_dump_register(d, "DITBASE", cpu->DITBASE, false);
    mon_dump_register(d, "IN_TRAP_HANDLER", cpu->in_trap_handler ? 1u : 0u, false);
    mon_dump_register(d, "TRAP_NUMBER", (uint32_t)cpu->trap_number, false);
    mon_dump_register(d, "TRAP_SAVED_P", cpu->trap_saved_PC, false);
    mon_dump_register(d, "TRAP_RESUME_P", cpu->trap_resume_PC, false);
    mon_dump_register(d, "PENDING_CALL_RETURN", cpu->pending_call_return_address, false);
    mon_dump_register(d, "PENDING_CALL_ARGS", cpu->pending_call_arg_count, false);
}

/* A routine entered by CALL and ENTS keeps its caller's B at B+0 and the return address at B+4
 * (dap_adapter.c map_frames). The walk ends at a zero, at memory that cannot be read, or at a
 * frame that was met before. */
static void frames(MonDump *d, Nd500Cpu *cpu, uint32_t at)
{
    uint32_t seen[DUMP_FRAMES];
    uint32_t b = cpu->B;
    uint32_t p = at;
    for (uint32_t n = 0; n < DUMP_FRAMES; n++)
    {
        uint32_t before = 0;
        uint32_t back = 0;
        mon_dump_frame(d, p, b, NULL);
        seen[n] = b;
        if (peek_word(cpu, b, &before) != 0 || peek_word(cpu, b + 4u, &back) != 0)
        {
            mon_dump_say(d, MON_DUMP_CALLS, "the frame at %oB cannot be read", (unsigned)b);
            return;
        }
        if (before == 0 || back == 0)
        {
            return;
        }
        for (uint32_t k = 0; k <= n; k++)
        {
            if (seen[k] == before)
            {
                mon_dump_say(d, MON_DUMP_CALLS, "the chain comes back to B=%oB", (unsigned)before);
                return;
            }
        }
        p = back;
        b = before;
    }
    mon_dump_say(d, MON_DUMP_CALLS, "more than %u frames", DUMP_FRAMES);
}

/* MAP, version 2: one 'F' entry, which says what is switched on (0, 0, ND500_DUMP_MAP_*); then the
 * capabilities of the domain that are not 0 ('P' or 'D', domain, segment, value) and the
 * physical segment table entries they name ('S', 0, number, mode in the top two bits and page),
 * 8 bytes each: letter, domain, 2 bytes, 4 bytes, high byte first. */
static void map_entry(uint8_t *out, char kind, uint8_t domain, uint32_t number, uint32_t value)
{
    out[0] = (uint8_t)kind;
    out[1] = domain;
    out[2] = (uint8_t)(number >> 8);
    out[3] = (uint8_t)number;
    out[4] = (uint8_t)(value >> 24);
    out[5] = (uint8_t)(value >> 16);
    out[6] = (uint8_t)(value >> 8);
    out[7] = (uint8_t)value;
}

static void tables(MonDump *d, Nd500Cpu *cpu)
{
    uint8_t out[8u + MAXSEG * 4u * 8u];
    size_t n = 0;
    const uint8_t domain = (uint8_t)cpu->CED;
    if (!cpu->mmu || !cpu->mmu->pst || !cpu->mmu->pcb_table)
    {
        mon_dump_not_made(d, "MAP ", "the machine has no memory management tables");
        return;
    }
    map_entry(&out[n], 'F', 0, 0,
              (cpu->mmu->program_enabled ? ND500_DUMP_MAP_PROGRAM_ON : 0u) |
                  (cpu->mmu->data_enabled ? ND500_DUMP_MAP_DATA_ON : 0u) |
                  (cpu->machine->mmu_enabled ? ND500_DUMP_MAP_MACHINE_ON : 0u) |
                  (cpu->dit_configured ? ND500_DUMP_MAP_GUEST_TABLES : 0u));
    n += 8u;
    for (int program = 1; program >= 0; program--)
    {
        for (uint32_t s = 0; s < MAXSEG; s++)
        {
            const ProcessControlBlock *pcb = &cpu->mmu->pcb_table[domain];
            const uint16_t c = program ? pcb->program_capabilities[s] : pcb->data_capabilities[s];
            if (c == 0)
            {
                continue;
            }
            map_entry(&out[n], program ? 'P' : 'D', domain, s, c);
            n += 8u;
            const uint32_t psn = c & PC_PSN;
            if (!(program && (c & PC_TYP) == PC_IND) && psn < MAX_PST)
            {
                const PhysicalSegmentTableEntry *e = &cpu->mmu->pst[psn];
                map_entry(&out[n], 'S', 0, psn,
                          ((uint32_t)e->index_mode << 30) | (e->physical_pfn & 0x3FFFFFFFu));
                n += 8u;
            }
        }
    }
    (void)mon_dump_binary(d, "MAP ", ND500_DUMP_MAP_VERSION, out, n);
}

/* An index page, space 'T' (its physical page number is the virtual one too). 1 when the size
 * limit is reached, 0 also for a page outside the memory. */
static int index_page(MonDump *d, Nd500Cpu *cpu, uint32_t page)
{
    if (page >= cpu->machine->memory_size >> PGSHIFT)
    {
        return 0;
    }
    return mon_dump_page(d, 'T', page, page, &cpu->machine->memory[page << PGSHIFT]) != 0;
}

/* The index pages of one segment table entry (ND-05.009.4 4.3: one level, or two). */
static int index_pages_of(MonDump *d, Nd500Cpu *cpu, const PhysicalSegmentTableEntry *e)
{
    if (e->index_mode != PS_ASI && e->index_mode != PS_ADI)
    {
        return 0;
    }
    if (index_page(d, cpu, e->physical_pfn))
    {
        return 1;
    }
    if (e->index_mode == PS_ASI || e->physical_pfn >= cpu->machine->memory_size >> PGSHIFT)
    {
        return 0;
    }
    for (uint32_t i = 0; i < NBPG / 4u; i++)
    {
        const PageTableEntry l1 = nd500_mmu_read_pte(cpu, (e->physical_pfn << PGSHIFT) + i * 4u);
        if (l1.valid && index_page(d, cpu, l1.physical_pfn))
        {
            return 1;
        }
    }
    return 0;
}

/* The index pages of every segment MAP names: without them the virtual addresses of a dump
 * cannot be translated the way the CPU did (protection of a page included). */
static int index_pages(MonDump *d, Nd500Cpu *cpu)
{
    if (!cpu->mmu || !cpu->mmu->pst || !cpu->mmu->pcb_table)
    {
        return 0;
    }
    const ProcessControlBlock *pcb = &cpu->mmu->pcb_table[(uint8_t)cpu->CED];
    for (uint32_t s = 0; s < MAXSEG; s++)
    {
        const uint16_t program = pcb->program_capabilities[s];
        const uint16_t data = pcb->data_capabilities[s];
        if (program != 0 && (program & PC_TYP) != PC_IND &&
            index_pages_of(d, cpu, &cpu->mmu->pst[program & PC_PSN]))
        {
            return 1;
        }
        if (data != 0 && index_pages_of(d, cpu, &cpu->mmu->pst[data & PC_PSN]))
        {
            return 1;
        }
    }
    return 0;
}

static void memory(MonDump *d, Nd500Cpu *cpu, uint32_t at)
{
    const uint8_t ced = (uint8_t)cpu->CED;
    const uint8_t cad = (uint8_t)cpu->CAD;
    mon_dump_memory(d, NBPG);
    /* what matters most first: the stack, the instruction, what the registers point at */
    if (data_around(d, cpu, cpu->B) || data_around(d, cpu, cpu->TOS) ||
        one_page(d, cpu, 'P', ced, 1, at) || data_around(d, cpu, cpu->R) ||
        data_around(d, cpu, cpu->machine->stop_data))
    {
        return;
    }
    for (int i = 0; i < 4; i++)
    {
        if (data_around(d, cpu, cpu->I[i]))
        {
            return;
        }
    }
    if (index_pages(d, cpu))
    {
        return;
    }
    if (space_pages(d, cpu, 'D', ced, 0) || space_pages(d, cpu, 'P', ced, 1))
    {
        return;
    }
    /* the alternative domain, which the ALT prefix reaches */
    if (cad != ced && !space_pages(d, cpu, 'd', cad, 0))
    {
        (void)space_pages(d, cpu, 'p', cad, 1);
    }
}

void nd500_dump_cpu(MonDump *d, Nd500Cpu *cpu, const Nd500RunResult *res)
{
    Nd500Machine *m = cpu->machine;
    char text[512];
    uint32_t last[ND500_LAST_ADDRESSES];
    const uint32_t count = nd500_cpu_last_addresses(last, ND500_LAST_ADDRESSES, res->steps);
    /* The instruction that ended it is the last one begun; at the step limit the next one. */
    const uint32_t at = (res->end != ND500_RUN_STEP_LIMIT && res->end != ND500_RUN_ABORTED && count)
                            ? last[count - 1u]
                            : cpu->PC;
    /* A peek that meets a watchpoint on a page table would set these. */
    const int run_flag = m->run_flag;
    const StopReason stop_reason = m->stop_reason;
    const uint32_t stop_addr = m->stop_addr;

    switch (res->end)
    {
    case ND500_RUN_STEP_LIMIT:
        mon_dump_say(d, MON_DUMP_WHY, "the instruction limit was reached");
        break;
    case ND500_RUN_ABORTED:
        mon_dump_say(d, MON_DUMP_WHY, "ended from outside the program");
        break;
    default:
        mon_dump_say(d, MON_DUMP_WHY, "%s", res->text[0] ? res->text : "no text");
        break;
    }
    mon_dump_say(d, MON_DUMP_WHERE, "program address %u %oB", (unsigned)(at >> SGSHIFT),
                 (unsigned)(at & (NBSG - 1u)));
    mon_dump_say(d, MON_DUMP_WHERE, "data address %u %oB", (unsigned)(m->stop_data >> SGSHIFT),
                 (unsigned)(m->stop_data & (NBSG - 1u)));
    mon_dump_say(d, MON_DUMP_WHERE, "after %llu instructions", (unsigned long long)res->steps);
    mon_dump_set(d, "STOP", "reason", "%s", nd500_stop_reason_str(m->stop_reason));
    mon_dump_set(d, "STOP", "text", "%s", res->text);
    mon_dump_set(d, "STOP", "program_address", "%oB", (unsigned)at);
    mon_dump_set(d, "STOP", "data_address", "%oB", (unsigned)m->stop_data);
    mon_dump_set(d, "STOP", "instructions", "%llu", (unsigned long long)res->steps);
    mon_dump_set(d, "VERS", "emulator", "nd500x %s", ND500X_VERSION);
    mon_dump_set(d, "VERS", "commit", "%s", ND500X_COMMIT);

    text[0] = '\0';
    if (physical(cpu, at, (uint8_t)cpu->CED, 1) == 0xFFFFFFFFu)
    {
        mon_dump_say(d, MON_DUMP_INSTRUCTION, "there is no memory at that program address");
    }
    else
    {
        (void)nd500_disasm_format_range(m, at, 1, text, sizeof text);
        mon_dump_say(d, MON_DUMP_INSTRUCTION, "%s", text[0] ? text : "it cannot be decoded");
        mon_dump_set(d, "STOP", "instruction", "%s", text);
    }
    registers(d, cpu, at);
    frames(d, cpu, at);
    for (uint32_t i = 0; i < count; i++)
    {
        mon_dump_last_address(d, last[i]);
    }
    tables(d, cpu);
    memory(d, cpu, at);
    m->run_flag = run_flag;
    m->stop_reason = stop_reason;
    m->stop_addr = stop_addr;
}
