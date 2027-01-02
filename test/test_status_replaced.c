/*
 * test_status_replaced.c - status bits an instruction may not leave on
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * ND-05.009.4, 6.5.1: "Bits that are set, reset or left unaffected are mentioned
 * explicitly. All data status bits not mentioned are reset." 6.5.3.1: IOV "is
 * set/reset in all instructions where a limit is given for the operand values",
 * DR "at the end of all string instructions".
 *
 * The corpus cases start with an empty status word, so they can not show a bit
 * that should have been reset. This runs every case twice: as it is, and with all
 * those bits on from the start. What an instruction leaves may not depend on them.
 * An instruction whose section says "Unaffected" has to leave them on.
 */

#include <stdio.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "conformance_corpus.h"
#include "../src/cpu/cpu_protos.h"
#include "../src/cpu/instruction_helpers.h"
#include "../src/cpu/nd500_page_bits.h"
#include "../src/machine/machine_protos.h"

enum
{
    MEMORY_SIZE   = 1024 * 1024,
    MAX_MNEMONICS = 1024
};

#define ZCSO        (ND500_FLAG_Z | ND500_FLAG_C | ND500_FLAG_S | ND500_FLAG_O)
#define DATA_BITS   (ZCSO | 0xF800u) /* and IVO, DZ, FU, FO, BO */
#define IOV_BIT     (1u << 16)
#define DR_BIT      (1u << 25)

/* "Data status bits: Unaffected" (the section is given), and the instructions of
 * chapter 16 that have the same words. */
static const char *const s_unaffected[] = {
    "go", "jumpg", "jumps", "ifkgo", "if-kgo", "if=go", "if><go", "if>go", "if>=go",
    "if<go", "if<=go", "if>>go", "if>>=go", "if<<go", "if<<=go",           /* 13.1 - 13.3 */
    "call", "callg", "init", "entm", "entd", "ents", "entsn", "entf", "entfn", "entb",
    "ret", "retd", "retk", "retb", "retbk", "ifkret",                      /* 13.7 - 13.11 */
    "noop", "setk", "clrk", "getb", "freeb", "clinit",                     /* 15 */
    "solo", "tutti", "bp", "st1=:", "dcc", "ddirt", "pcc", "dmon", "pmon", "dmof", "pmof",
    "cwip", "zwip", "cpgu", "zpgu", "riom", "dctsb", "pctsb",              /* 16 */
    "cad:=", /* 16.33 names Z and S; no word of the microprogram writes them (ND-5000 001024B) */
};

/* Unaffected but for IOV, which these replace (13.3, 16.5, 16.6). */
static const char *const s_only_iov[] = {"ifstgo", "if-stgo", "sete", "clte"};

/* A limit is given for an operand value: IOV is replaced. */
static const char *const s_limit[] = {
    "shl", "sha", "shr", "getbi", "putbi", "setbi", "clebi", "getbf", "putbf", /* 10 */
    "axi", "ixi", "loop", "sspar", "schpar", "chain", "ote1:=", "ote2:=",
};

/* String instructions (chapter 14): DR is replaced. */
static const char *const s_string[] = {
    "smove", "smvwh", "smvun", "smvtr", "smvtu", "smovn", "sfill", "sfilln", "scomp",
    "scotr", "scopa", "scopt", "sloca", "sspar",
    "sskip", "sscan", "sspan", "smatch", "schpar",
};

/* The decimal instructions reset DR too: K,1IFZ in the first word of each (ND-500 001022B to
 * 001040B). The manual has it for the width zero only, as a trap condition. */
static const char *const s_decimal[] = {
    "padd",  "paddr",  "psub",   "psubr",   "pmpy",   "pmpyr",  "pcomp", "pshift",
    "pshiftr", "ppack", "ppackr", "pupack", "pupackr", "pwconv", "wpconv",
};

/* Not looked at: they load the whole status word, or the manual says nothing. */
static const char *const s_left_out[] = {
    "st1:=", "lcntxt", "lregbl", "rett", "entt", "ps:=", "scntxt", "sregbl", "rext", "wext",
    "phyladr",
};

typedef struct
{
    const char *name;
    unsigned cases;
    unsigned wrong;
    uint32_t left_on;
    const char *first;
} Mnemonic;

static Mnemonic s_mnemonics[MAX_MNEMONICS];
static int s_count;

static bool in_list(const char *name, const char *const *list, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        if (strcmp(name, list[i]) == 0)
        {
            return true;
        }
    }
    return false;
}
#define IN_LIST(name, list) in_list((name), (list), sizeof(list) / sizeof((list)[0]))

static Mnemonic *mnemonic_of(const char *name)
{
    for (int i = 0; i < s_count; i++)
    {
        if (strcmp(s_mnemonics[i].name, name) == 0)
        {
            return &s_mnemonics[i];
        }
    }
    if (s_count == MAX_MNEMONICS)
    {
        return NULL;
    }
    s_mnemonics[s_count].name = name;
    return &s_mnemonics[s_count++];
}

/* Returns false for a register that this test does not set. */
static bool set_register(Nd500Cpu *cpu, const char *name, uint32_t value)
{
    const struct
    {
        const char *name;
        uint32_t *at;
    } registers[] = {
        {"pc", &cpu->PC},   {"st", &cpu->ST1},     {"l", &cpu->L},         {"b", &cpu->B},
        {"r", &cpu->R},     {"tos", &cpu->TOS},    {"ll", &cpu->LL},       {"hl", &cpu->HL},
        {"tha", &cpu->THA}, {"temm1", &cpu->TEMM1}, {"temm2", &cpu->TEMM2}, {"ps", &cpu->PS},
        {"cte1", &cpu->CTE1}, {"cte2", &cpu->CTE2},
    };
    if (name[0] != '\0' && name[1] >= '1' && name[1] <= '4' && name[2] == '\0')
    {
        uint32_t *file = (name[0] == 'i') ? cpu->I : (name[0] == 'a') ? cpu->A : cpu->E;
        file[name[1] - '1'] = value;
        return strchr("iae", name[0]) != NULL;
    }
    for (size_t i = 0; i < sizeof registers / sizeof registers[0]; i++)
    {
        if (strcmp(name, registers[i].name) == 0)
        {
            *registers[i].at = value;
            return true;
        }
    }
    return strncmp(name, "ote", 3) == 0 || strncmp(name, "mte", 3) == 0; /* no trap is taken */
}

/* Run the first instruction of a case with the preset bits on. Returns false when
 * the case can not be run here or when it stops. */
static bool run_case(Nd500Machine *m, const cJSON *test, uint32_t preset, uint32_t *status)
{
    Nd500Cpu *cpu = m->cpu;
    const cJSON *initial = cJSON_GetObjectItemCaseSensitive(test, "initial");
    const cJSON *item;

    nd500_cpu_reset(cpu);
    memset(m->memory, 0, m->memory_size);
    cpu->ST1 = 0;
    cpu->ST2 = 0;
    cpu->TEMM1 = 0;
    cpu->TEMM2 = 0;
    nd500_trap_clear();
    m->run_flag = 1;
    m->stop_reason = 0;
    cpu->PC = 0x1000u;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(initial, "regs"))
    {
        if (!set_register(cpu, item->string, (uint32_t)item->valuedouble))
        {
            return false;
        }
    }
    uint32_t at = cpu->PC;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(test, "bytes"))
    {
        nd500_bus_write8(m, at++, (uint8_t)item->valueint);
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(initial, "ram"))
    {
        uint32_t address = (uint32_t)cJSON_GetArrayItem(item, 0)->valuedouble;
        uint32_t value = (uint32_t)cJSON_GetArrayItem(item, 1)->valuedouble;
        if (value <= 255u)
        {
            nd500_bus_write8(m, address, (uint8_t)value);
        }
        else
        {
            nd500_bus_write32(m, address, value);
        }
    }
    cpu->ST1 |= preset;
    bool went_on = nd500_cpu_step(cpu) && !nd500_trap_occurred();
    *status = cpu->ST1;
    return went_on;
}

static bool account(Nd500Machine *m, const cJSON *test)
{
    uint32_t alone;
    uint32_t after;
    if (!run_case(m, test, 0, &alone))
    {
        return true; /* a stop is another test's business */
    }
    Nd500FetchedInstruction fi;
    const cJSON *pc = cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(test, "initial"), "regs"),
        "pc");
    memset(&fi, 0, sizeof fi);
    if (nd500_decode_at(m, (uint32_t)pc->valuedouble, &fi) != 0 || fi.mnemonic == NULL)
    {
        return true; /* an instruction that wrote over itself */
    }
    const char *name = fi.mnemonic;
    if (IN_LIST(name, s_left_out))
    {
        return true;
    }

    uint32_t preset = DATA_BITS | IOV_BIT | DR_BIT;
    uint32_t replaced = DATA_BITS;
    bool stays = IN_LIST(name, s_unaffected) || IN_LIST(name, s_only_iov);
    if (stays)
    {
        replaced = IN_LIST(name, s_only_iov) ? IOV_BIT : 0u;
        const cJSON *regs = cJSON_GetObjectItemCaseSensitive(
            cJSON_GetObjectItemCaseSensitive(test, "initial"), "regs");
        const cJSON *st = cJSON_GetObjectItemCaseSensitive(regs, "st");
        if (strncmp(name, "if", 2) == 0 && cJSON_IsNumber(st))
        {
            preset &= ~ZCSO; /* the case jumps, or not, on these */
        }
    }
    else
    {
        if (IN_LIST(name, s_limit))
        {
            replaced |= IOV_BIT;
        }
        if (IN_LIST(name, s_string) || IN_LIST(name, s_decimal))
        {
            replaced |= DR_BIT;
        }
        if (strcmp(name, "addc") == 0 || strcmp(name, "subc") == 0 || strcmp(name, "invc") == 0)
        {
            preset &= ~ND500_FLAG_C; /* an operand of theirs */
        }
    }

    /* A load of OTE1 or OTE2 that the mask refuses replaces the data status bits too, by those
     * of the register that stays. 6.5.3.1 says otherwise ("act as a NOOP instruction"); both
     * microprograms and Norsk Data's test program (N500-VERIFY, module SPEC-REG) say this. */

    /* A descriptor operand sets or resets DR, whatever the instruction (8.15). */
    for (uint32_t i = 0; i < fi.operand_count; i++)
    {
        if (fi.operands[i].has_desc_prefix)
        {
            replaced |= DR_BIT;
        }
    }

    Mnemonic *mc = mnemonic_of(name);
    if (mc == NULL)
    {
        fprintf(stderr, "more than %d mnemonics\n", MAX_MNEMONICS);
        return false;
    }
    mc->cases++;
    const char *title = cJSON_GetObjectItemCaseSensitive(test, "name")->valuestring;
    if (!run_case(m, test, preset, &after))
    {
        after = ~alone; /* it ran without the bits, it has to run with them */
    }
    uint32_t looked_at = stays ? (preset | IOV_BIT) : replaced;
    uint32_t want = (alone & replaced) | ((alone | preset) & ~replaced);
    uint32_t differs = (after ^ want) & looked_at;
    if (differs != 0)
    {
        mc->wrong++;
        mc->left_on |= differs;
        if (mc->first == NULL)
        {
            mc->first = title;
        }
    }
    return true;
}

static void print_bits(uint32_t bits)
{
    static const char *const names[32] = {
        [5] = "Z",   [6] = "C",   [7] = "S",   [9] = "O",    [11] = "IVO", [12] = "DZ",
        [13] = "FU", [14] = "FO", [15] = "BO", [16] = "IOV", [25] = "DR",
    };
    for (unsigned i = 0; i < 32; i++)
    {
        if (((bits >> i) & 1u) != 0 && names[i] != NULL)
        {
            printf(" %s", names[i]);
        }
    }
}

int main(int argc, char **argv)
{
    static Nd500Machine m;
    (void)argc;
    cJSON *root = conformance_corpus_load(argv[0], "nd500-conformance.json");
    if (root == NULL)
    {
        return 1;
    }
    nd500_quiet = true;
    Nd500Cpu cpu;
    nd500_machine_init(&m, MEMORY_SIZE);
    nd500_cpu_init(&cpu, &m);

    const cJSON *test;
    bool complete = true;
    cJSON_ArrayForEach(test, root)
    {
        complete = account(&m, test) && complete;
    }

    unsigned cases = 0;
    int wrong = 0;
    for (int i = 0; i < s_count; i++)
    {
        const Mnemonic *mc = &s_mnemonics[i];
        cases += mc->cases;
        if (mc->wrong != 0)
        {
            wrong++;
            printf("  FAIL: %-8s %u of %u:", mc->name, mc->wrong, mc->cases);
            print_bits(mc->left_on);
            printf(" (first %s)\n", mc->first);
        }
    }
    printf("%d mnemonics, %u cases, %d mnemonics wrong\n", s_count, cases, wrong);
    cJSON_Delete(root);
    nd500_machine_free(&m);
    return (wrong == 0 && complete && cases != 0) ? 0 : 1;
}
