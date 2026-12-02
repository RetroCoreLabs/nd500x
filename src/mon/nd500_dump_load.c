/*
 * nd500_dump_load.c - the dump of an ended program read into a machine (nd500_dump_load.h)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Every number of the file is checked before it is used as an index.
 */
#include "nd500_dump_load.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "../cpu/nd500_mmu.h"
#include "nd500_dump.h"
#include <ndmon/mon_path.h>

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint8_t *read_file(const char *path, size_t *n, char *why, size_t why_max)
{
    FILE *f = mon_host_open(path, "rb");
    if (!f)
    {
        (void)snprintf(why, why_max, "the file cannot be opened");
        return NULL;
    }
    uint8_t *p = (uint8_t *)malloc(MON_DUMP_MAX_BYTES + 1u);
    if (p)
    {
        *n = fread(p, 1, MON_DUMP_MAX_BYTES + 1u, f);
    }
    (void)fclose(f);
    if (!p || *n > MON_DUMP_MAX_BYTES)
    {
        (void)snprintf(why, why_max, p ? "the file is larger than a dump can be" : "no memory");
        free(p);
        return NULL;
    }
    return p;
}

/* A block that must be there, whole and of this version. */
static int need(const MonDumpFile *f, const char *name, uint16_t version, MonDumpBlock *b,
                char *why, size_t why_max)
{
    const int r = mon_dump_file_find(f, name, b, why, why_max);
    if (r < 0)
    {
        return -1;
    }
    if (r == 0)
    {
        (void)snprintf(why, why_max, "the dump has no %.4s block", name);
        return -1;
    }
    if (!b->crc_ok)
    {
        (void)snprintf(why, why_max, "the %.4s block is damaged", name);
        return -1;
    }
    if (b->flags & MON_DUMP_FLAG_NOT_MADE)
    {
        (void)snprintf(why, why_max, "the %.4s block could not be made: %.*s", name,
                       (int)(b->length < 200u ? b->length : 200u), (const char *)b->data);
        return -1;
    }
    if (version != 0 && b->version != version)
    {
        (void)snprintf(why, why_max, "the %.4s block is version %u, this nd500x reads version %u%s",
                       name, (unsigned)b->version, (unsigned)version,
                       b->version < version ? " (an older dump does not say whether the MMU was on)"
                                            : "");
        return -1;
    }
    return 0;
}

static cJSON *need_json(const MonDumpFile *f, const char *name, char *why, size_t why_max)
{
    MonDumpBlock b;
    if (need(f, name, 0, &b, why, why_max) != 0)
    {
        return NULL;
    }
    cJSON *o = cJSON_ParseWithLength((const char *)b.data, b.length);
    if (!cJSON_IsObject(o))
    {
        (void)snprintf(why, why_max, "the %.4s block is not a JSON object", name);
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

static const char *text_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* A register of REGS ("nnnB"): 0, or -1 with why. */
static int reg(const cJSON *regs, const char *name, uint32_t *out, char *why, size_t why_max)
{
    const char *t = text_of(regs, name);
    char *end = NULL;
    const unsigned long v = t ? strtoul(t, &end, 8) : 0;
    if (!t || end == t || strcmp(end, "B") != 0 || v > 0xFFFFFFFFul)
    {
        (void)snprintf(why, why_max, "the register %s is not in the dump", name);
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static int registers(Nd500Cpu *cpu, const cJSON *regs, char *why, size_t why_max)
{
    uint32_t ced = 0, cad = 0, in_handler = 0, number = 0, arguments = 0;
    const struct
    {
        const char *name;
        uint32_t *at;
    } table[] = {
        {"P", &cpu->PC},       {"L", &cpu->L},         {"B", &cpu->B},
        {"R", &cpu->R},        {"I1", &cpu->I[0]},     {"I2", &cpu->I[1]},
        {"I3", &cpu->I[2]},    {"I4", &cpu->I[3]},     {"A1", &cpu->A[0]},
        {"A2", &cpu->A[1]},    {"A3", &cpu->A[2]},     {"A4", &cpu->A[3]},
        {"E1", &cpu->E[0]},    {"E2", &cpu->E[1]},     {"E3", &cpu->E[2]},
        {"E4", &cpu->E[3]},    {"ST1", &cpu->ST1},     {"ST2", &cpu->ST2},
        {"TOS", &cpu->TOS},    {"LL", &cpu->LL},       {"HL", &cpu->HL},
        {"THA", &cpu->THA},    {"OTE1", &cpu->OTE1},   {"OTE2", &cpu->OTE2},
        {"CTE1", &cpu->CTE1},  {"CTE2", &cpu->CTE2},   {"MTE1", &cpu->MTE1},
        {"MTE2", &cpu->MTE2},  {"TEMM1", &cpu->TEMM1}, {"TEMM2", &cpu->TEMM2},
        {"FLAGS", &cpu->FLAGS}, {"PSTP", &cpu->PSTP},  {"DITBASE", &cpu->DITBASE},
        {"PS", &cpu->PS},      {"CED", &ced},          {"CAD", &cad},
        {"IN_TRAP_HANDLER", &in_handler},              {"TRAP_NUMBER", &number},
        {"TRAP_SAVED_P", &cpu->trap_saved_PC},
        {"TRAP_RESUME_P", &cpu->trap_resume_PC},
        {"PENDING_CALL_RETURN", &cpu->pending_call_return_address},
        {"PENDING_CALL_ARGS", &arguments},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
    {
        if (reg(regs, table[i].name, table[i].at, why, why_max) != 0)
        {
            return -1;
        }
    }
    if (ced >= MAXDOM || cad >= MAXDOM)
    {
        (void)snprintf(why, why_max, "the domain numbers %u and %u are not domains", (unsigned)ced,
                       (unsigned)cad);
        return -1;
    }
    cpu->CED = ced;
    cpu->CAD = cad;
    cpu->in_trap_handler = in_handler != 0;
    cpu->trap_number = (int)number;
    cpu->pending_call_arg_count = arguments;
    return 0;
}

/* MAP (nd500_dump.c): the switches, capabilities and segment table entries. */
static int tables(Nd500Cpu *cpu, const MonDumpBlock *map, char *why, size_t why_max)
{
    uint32_t on = 0;
    if (map->length < 8u || map->length % 8u != 0 || map->data[0] != 'F')
    {
        (void)snprintf(why, why_max, "the MAP block is damaged");
        return -1;
    }
    on = get32(&map->data[4]);
    if (on & ND500_DUMP_MAP_GUEST_TABLES)
    {
        (void)snprintf(why, why_max, "the machine had a domain information table in memory, which "
                                     "a dump does not hold");
        return -1;
    }
    nd500_mmu_init(cpu); /* makes the tables; the switches are set below */
    if (!cpu->mmu || !cpu->mmu->pst || !cpu->mmu->pcb_table)
    {
        (void)snprintf(why, why_max, "no memory for the tables");
        return -1;
    }
    for (uint32_t at = 8u; at < map->length; at += 8u)
    {
        const uint8_t *e = &map->data[at];
        const uint32_t number = ((uint32_t)e[2] << 8) | e[3];
        const uint32_t value = get32(&e[4]);
        if ((e[0] == 'P' || e[0] == 'D') && number < MAXSEG)
        {
            ProcessControlBlock *pcb = &cpu->mmu->pcb_table[e[1]];
            if (e[0] == 'P')
            {
                pcb->program_capabilities[number] = (uint16_t)value;
            }
            else
            {
                pcb->data_capabilities[number] = (uint16_t)value;
            }
        }
        else if (e[0] == 'S' && number < MAX_PST)
        {
            cpu->mmu->pst[number].index_mode = (uint8_t)(value >> 30);
            cpu->mmu->pst[number].physical_pfn = value & 0x3FFFFFFFu;
        }
        else
        {
            (void)snprintf(why, why_max, "the MAP block has an entry that is not understood");
            return -1;
        }
    }
    cpu->mmu->program_enabled = (on & ND500_DUMP_MAP_PROGRAM_ON) != 0;
    cpu->mmu->data_enabled = (on & ND500_DUMP_MAP_DATA_ON) != 0;
    cpu->machine->mmu_enabled = (on & ND500_DUMP_MAP_MACHINE_ON) != 0;
    return 0;
}

static int memory(Nd500Machine *m, const MonDumpBlock *mem, Nd500LoadedDump *out, char *why,
                  size_t why_max)
{
    out->pages = m->memory_size >> PGSHIFT;
    out->here = (uint8_t *)calloc(1, out->pages / 8u + 1u);
    out->cut = (mem->flags & MON_DUMP_FLAG_CUT) != 0;
    if (!out->here)
    {
        (void)snprintf(why, why_max, "no memory");
        return -1;
    }
    if (mem->length < 4u || get32(mem->data) != NBPG)
    {
        (void)snprintf(why, why_max, "the pages of the MEM block are not of %u bytes", (unsigned)NBPG);
        return -1;
    }
    for (size_t at = 4; at < mem->length;)
    {
        const uint8_t *r = &mem->data[at];
        if (mem->length - at < 12u || ((r[1] & 3u) == 0 && mem->length - at - 12u < NBPG))
        {
            (void)snprintf(why, why_max, "the MEM block is damaged");
            return -1;
        }
        const uint32_t page = get32(&r[8]);
        const size_t body = (r[1] & 3u) ? 0u : NBPG;
        if (page >= out->pages)
        {
            (void)snprintf(why, why_max, "the dump has physical page %u, this machine's memory has %u",
                           (unsigned)page, (unsigned)out->pages);
            return -1;
        }
        if (body)
        {
            memcpy(&m->memory[(size_t)page << PGSHIFT], &r[12], NBPG);
        }
        if (body || (r[1] & 1u)) /* a page of zeros is as the machine starts */
        {
            out->here[page / 8u] |= (uint8_t)(1u << (page % 8u));
        }
        at += 12u + body;
    }
    return 0;
}

static int load(const MonDumpFile *f, Nd500Machine *m, Nd500LoadedDump *out, char *why,
                size_t why_max)
{
    MonDumpBlock map;
    MonDumpBlock mem;
    MonDumpBlock end;
    if (strcmp(f->kind, MON_DUMP_KIND_ND500) != 0)
    {
        (void)snprintf(why, why_max, "it is the dump of a program of kind %s, not of an ND-500 program",
                       f->kind);
        return -1;
    }
    /* a dump that was cut off has no END block: the walk over the blocks says so */
    MonDumpFile walk = *f;
    int more = 1;
    while (more == 1)
    {
        more = mon_dump_file_next(&walk, &end, why, why_max);
    }
    if (more < 0)
    {
        return -1;
    }
    if (need(f, "MAP ", ND500_DUMP_MAP_VERSION, &map, why, why_max) != 0 ||
        need(f, "MEM ", 0, &mem, why, why_max) != 0)
    {
        return -1;
    }
    cJSON *regs = need_json(f, "REGS", why, why_max);
    cJSON *stop = regs ? need_json(f, "STOP", why, why_max) : NULL;
    cJSON *prog = stop ? need_json(f, "PROG", why, why_max) : NULL;
    int r = -1;
    if (prog)
    {
        const char *text = text_of(stop, "text");
        const char *reason = text_of(stop, "reason");
        const char *name = text_of(prog, "name");
        (void)snprintf(out->text, sizeof out->text, "%s", text && *text ? text : reason ? reason : "");
        (void)snprintf(out->program, sizeof out->program, "%s", name ? name : "");
        r = memory(m, &mem, out, why, why_max) != 0 || tables(m->cpu, &map, why, why_max) != 0 ||
                    registers(m->cpu, regs, why, why_max) != 0
                ? -1
                : 0;
    }
    cJSON_Delete(regs);
    cJSON_Delete(stop);
    cJSON_Delete(prog);
    return r;
}

int nd500_dump_load(const char *path, Nd500Machine *m, Nd500LoadedDump *out, char *why,
                    size_t why_max)
{
    size_t n = 0;
    if (!path || !m || !m->cpu || !out || !why || why_max == 0)
    {
        return -1;
    }
    memset(out, 0, sizeof *out);
    uint8_t *p = read_file(path, &n, why, why_max);
    if (!p)
    {
        return -1;
    }
    MonDumpFile f;
    const int r = mon_dump_file_open(&f, p, n, why, why_max) != 0
                      ? -1
                      : load(&f, m, out, why, why_max);
    free(p);
    if (r != 0)
    {
        nd500_dump_unload(out);
    }
    return r;
}

void nd500_dump_unload(Nd500LoadedDump *d)
{
    if (d)
    {
        free(d->here);
        d->here = NULL;
        d->pages = 0;
    }
}

int nd500_dump_has_page(const void *dump, uint32_t physical_page)
{
    const Nd500LoadedDump *d = (const Nd500LoadedDump *)dump;
    return d && d->here && physical_page < d->pages &&
           (d->here[physical_page / 8u] & (1u << (physical_page % 8u))) != 0;
}
