/*
 * cpu_instr.c - instruction fetch, decode and operand addressing (14 modes)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include "cpu_protos.h"
#include "../machine/machine_protos.h"
#include "nd500_instructions.h"
#include "nd500_replaced_status.h"
#include "nd500_mmu.h"
#include "instruction_helpers.h"
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/* =======================================================
 * INSTRUCTION PREFIX FLAGS
 * =======================================================
 * Matches C# InstructionPrefixes enum in Enums.cs
 * Used to determine which data types an instruction supports
 */
#define ND500_PREFIX_BI   0x01   /* Bit field */
#define ND500_PREFIX_BY   0x02   /* Byte (8-bit) */
#define ND500_PREFIX_H    0x04   /* Halfword (16-bit) */
#define ND500_PREFIX_W    0x08   /* Word (32-bit) */
#define ND500_PREFIX_F    0x10   /* Float (32-bit) */
#define ND500_PREFIX_D    0x20   /* Double (64-bit) */
#define ND500_PREFIX_R_N  0x40   /* Register number in opcode */

/* =======================================================
 * MMU-AWARE MEMORY ACCESS HELPERS
 * =======================================================
 * These functions handle MMU translation automatically when enabled.
 * They provide a clean abstraction for instruction implementations.
 */

/**
 * Read 8-bit value with MMU translation
 * @param cpu   CPU state (for MMU translation)
 * @param vaddr Virtual address to read from
 * @param is_write 0 for read, 1 for write access (for permission checking)
 * @param is_instruction 1 for instruction fetch, 0 for data access
 * @return Physical memory contents
 */
static inline uint8_t mmu_read8(Nd500Cpu* cpu, uint32_t vaddr, int is_write, int is_instruction) {
    if (!cpu || !cpu->machine) return 0;
    if (!is_instruction) nd500_data_address(cpu, vaddr, false);

    /* Translate virtual -> physical if MMU enabled */
    uint32_t paddr = vaddr;
    if (cpu->machine->mmu_enabled) {
        paddr = nd500_mmu_translate(cpu, vaddr, is_write, is_instruction);
        /* A FAILED TRANSLATE RETURNS THE VIRTUAL ADDRESS, so reading at paddr
         * would read physical memory at the virtual address and hand the decoder
         * a byte the machine never fetched. The write side of this file has
         * checked this since the exec-argv corruption; the read side did not.
         * The C# checks the same thing on entry to its fetch path
         * (CpuND500.Memory.cs, the fetch guards). */
        if (nd500_trap_occurred() || cpu->instr_aborted) return 0;
    }

    /* Access physical memory via bus (no further translation) */
    uint8_t byte = nd500_bus_read8(cpu->machine, paddr);
    return byte;
}

/**
 * Write 8-bit value with MMU translation
 */
/* Opt-in write-watch (ND500X_NC_WWATCH) for the NC crash record range. Logs any
 * store whose virtual address falls in [WWATCH_LO, WWATCH_HI). Off by default. */
#define NC_WWATCH_LO 0x1802A1B0u
#define NC_WWATCH_HI 0x1802A1D0u
static inline void nc_wwatch(Nd500Cpu* cpu, uint32_t vaddr, int width, uint32_t val) {
    static _Atomic int mode_once = -1;
    int mode = mode_once;
    if (mode < 0) mode_once = mode = nd500_settings()->nc_wwatch;
    if (!mode) return;
    if (vaddr >= NC_WWATCH_LO && vaddr < NC_WWATCH_HI) {
        fprintf(stderr, "[WWATCH] instr=%llu PC~=%08X w%d [%08X] <- %0*X\n",
                (unsigned long long)cpu->instruction_count, cpu->PC, width,
                vaddr, width/4, val);
        fflush(stderr);
    }
}

static inline void mmu_write8(Nd500Cpu* cpu, uint32_t vaddr, uint8_t val) {
    if (!cpu || !cpu->machine) return;
    nd500_data_address(cpu, vaddr, true);
    nc_wwatch(cpu, vaddr, 8, val);

    uint32_t paddr = vaddr;
    if (cpu->machine->mmu_enabled) {
        paddr = nd500_mmu_translate(cpu, vaddr, 1, 0); /* is_write=1, is_instruction=0 */
        /* Translation fault: MUST NOT commit - paddr == vaddr here, so the
         * store would land at the untranslated address AS PHYSICAL memory.
         * (Root cause of the exec-argv byte corrupting a context block:
         * a demand-fault mid arg-copy fell through and wrote the argument
         * byte at phys=vaddr.) Handler clears trap state synchronously,
         * so check the per-instruction abort flag too. */
        if (nd500_trap_occurred() || cpu->instr_aborted) return;
    }

    { nd500_ptewatch_wr(cpu->PC, vaddr, paddr, val, 8); }
    /* Kernel path-copy tracer (env ND500X_SLASHDBG) - see write_memory_8. */
    {
        static _Atomic int sld = -1;
        if (sld < 0) sld = nd500_settings()->slashdbg;
        if (sld && cpu->CED == 0 && val == 0x2F) {
            static unsigned n = 0;
            if (n++ < 60)
                fprintf(stderr, "[SLASH] mmu_w8 vaddr=0x%08X paddr=0x%08X PC=0x%08X\n",
                        vaddr, paddr, cpu->PC);
        }
    }
    nd500_bus_write8(cpu->machine, paddr, val);
}

/* True when a data access of `span` bytes crosses a 2 KB page. The next page can
 * be in any frame, so such an access is made by the helpers of
 * instruction_helpers.c, which translate each page (see nd_crosses_page there). */
static inline int mmu_span_crosses(const Nd500Cpu* cpu, uint32_t vaddr, uint32_t span) {
    return cpu->machine->mmu_enabled && (vaddr & (uint32_t)(NBPG - 1)) + span > (uint32_t)NBPG;
}

/**
 * Read 16-bit value with MMU translation
 */
static inline uint16_t mmu_read16(Nd500Cpu* cpu, uint32_t vaddr, int is_write, int is_instruction) {
    if (!cpu || !cpu->machine) return 0;
    if (!is_instruction) nd500_data_address(cpu, vaddr, false);
    if (!is_instruction && mmu_span_crosses(cpu, vaddr, 2)) return nd500_read_memory_16(cpu, vaddr);

    uint32_t paddr = vaddr;
    if (cpu->machine->mmu_enabled) {
        paddr = nd500_mmu_translate(cpu, vaddr, is_write, is_instruction);
        /* Same reason as mmu_read8 above: a failed translate returns the
         * VIRTUAL address, and reading there hands the decoder a byte the
         * machine never fetched. The write side has always checked. */
        if (nd500_trap_occurred() || cpu->instr_aborted) return 0;
    }

    /* Latched like every other ND500X_UDATADBG site (instruction_helpers.c
     * 309/554/648/685). Unlatched, this ran a full getenv - environment scan
     * plus strcmp per entry - on every kernel-domain read of the _Udata
     * window, which NDIX does constantly. */
    {
        static _Atomic int udbg = -1;
        if (udbg < 0) udbg = nd500_settings()->udatadbg;
        if (udbg && cpu->CED == 0 && vaddr >= 0xF0000000u)
            printf("[UDATA16] PC=0x%08X CED=0 read16 vaddr=0x%08X paddr=0x%08X\n",
                   cpu->PC, vaddr, paddr);
    }
    return nd500_bus_read16(cpu->machine, paddr);
}

/**
 * Write 16-bit value with MMU translation
 */
static inline void mmu_write16(Nd500Cpu* cpu, uint32_t vaddr, uint16_t val) {
    if (!cpu || !cpu->machine) return;
    nd500_data_address(cpu, vaddr, true);
    nc_wwatch(cpu, vaddr, 16, val);
    if (mmu_span_crosses(cpu, vaddr, 2)) { nd500_write_memory_16(cpu, vaddr, val); return; }

    uint32_t paddr = vaddr;
    if (cpu->machine->mmu_enabled) {
        paddr = nd500_mmu_translate(cpu, vaddr, 1, 0);
        if (nd500_trap_occurred() || cpu->instr_aborted) return;  /* see mmu_write8 */
    }

    { nd500_ptewatch_wr(cpu->PC, vaddr, paddr, val, 16); }
    nd500_bus_write16(cpu->machine, paddr, val);
}

/**
 * Read 32-bit value with MMU translation
 */
static inline uint32_t mmu_read32(Nd500Cpu* cpu, uint32_t vaddr, int is_write, int is_instruction) {
    if (!cpu || !cpu->machine) return 0;
    if (!is_instruction) nd500_data_address(cpu, vaddr, false);
    if (!is_instruction && mmu_span_crosses(cpu, vaddr, 4)) return nd500_read_memory_32(cpu, vaddr);

    uint32_t paddr = vaddr;
    if (cpu->machine->mmu_enabled) {
        paddr = nd500_mmu_translate(cpu, vaddr, is_write, is_instruction);
        /* Same reason as mmu_read8 above: a failed translate returns the
         * VIRTUAL address, and reading there hands the decoder a byte the
         * machine never fetched. The write side has always checked. */
        if (nd500_trap_occurred() || cpu->instr_aborted) return 0;
    }

    /* Latched - see mmu_read16 above. */
    {
        static _Atomic int udbg = -1;
        if (udbg < 0) udbg = nd500_settings()->udatadbg;
        if (udbg && cpu->CED == 0 && vaddr >= 0xF0000000u)
            printf("[UDATA32] PC=0x%08X CED=0 read32 vaddr=0x%08X paddr=0x%08X\n",
                   cpu->PC, vaddr, paddr);
    }
    return nd500_bus_read32(cpu->machine, paddr);
}

/**
 * Write 32-bit value with MMU translation
 */
static inline void mmu_write32(Nd500Cpu* cpu, uint32_t vaddr, uint32_t val) {
    if (!cpu || !cpu->machine) return;
    nd500_data_address(cpu, vaddr, true);
    nc_wwatch(cpu, vaddr, 32, val);
    if (mmu_span_crosses(cpu, vaddr, 4)) { nd500_write_memory_32(cpu, vaddr, val); return; }

    uint32_t paddr = vaddr;
    if (cpu->machine->mmu_enabled) {
        paddr = nd500_mmu_translate(cpu, vaddr, 1, 0);
        if (nd500_trap_occurred() || cpu->instr_aborted) return;  /* see mmu_write8 */
    }

    nd500_bus_write32(cpu->machine, paddr, val);
}

/* ======================================================= */

typedef struct InstrMeta {
    uint16_t opcode;
    char mnemonic[16];
    uint8_t operands;
    uint8_t prefixes_mask;
    uint8_t variant;
    uint8_t has_variable_operands;  /* 1 if instruction accepts variable operands (CALL, CALLG, POLY) */
    uint32_t op_templates[4];
    uint32_t replaced_status;       /* ST1 bits the instruction sets or resets (6.5.1) */
} InstrMeta;

static InstrMeta* g_table = NULL;
static size_t g_table_count = 0;

/**
 * Determine data type from prefixes_mask and variant number.
 * Matches C# DetermineDataType() algorithm exactly.
 *
 * The algorithm builds a list of supported data types from the prefix bits,
 * then indexes into that list using (variant % count).
 *
 * @param prefixes_mask  Bitmask of supported data types (BI|BY|H|W|F|D)
 * @param variant        Variant number from dispatch table
 * @param uses_float     Output: true if this is a float/double type (uses A/E registers)
 * @return The data type enum value
 */
static Nd500DataType determine_datatype_from_prefixes(uint8_t prefixes_mask, uint8_t variant, bool *uses_float) {
    Nd500DataType types[6];
    int count = 0;

    /* Build type list in order: BI, BY, H, W, F, D */
    if (prefixes_mask & ND500_PREFIX_BI) types[count++] = ND500_DTYPE_BIT;        /* BI uses BIT addressing */
    if (prefixes_mask & ND500_PREFIX_BY) types[count++] = ND500_DTYPE_BYTE;
    if (prefixes_mask & ND500_PREFIX_H)  types[count++] = ND500_DTYPE_HALFWORD;
    if (prefixes_mask & ND500_PREFIX_W)  types[count++] = ND500_DTYPE_WORD;
    if (prefixes_mask & ND500_PREFIX_F)  types[count++] = ND500_DTYPE_FLOAT;      /* Float uses A registers */
    if (prefixes_mask & ND500_PREFIX_D)  types[count++] = ND500_DTYPE_DOUBLEWORD;

    if (count == 0) {
        *uses_float = false;
        return ND500_DTYPE_WORD;  /* Default */
    }

    int idx = variant % count;

    /* Determine if this is a float type */
    /* Float is present when F bit is set, and we've cycled past integer types */
    int int_count = 0;
    if (prefixes_mask & ND500_PREFIX_BI) int_count++;
    if (prefixes_mask & ND500_PREFIX_BY) int_count++;
    if (prefixes_mask & ND500_PREFIX_H)  int_count++;
    if (prefixes_mask & ND500_PREFIX_W)  int_count++;

    *uses_float = (idx >= int_count) && (prefixes_mask & (ND500_PREFIX_F | ND500_PREFIX_D));

    return types[idx];
}

int nd500_instr_load_default(void) {
    /* Minimal seed: unknown */
    if (g_table) return 0;
    g_table = (InstrMeta*)calloc(1, sizeof(InstrMeta));
    if (!g_table) return -1;
    g_table[0].opcode = 0xFFFF;
    strcpy(g_table[0].mnemonic, "???");
    g_table[0].operands = 0;
    g_table_count = 1;
    return 0;
}

/* operands[] holds every 8-bit operand_count, so loops over operand_count need
 * no second bound. */
_Static_assert(ND500_MAX_OPERANDS > UINT8_MAX, "operands[] holds every 8-bit operand_count");

static InstrMeta g_fallback_unknown = {.opcode = 0xFFFF, .mnemonic = "???"};

/* Direct-mapped opcode -> metadata index, the same shape as the exec dispatch
 * table g_instr_exec_table[65536] in nd500_instructions.c.
 *
 * lookup() used to scan all 1078 rows linearly, and it is called about four
 * times per emulated instruction (mnemonic, operand count, has_rn, ...). A
 * callgrind profile of an NDIX boot put lookup at 64.9% of ALL executed host
 * instructions - 20.8 billion of 32 billion - far and away the hottest thing
 * in the emulator.
 *
 * Measured on the real table, 20M lookups, against the linear scan:
 *
 *   pattern    scan       this      binary search   compact 2-range index
 *   skewed     39.08 ns   1.51 ns   37.88 ns        4.25 ns
 *   uniform   189.31 ns   1.64 ns   62.45 ns        4.06 ns
 *
 * The 512 KB of pointers costs nothing in practice: only the opcodes real code
 * executes are ever touched, so the resident working set is a few cache lines.
 * A 2 KB index covering just the two live opcode ranges (0x00xx and
 * 0xFCxx-0xFFxx, which is where all 1048 of them are) was 2.8x SLOWER despite
 * fitting in L1, because it needs a range branch that mispredicts, while this
 * is a single branch-free load.
 *
 * FIRST row wins, exactly as the linear scan did. 22 opcodes appear more than
 * once in the table (clr, neg, laddr, rladdr); the duplicate rows differ only
 * in the variant field, so this preserves the previous behaviour byte for
 * byte. */
static const InstrMeta* g_meta_index[65536];
static int g_meta_index_built;   /* 0 no, 1 a thread builds it, 2 ready */

static void build_meta_index(void) {
    /* Map generated table to our simple view */
    InstrMeta* t = (InstrMeta*)calloc(g_nd500_instrs_count, sizeof(InstrMeta));
    if (!t) {
        nd500_instr_load_default();
    } else {
        for (size_t i = 0; i < g_nd500_instrs_count; ++i) {
            t[i].opcode = g_nd500_instrs[i].opcode;
            snprintf(t[i].mnemonic, sizeof(t[i].mnemonic), "%s", g_nd500_instrs[i].mnemonic);
            t[i].operands = g_nd500_instrs[i].operands;
            t[i].prefixes_mask = g_nd500_instrs[i].prefixes_mask;
            t[i].variant = g_nd500_instrs[i].variant;
            t[i].has_variable_operands = g_nd500_instrs[i].has_variable_operands;
            for (int j = 0; j < 4; j++) t[i].op_templates[j] = g_nd500_instrs[i].op_templates[j];
            t[i].replaced_status = nd500_replaced_status_of(g_instr_exec_table[t[i].opcode]);
        }
        g_table = t;
        g_table_count = g_nd500_instrs_count;
    }
    for (size_t i = 0; i < g_table_count; ++i) {
        uint16_t op = g_table[i].opcode;
        if (!g_meta_index[op]) g_meta_index[op] = &g_table[i];
    }
}

/* The first thread builds the index; one that comes meanwhile waits for it. */
__attribute__((noinline)) static void meta_index_once(void) {
    int state = 0;
    if (__atomic_compare_exchange_n(&g_meta_index_built, &state, 1, 0, __ATOMIC_ACQUIRE,
                                    __ATOMIC_ACQUIRE)) {
        build_meta_index();
        __atomic_store_n(&g_meta_index_built, 2, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&g_meta_index_built, __ATOMIC_ACQUIRE) != 2) { }
}

static const InstrMeta* lookup(uint16_t opcode) {
    if (__builtin_expect(__atomic_load_n(&g_meta_index_built, __ATOMIC_ACQUIRE) != 2, 0)) meta_index_once();

    const InstrMeta* m = g_meta_index[opcode];
    return m ? m : &g_fallback_unknown;
}

const char* nd500_instr_mnemonic(uint16_t opcode) {
    return lookup(opcode)->mnemonic;
}

/* Says whether the machine this CPU is set to has the instruction code. CES=: (FE56) and
 * CAS=: (FE57) are in the table from the microprogram of the ND-500. The ND-5000 has other
 * routines for them (STORCES at 001146B and STORCAS at 001150B of MICRO-5800-A30) which have
 * not been read to the end, so there the code is answered as an illegal instruction code, as
 * it was before the two were added. */
static inline bool nd500_instr_in_machine(const Nd500Cpu* cpu, uint16_t opcode) {
    return (opcode & 0xFFFEu) != 0xFE56u || cpu->generation == ND500_GENERATION_ND500;
}

int nd500_instr_opcode_length(uint16_t opcode) {
    /* Determine opcode byte length:
     * - Opcodes 0x00xx (0-255) are 1-byte in memory (just the low byte)
     * - Opcodes 0xFCxx-0xFFxx are 2-byte in memory
     */
    return ((opcode >> 8) >= 0xFC) ? 2 : 1;
}

int nd500_instr_operand_count(uint16_t opcode) {
    return lookup(opcode)->operands;
}

int nd500_instr_has_rn(uint16_t opcode) {
    /* R_N bit is 0x40 in prefixes; check mask if present */
    const InstrMeta* im = lookup(opcode);
    return (im->prefixes_mask & 0x40) ? 1 : 0;
}

char nd500_instr_default_dtype(uint16_t opcode) {
    const InstrMeta* im = lookup(opcode);
    if (im->prefixes_mask & 0x08) return 'W';
    if (im->prefixes_mask & 0x02) return 'B';
    if (im->prefixes_mask & 0x04) return 'H';
    return 'W';
}

int nd500_instr_dest_reg(uint16_t opcode) {
    /* Heuristic: low 2 bits select r1..r4 when R_N applies */
    if (!nd500_instr_has_rn(opcode)) return -1;
    return (int)((opcode & 0x0003));
}

uint8_t nd500_instr_prefixes_mask(uint16_t opcode) {
    const InstrMeta* im = lookup(opcode);
    return im->prefixes_mask;
}

uint8_t nd500_instr_variant(uint16_t opcode) {
    const InstrMeta* im = lookup(opcode);
    return im->variant;
}

const char* nd500_instr_dtype_prefix(uint16_t opcode) {
    /* Map variant number to data type prefix */
    /* Typical order: BI=0, BY=1, H=2, W=3, F=4, D=5 */
    const InstrMeta* im = lookup(opcode);
    uint8_t mask = im->prefixes_mask;
    uint8_t var = im->variant;

    /* Count which data types are available and map variant to type */
    int idx = 0;
    if (mask & 0x01) { if (var == idx++) return "bi"; } /* BI */
    if (mask & 0x02) { if (var == idx++) return "by"; } /* BY */
    if (mask & 0x04) { if (var == idx++) return "h"; }  /* H */
    if (mask & 0x08) { if (var == idx++) return "w"; }  /* W */
    if (mask & 0x10) { if (var == idx++) return "f"; }  /* F */
    if (mask & 0x20) { if (var == idx++) return "d"; }  /* D */

    /* Default to 'w' if no match */
    return "w";
}

int nd500_instr_is_branch(uint16_t opcode) {
    /* Branch/call instructions have operand 0 with direct encoding (O_DIR bit set) */
    return nd500_instr_operand_is_direct(opcode, 0);
}

int nd500_instr_operand_is_direct(uint16_t opcode, uint8_t operand_idx) {
    /* Check operandTemplates O_DIR bit (0x20000) for this operand */
    const InstrMeta* im = lookup(opcode);
    if (operand_idx >= 4) return 0;
    uint32_t tmpl = im->op_templates[operand_idx];
    return (tmpl & 0x20000) ? 1 : 0;
}

/* Forward declarations */
static uint32_t compute_effective_address(Nd500Cpu* cpu, Nd500OperandDecoded* op, Nd500DataType dtype, int peek);
static void address_operand(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi,
                            Nd500OperandDecoded* op, uint8_t operand_idx, int peek);
static uint32_t get_operand_value32(const Nd500OperandDecoded* op);
static uint32_t get_short_embedded(const Nd500OperandDecoded* op);

/*
 * The data type an operand is addressed at. Most instructions have one type for
 * all operands, the one their prefix names. The conversions do not:
 * ND-05.009.4 15.2 gives "t1 t2CONV <source/r/t1>,<dest/w/t2>", so the prefix
 * (t1) is the source's type and the destination (operand 1) has the type the
 * opcode names. A post-indexed destination is scaled by that type: BI counts
 * bits, BY bytes, H halfwords, W and F words, D doublewords.
 *
 * The other formats of ND-05.009.4 with an operand that is not of the prefix
 * type (operand numbers as the handlers count them):
 *   t SHL, t SHR        <operand/rw/t>,<shiftcount/r/BY>             1: BY
 *   GETBI PUTBI CLEBI SETBI  <operand/./t>,<bit no/r/BY>             1: BY
 *   GETBF PUTBF         <operand/./t>,<bit no/r/BY>,<field size/r/BY> 1, 2: BY
 *   tn AXI              <a/r/t>,<i/r/W>                              1: W
 *   t SMOVN             <source>,<dest>,<m/r/W>                      2: W
 *   tn SFILLN           <dest/w/t/I2>,<m/r/W>                        1: W
 *   tn POLY             <x/r/t>,<m/s/BY>,<cm/r/t>,...                1: BY
 *   t BMOVE             <source/r/t>,<dest/w/t>,<m/r/W>              2: W
 *   FREEB               <log size/r/BY>,<element/s/W>                0: BY
 *   Wn GETB             <log size/r/BY>                              0: BY
 *   H RIOM              <ND-100 addr/r/W>,<buffer/w/H>,<number/r/W>  0, 2: W
 */
static Nd500DataType operand_data_type(uint16_t opcode, uint8_t operand_idx,
                                       Nd500DataType instruction_type) {
    if (operand_idx == 1) {
        if ((opcode >= 0xFCA8 && opcode <= 0xFCAA) ||      /* SHL */
            (opcode >= 0xFCAB && opcode <= 0xFCAD) ||      /* SHA */
            (opcode >= 0xFCAE && opcode <= 0xFCB0) ||      /* SHR */
            (opcode >= 0xFCB4 && opcode <= 0xFCBB) ||      /* GETBI */
            (opcode >= 0xFDD0 && opcode <= 0xFDD3) ||      /* GETBI */
            (opcode >= 0xFDD4 && opcode <= 0xFDDF) ||      /* PUTBI */
            (opcode >= 0xFE7D && opcode <= 0xFE82) ||      /* CLEBI, SETBI */
            (opcode >= 0xFDE0 && opcode <= 0xFDF7) ||      /* GETBF, PUTBF */
            (opcode >= 0xFCE0 && opcode <= 0xFCE7)) {      /* POLY */
            return ND500_DTYPE_BYTE;
        }
        if ((opcode >= 0xFCC0 && opcode <= 0xFCC7) ||      /* AXI */
            (opcode >= 0xFD94 && opcode <= 0xFDAB)) {      /* SFILLN */
            return ND500_DTYPE_WORD;
        }
    }
    if (operand_idx == 0) {
        if (opcode == 0xFDB6 || (opcode >= 0xFE4C && opcode <= 0xFE4F)) {
            return ND500_DTYPE_BYTE;                       /* FREEB, GETB */
        }
        if (opcode == 0xFE76) return ND500_DTYPE_WORD;     /* RIOM */
    }
    if (operand_idx == 2) {
        if (opcode >= 0xFDE0 && opcode <= 0xFDF7) return ND500_DTYPE_BYTE;  /* GETBF, PUTBF */
        if (opcode == 0xFD20 || (opcode >= 0xFE78 && opcode <= 0xFE7B)) {
            return ND500_DTYPE_WORD;                       /* BMOVE */
        }
        if (opcode == 0xFE76) return ND500_DTYPE_WORD;     /* RIOM */
        if (opcode >= 0xFD76 && opcode <= 0xFD7B) return ND500_DTYPE_WORD;  /* SMOVN */
        return instruction_type;
    }
    if (operand_idx != 1) return instruction_type;
    switch (opcode) {
        case 0xFD49: case 0xFD4E: case 0xFD53: case 0xFD58: case 0xFD5D:
            return ND500_DTYPE_BIT;          /* BICONV */
        case 0xFD44: case 0xFD4F: case 0xFD54: case 0xFD59: case 0xFD5E:
            return ND500_DTYPE_BYTE;         /* BYCONV */
        case 0xFD45: case 0xFD4A: case 0xFD55: case 0xFD5A: case 0xFD5F:
            return ND500_DTYPE_HALFWORD;     /* HCONV */
        case 0xFD46: case 0xFD4B: case 0xFD50: case 0xFD5B: case 0xFD60:
        case 0xFDC7: case 0xFDC8:
            return ND500_DTYPE_WORD;         /* WCONV, ENTIER (F or D source, word destination) */
        case 0xFD47: case 0xFD4C: case 0xFD51: case 0xFD56: case 0xFD61:
            return ND500_DTYPE_FLOAT;        /* FCONV */
        case 0xFD48: case 0xFD4D: case 0xFD52: case 0xFD57: case 0xFD5C:
            return ND500_DTYPE_DOUBLEWORD;   /* DCONV */
        default:
            return instruction_type;
    }
}

/* What an instruction does with an operand, as far as descriptor addressing asks. */
typedef enum OperandUse {
    OPERAND_DATA,           /* read, written or both: DESC counts the index register once */
    OPERAND_ADDRESS,        /* only the address is wanted: "/aa/" in ND-05.009.4, no count */
    OPERAND_DESCRIPTOR      /* itself the address of a descriptor: DESC is illegal (14.1, 17) */
} OperandUse;

/*
 * The use of one operand, from the formats of ND-05.009.4. FREEB is the one that is not marked /aa/:
 * "Write access to the <element> is required, but if <element> is addressed with a DESC prefix, the
 * index register is not updated" (15.14).
 */
static OperandUse operand_use(uint16_t opcode, uint8_t operand_idx) {
    if (opcode == 0xC3u || opcode == 0xB5u) {                    /* CALL, CALLG */
        return (operand_idx >= 2u) ? OPERAND_ADDRESS : OPERAND_DATA;
    }
    if (opcode == 0xFDB6u) {                                     /* FREEB */
        return (operand_idx == 1u) ? OPERAND_ADDRESS : OPERAND_DATA;
    }
    const char* name = nd500_instr_mnemonic(opcode);
    if (name == NULL) return OPERAND_DATA;

    static const char* const address_first[] = {"laddr", "rladdr", "bladdr", "chain", "phyladr"};
    if (operand_idx == 0u) {
        for (size_t i = 0; i < sizeof address_first / sizeof address_first[0]; i++) {
            if (strcmp(name, address_first[i]) == 0) return OPERAND_ADDRESS;
        }
    }

    /* The string and decimal instructions: how many operands are descriptors, and which operand
     * is a translation table, "addressed directly, not via an implicit descriptor" (14.1). */
    static const struct {
        const char* name;
        uint8_t     descriptors;
        uint8_t     table;         /* 0: none */
    } implicit[] = {
        {"smove", 2, 0},  {"smvwh", 2, 0},  {"smvun", 2, 0},   {"smvtr", 2, 2},  {"smvtu", 2, 2},
        {"smovn", 2, 0},  {"sfill", 1, 0},  {"sfilln", 1, 0},  {"scomp", 2, 0},  {"scotr", 2, 2},
        {"scopa", 2, 0},  {"scopt", 2, 2},  {"sskip", 1, 0},   {"sloca", 1, 0},  {"sscan", 1, 2},
        {"sspan", 1, 2},  {"smatch", 2, 0}, {"sspar", 1, 0},   {"schpar", 1, 0},
        {"padd", 3, 0},   {"paddr", 3, 0},  {"psub", 3, 0},    {"psubr", 3, 0},  {"pmpy", 3, 0},
        {"pmpyr", 3, 0},  {"pcomp", 2, 0},  {"pshift", 2, 0},  {"pshiftr", 2, 0},
        {"ppack", 2, 0},  {"ppackr", 2, 0}, {"pupack", 2, 0},  {"pupackr", 2, 0},
        {"pwconv", 1, 0}, {"wpconv", 1, 0},
    };
    for (size_t i = 0; i < sizeof implicit / sizeof implicit[0]; i++) {
        if (strcmp(name, implicit[i].name) == 0) {
            if (operand_idx < implicit[i].descriptors) return OPERAND_DESCRIPTOR;
            if (implicit[i].table != 0u && operand_idx == implicit[i].table) return OPERAND_ADDRESS;
            return OPERAND_DATA;
        }
    }
    return OPERAND_DATA;
}

static Nd500AddrMode classify_mode(uint8_t addr_code) {
    uint8_t top = (addr_code & 0xC0) >> 6;
    if (top == 0x00) return ND500_ADDR_CONSTANT_SHORT;
    if (top == 0x01) return ND500_ADDR_LOCAL_SHORT;
    if (top == 0x02) return ND500_ADDR_RECORD_SHORT;
    /* 0x3? extended - map common explicit encodings */
    if (addr_code == 0xC4) return ND500_ADDR_ABSOLUTE;            /* $address (word) */
    if ((addr_code >= 0xC1 && addr_code <= 0xC3)) return ND500_ADDR_LOCAL; /* b.N (1,2,4) */
    if ((addr_code >= 0xC5 && addr_code <= 0xC7)) return ND500_ADDR_LOCAL_IND; /* @b.N */
    if ((addr_code >= 0xC9 && addr_code <= 0xCB)) return ND500_ADDR_RECORD; /* r.N */
    if ((addr_code >= 0xD0 && addr_code <= 0xD3)) return ND500_ADDR_REGISTER; /* r1-r4 */
    if ((addr_code >= 0xD4 && addr_code <= 0xDF)) return ND500_ADDR_LOCAL_PI; /* b.N+ */
    if ((addr_code >= 0xE0 && addr_code <= 0xE3)) return ND500_ADDR_ABSOLUTE_PI; /* $addr+ */
    if ((addr_code >= 0xE4 && addr_code <= 0xEF)) return ND500_ADDR_LOCAL_IND_PI; /* @b.N+ */
    if ((addr_code >= 0xF0 && addr_code <= 0xF3)) return ND500_ADDR_DESCRIPTOR; /* DESC reg */
    if (addr_code >= 0xF4) return ND500_ADDR_PREINDEXED; /* rN.(disp), F4..FF (addr_code is 8-bit) */
    if (addr_code == 0xC8) return ND500_ADDR_ALTERNATIVE; /* ALT prefix (standalone if not pre-parsed) */
    if ((addr_code >= 0xCC && addr_code <= 0xCF)) return ND500_ADDR_CONSTANT; /* immediate const (1,2,4,8) */
    return ND500_ADDR_UNKNOWN;
}

static uint8_t data_part_size(uint8_t ac) {
    if (ac < 0xC0) return 0; /* short codes have no extra bytes */
    if (ac == 0xC8) return 0; /* ALT */
    if (ac >= 0xD0 && ac <= 0xD3) return 0; /* REGISTER */
    if (ac >= 0xF0 && ac <= 0xF3) return 0; /* DESCRIPTOR */
    if (ac == 0xC1 || ac == 0xC5 || ac == 0xC9 || ac == 0xCD ||
        (ac >= 0xD4 && ac <= 0xD7) ||
        (ac >= 0xE4 && ac <= 0xE7) ||
        (ac >= 0xF4 && ac <= 0xF7)) return 1; /* byte */
    if (ac == 0xC2 || ac == 0xC6 || ac == 0xCA || ac == 0xCE ||
        (ac >= 0xD8 && ac <= 0xDB) ||
        (ac >= 0xE8 && ac <= 0xEB) ||
        (ac >= 0xF8 && ac <= 0xFB)) return 2; /* halfword */
    if (ac == 0xCC) return 8; /* double */
    return 4; /* default word */
}

/* One byte of the instruction stream, for the decoder.
 *
 * Two ways to decode, and they must not be mixed up:
 *  - EXECUTION (peek == 0) fetches through nd500_mmu_translate. A fetch can
 *    fault, and that fault belongs to the machine: it is raised and the
 *    instruction is aborted, as the hardware does.
 *  - A LISTING (peek != 0: disassembler, debugger, DAP) is not the machine
 *    fetching anything. It reads through nd500_mmu_peek_space, which never
 *    traps and never changes state, in the PROGRAM table of the running domain
 *    (CED, the domain nd500_mmu_translate uses). A byte that is not mapped
 *    sets *failed and the decode reports failure.
 * Before this split a listing used the execution path. The trap state is
 * sticky and mmu_read8 returns 0 while it is set, so after the first operand
 * whose effective address could not be read every later byte of the listing
 * came out as 00 (measured 2026-11-03 on BM-OPERATOR-B02:DOM at 0x100760F2,
 * after `w move #...,IND(b.64)`), and a listing on a live machine left it a
 * trap the CPU never raised. */
static inline uint8_t decode_fetch8(Nd500Machine* m, uint32_t vaddr, int peek, int* failed) {
    if (!m->cpu) {
        /* No CPU linked yet: direct physical access */
        return nd500_bus_read8(m, vaddr);
    }
    if (!peek) {
        return mmu_read8(m->cpu, vaddr, 0, 1); /* is_write=0, is_instruction=1 */
    }
    uint32_t paddr = vaddr;
    if (m->mmu_enabled) {
        paddr = nd500_mmu_peek_space(m->cpu, vaddr, (uint8_t)m->cpu->CED, 1);
        if (paddr == 0xFFFFFFFFu) {
            *failed = 1;
            return 0;
        }
    }
    return nd500_bus_read8(m, paddr);
}

static uint8_t read_data_part(Nd500Machine* m, uint32_t base, uint8_t addr_code, uint8_t* out, uint8_t out_cap,
                              int peek, int* failed) {
    uint8_t len = data_part_size(addr_code);
    if (len > out_cap) len = out_cap;
    /* Operand data bytes are part of the instruction stream - use program memory access */
    for (uint8_t i = 0; i < len; ++i) {
        out[i] = decode_fetch8(m, base + i, peek, failed);
    }
    return len;
}

static int decode_at(Nd500Machine* m, uint32_t pc, Nd500FetchedInstruction* out, int peek) {
    if (!m || !out) return -1;
    /* Set by decode_fetch8 when a listing (peek) meets a byte that is not mapped */
    int peek_failed = 0;

    /* Zeroing all of *out per decode was 55.96% of the emulator's entire host
     * instruction count in a callgrind profile of an NDIX boot: 1.42 million
     * decodes x 7392 bytes. 97.7% of the struct is operands[258], sized for
     * CALL's worst case, while ordinary instructions have at most three
     * operands - so nearly all of that zeroing was of slots nothing would read.
     *
     * Clear the fixed fields on either side of the operand array here, and only
     * the operand slots this opcode actually uses further down, once
     * operand_count is known. Slots appended later by the variable-operand path
     * are whole-struct assignments (operands[n] = temp_op), so they carry no
     * stale bytes and need no pre-clearing. */
    {
        const size_t ops_off = offsetof(Nd500FetchedInstruction, operands);
        const size_t ops_end = ops_off + sizeof(out->operands);
        memset(out, 0, ops_off);
        memset((unsigned char*)out + ops_end, 0, sizeof(*out) - ops_end);
    }
    out->address = pc;

    /* Always reset extra_operand_count - prevents stale operands from previous CALL/CALLG */
    if (m->cpu) {
        m->cpu->extra_operand_count = 0;
        if (!peek) {
            memset(m->cpu->descriptor_counts, 0, sizeof m->cpu->descriptor_counts);
            m->cpu->use_alternative_domain = 0;
        }
    }

    /* Fetch opcode with MMU translation if CPU available */
    uint8_t b0 = decode_fetch8(m, pc, peek, &peek_failed);
    uint8_t b1 = decode_fetch8(m, pc + 1, peek, &peek_failed);
    if (peek_failed) return -1;
    /* Determine opcode length:
     * 0x00-0xFB: 1-byte opcodes (stored as single byte, internally mapped to 0x00xx)
     * 0xFC-0xFF: 2-byte opcode prefix (next byte is low part of opcode)
     *
     * Note: The opcode table uses 16-bit values like 0x0041 for TEST,
     * but in memory this is encoded as single byte 0x41.
     * The dispatch table is indexed by the full 16-bit opcode value.
     */
    int oplen = (b0 >= 0xFC) ? 2 : 1;
    uint16_t opcode = (oplen == 2) ? ((uint16_t)b0 << 8) | (uint16_t)b1 : (uint16_t)b0;
    out->opcode = opcode;
    out->opcode_len = (uint8_t)oplen;
    out->mnemonic = nd500_instr_mnemonic(opcode);
    if (m->cpu && !nd500_instr_in_machine(m->cpu, opcode)) out->mnemonic = g_fallback_unknown.mnemonic;

    /* Capture bytes as we read them */
    out->bytes[0] = b0;
    if (oplen == 2) out->bytes[1] = b1;
    /* Set operand_count from table */
    out->operand_count = (uint8_t)nd500_instr_operand_count(opcode);

    /* Clear the operand slots this instruction will use (see the note at the
     * top of this function). Always clear at least four, so a handler that
     * reaches for a fixed slot without consulting operand_count still sees
     * zeros rather than the previous instruction's operand - that costs 112
     * bytes against the 7224 the unconditional memset used to write. */
    {
        size_t nclr = out->operand_count < 4u ? 4u : (size_t)out->operand_count;
        if (nclr > ND500_MAX_OPERANDS) nclr = ND500_MAX_OPERANDS;
        memset(out->operands, 0, nclr * sizeof(out->operands[0]));
    }
    /* For unknown/invalid opcodes, treat as 1 or 2-byte unknown based on opcode_len and return early */
    if (opcode == 0 || !out->mnemonic || strcmp(out->mnemonic, "???") == 0) {
        out->total_len = out->opcode_len;
        return 0;
    }

    /* Extract metadata from InstrMeta table (like C# FetchedInstruction) */
    const InstrMeta* instr_meta = lookup(opcode);
    if (instr_meta) {
        /* Extract target register from opcode low bits (I1-I4, A1-A4, etc.) */
        /* Registers are numbered 1-4 (I1=1, I2=2, I3=3, I4=4) to match C# */
        out->target_register = ((opcode & 0x03) + 1);

        /* Determine data type using unified algorithm (matches C# DetermineDataType)
         * The prefixes_mask tells us which data types are supported (BI|BY|H|W|F|D),
         * and the variant tells us which one to use (variant % type_count).
         * This unified algorithm handles ALL instruction classes correctly.
         */
        bool uses_float = false;
        out->data_type = determine_datatype_from_prefixes(
            instr_meta->prefixes_mask,
            instr_meta->variant,
            &uses_float
        );
        out->uses_float_registers = uses_float;
    } else {
        /* No metadata - defaults */
        out->target_register = 0;
        out->data_type = ND500_DTYPE_WORD;
        out->uses_float_registers = false;
    }
    uint32_t cursor = pc + out->opcode_len;
    uint32_t byte_idx = out->opcode_len;

    /* Helper function to decode a single general operand at cursor position */
    /* Returns cursor advancement */
    #define DECODE_GENERAL_OPERAND(op_ptr, cursor_ptr, byte_idx_ptr) do { \
        Nd500OperandDecoded *_op = (op_ptr); \
        uint8_t _ac; \
        _ac = decode_fetch8(m, *(cursor_ptr), peek, &peek_failed); \
        _op->has_alt_prefix = 0; \
        _op->has_desc_prefix = 0; \
        _op->illegal_prefix = 0; \
        /* Legal are ALT, DESC and ALT(DESC()) (8.2.1). Anything after that is an operand \
         * specifier that traps, and nothing more is read as a prefix. */ \
        while (!_op->illegal_prefix && (_ac == 0xC8 || (_ac >= 0xF0 && _ac <= 0xF3))) { \
            if (*(byte_idx_ptr) < sizeof(out->bytes)) out->bytes[(*byte_idx_ptr)++] = _ac; \
            if (_op->has_desc_prefix || (_ac == 0xC8 && _op->has_alt_prefix)) { \
                _op->illegal_prefix = 1; \
            } \
            if (_ac == 0xC8) { \
                _op->has_alt_prefix = 1; \
            } else { \
                _op->has_desc_prefix = 1; \
                _op->reg = _ac & 0x03; \
            } \
            (*(cursor_ptr)) += 1; \
            _ac = decode_fetch8(m, *(cursor_ptr), peek, &peek_failed); \
        } \
        _op->address_code = _ac; \
        if (*(byte_idx_ptr) < sizeof(out->bytes)) out->bytes[(*byte_idx_ptr)++] = _ac; \
        _op->mode = classify_mode(_ac); \
        if (!_op->has_desc_prefix && (_op->mode == ND500_ADDR_REGISTER || _op->mode == ND500_ADDR_PREINDEXED)) { \
            _op->reg = (_ac & 0x03) + 1; /* 0xD0-D3 -> registers 1-4 (I1-I4) */ \
        } \
        if ((_op->has_alt_prefix || _op->has_desc_prefix) && \
            (_op->mode == ND500_ADDR_REGISTER || _op->mode == ND500_ADDR_CONSTANT || \
             _op->mode == ND500_ADDR_CONSTANT_SHORT)) { \
            _op->illegal_prefix = 1; /* "All address codes except constant and register" */ \
        } \
        if (_op->mode == ND500_ADDR_UNKNOWN) { \
            _op->illegal_prefix = 1; /* 0C0H, 300B, the one address code that is "not used" */ \
        } \
        (*(cursor_ptr)) += 1; \
        if (_op->mode == ND500_ADDR_CONSTANT_SHORT || \
            _op->mode == ND500_ADDR_LOCAL_SHORT || \
            _op->mode == ND500_ADDR_RECORD_SHORT || \
            _op->mode == ND500_ADDR_REGISTER) { \
            _op->data_len = 0; \
        } else if (_op->mode == ND500_ADDR_LOCAL || _op->mode == ND500_ADDR_RECORD || \
                   _op->mode == ND500_ADDR_ABSOLUTE || _op->mode == ND500_ADDR_PREINDEXED || \
                   _op->mode == ND500_ADDR_CONSTANT || _op->mode == ND500_ADDR_LOCAL_IND || \
                   _op->mode == ND500_ADDR_LOCAL_PI || _op->mode == ND500_ADDR_ABSOLUTE_PI || \
                   _op->mode == ND500_ADDR_LOCAL_IND_PI) { \
            _op->data_len = read_data_part(m, *(cursor_ptr), _ac, _op->data, sizeof(_op->data), \
                                           peek, &peek_failed); \
            for (uint8_t _j = 0; _j < _op->data_len && *(byte_idx_ptr) < sizeof(out->bytes); _j++) { \
                out->bytes[(*byte_idx_ptr)++] = _op->data[_j]; \
            } \
            (*(cursor_ptr)) += _op->data_len; \
        } else { \
            _op->data_len = 0; \
        } \
    } while(0)

    /* Helper macro to decode a direct operand (inline data without address code) */
    #define DECODE_DIRECT_OPERAND(op_ptr, cursor_ptr, byte_idx_ptr, op_idx) do { \
        Nd500OperandDecoded *_op = (op_ptr); \
        _op->has_alt_prefix = 0; \
        _op->has_desc_prefix = 0; \
        _op->illegal_prefix = 0; \
        _op->address_code = 0xFE + (op_idx); /* Special marker for direct operands */ \
        _op->mode = ND500_ADDR_CONSTANT; \
        _op->reg = 0; \
        /* Determine size from template bits or variant */ \
        uint32_t _tmpl = lookup(opcode)->op_templates[(op_idx) < 4 ? (op_idx) : 3]; \
        uint8_t _disp_len; \
        /* Determine size from template bits or variant */ \
        /* If exactly ONE size bit is set in template, use that fixed size */ \
        /* If multiple or zero size bits, use variant for size (variable-sized operand) */ \
        uint8_t _size_bits = (_tmpl & 0x1E); /* O_BS=0x02, O_HS=0x04, O_WS=0x08, O_DS=0x10 */ \
        int _popcount = ((_size_bits & 0x02) ? 1 : 0) + ((_size_bits & 0x04) ? 1 : 0) + \
                        ((_size_bits & 0x08) ? 1 : 0) + ((_size_bits & 0x10) ? 1 : 0); \
        if (_popcount == 1) { \
            /* Exactly one size bit - use that fixed size (call/init/entm/entf operand 0) */ \
            if (_size_bits & 0x10) _disp_len = 8;      /* O_DS - double */ \
            else if (_size_bits & 0x08) _disp_len = 4; /* O_WS - word */ \
            else if (_size_bits & 0x04) _disp_len = 2; /* O_HS - halfword */ \
            else _disp_len = 1;                        /* O_BS - byte */ \
        } else { \
            /* Multiple or zero size bits - use variant: 0=byte, 1=half, 2+=word, 4=double */ \
            uint8_t _variant = nd500_instr_variant(opcode); \
            if (_variant == 0) _disp_len = 1; \
            else if (_variant == 1) _disp_len = 2; \
            else if (_variant == 4) _disp_len = 8; \
            else _disp_len = 4; \
        } \
        _op->data_len = _disp_len; \
        for (uint8_t _j = 0; _j < _disp_len; _j++) { \
            _op->data[_j] = decode_fetch8(m, *(cursor_ptr) + _j, peek, &peek_failed); \
            if (*(byte_idx_ptr) < sizeof(out->bytes)) out->bytes[(*byte_idx_ptr)++] = _op->data[_j]; \
        } \
        *(cursor_ptr) += _disp_len; \
    } while(0)

    /* Check if this is a variable operand instruction (CALL, CALLG, POLY) using metadata */
    int is_var_op_instr = lookup(opcode)->has_variable_operands;
    uint8_t arg_count = 0;
    /* 1 when operand 1 (the count) is a constant. POLY needs it: a degree
     * that is not a constant gives no coefficient count to decode. */
    int count_is_constant = 0;

    /* Decode all operands IN ORDER - handle both direct and non-direct */
    for (uint8_t i = 0; i < out->operand_count; ++i) {
        if (nd500_instr_operand_is_direct(opcode, i)) {
            /* Direct operand - read inline data without address code */
            DECODE_DIRECT_OPERAND(&out->operands[i], &cursor, &byte_idx, i);
        } else {
            /* Non-direct operand - read address code and any following data */
            DECODE_GENERAL_OPERAND(&out->operands[i], &cursor, &byte_idx);
        }

        /* For variable operand instructions, extract arg count from operand 1 */
        if (is_var_op_instr && i == 1) {
            Nd500OperandDecoded *arg_count_op = &out->operands[1];
            if (arg_count_op->mode == ND500_ADDR_CONSTANT_SHORT) {
                /* Short constant: value is in address_code lower 6 bits */
                arg_count = arg_count_op->address_code & 0x3F;
                count_is_constant = 1;
            } else if (arg_count_op->mode == ND500_ADDR_CONSTANT && arg_count_op->data_len == 1) {
                /* Extended constant byte */
                arg_count = arg_count_op->data[0];
                count_is_constant = 1;
            }
            /* arg_count can be 0-255, no truncation needed */
        }
    }

    /* For variable operand instructions (CALL/CALLG/POLY): decode additional argument operands */
    /* Store in BOTH fi->operands (for disassembly) and cpu->extra_operands (for execution) */
    if (is_var_op_instr) {
        /* POLY (0xFCE0-0xFCE7): operand 1 is the polynomial DEGREE m, and
         * m+1 coefficients follow (c(m)..c(0)). CALL/CALLG: operand 1 is
         * the argument count itself. */
        uint16_t extra_count = arg_count;
        if (opcode >= 0xFCE0 && opcode <= 0xFCE7) {
            /* ND-05.009.4 12.3: "<m> must always be a positive constant
             * ... otherwise an illegal operand specifier trap condition
             * occurs". With no constant there is no coefficient count, so
             * no coefficient is decoded; nd500_instr_Poly raises the trap. */
            extra_count = count_is_constant ? (uint16_t)arg_count + 1 : 0;
        }
        if (m->cpu) {
            m->cpu->extra_operand_count = 0;
        }
        for (uint16_t i = 0; i < extra_count && i < ND500_MAX_OPERANDS; ++i) {
            /* ALWAYS decode operand to advance cursor (required for correct instruction length) */
            /* This fixes a bug where CALL with >16 operands would have wrong return address */
            Nd500OperandDecoded temp_op;
            DECODE_GENERAL_OPERAND(&temp_op, &cursor, &byte_idx);

            /* Store in fi->operands for disassembly (if space available).
             * operand_count is 8-bit, so the list stops at 255 entries: one more
             * increment would wrap it to 0 and overwrite operand 0. Execution keeps
             * every operand in cpu->extra_operands (16-bit count) below. */
            if (out->operand_count < UINT8_MAX) {
                out->operands[out->operand_count] = temp_op;
                out->operand_count++;
            }
            /* Also store in cpu->extra_operands for execution */
            if (m->cpu && m->cpu->extra_operand_count < ND500_MAX_OPERANDS) {
                m->cpu->extra_operands[m->cpu->extra_operand_count] = temp_op;
                m->cpu->extra_operand_count++;
            }
        }
    }

    #undef DECODE_GENERAL_OPERAND
    #undef DECODE_DIRECT_OPERAND

    /* === Compute effective addresses for all operands === */
    /* This computes final memory addresses where operand data resides */
    /* Must be done AFTER all operands are decoded and requires CPU register state */
    /* data_type is used for post-index scaling in PI modes */
    if (m->cpu) {
        /* An operand is finished before the next one: its descriptor may count an index register
         * that the next one uses. After a trap no further operand is looked at. */
        uint8_t fixed_count = is_var_op_instr ? 2u : out->operand_count;
        for (uint8_t i = 0; i < out->operand_count; ++i) {
            if (!peek && m->cpu->instr_aborted) break;
            if (!peek && i >= fixed_count) break;          /* those are the extra operands below */
            address_operand(m->cpu, out, &out->operands[i], i, peek);
        }
        /* Compute effective addresses for extra operands (CALL/CALLG/POLY arguments) */
        for (uint16_t i = 0; i < m->cpu->extra_operand_count && i < ND500_MAX_OPERANDS; ++i) {
            if (!peek && m->cpu->instr_aborted) break;
            address_operand(m->cpu, out, &m->cpu->extra_operands[i], 2, peek);
            if (!peek && i + 2u < out->operand_count) {
                out->operands[i + 2u] = m->cpu->extra_operands[i];
            }
        }
    } else {
        /* No CPU linked yet - zero the addresses */
        for (uint8_t i = 0; i < out->operand_count; ++i) {
            out->operands[i].effective_address = 0;
        }
    }

    if (peek_failed) return -1;
    out->total_len = (uint32_t)(cursor - pc);
    return 0;
}

int nd500_decode_at(Nd500Machine* m, uint32_t pc, Nd500FetchedInstruction* out) {
    return decode_at(m, pc, out, 0);
}

int nd500_decode_at_peek(Nd500Machine* m, uint32_t pc, Nd500FetchedInstruction* out) {
    return decode_at(m, pc, out, 1);
}

static uint32_t get_operand_value32(const Nd500OperandDecoded* op) {
    /* Big-endian decode (ND-500 is big-endian) */
    uint32_t v = 0;
    if (op->data_len == 1) v = op->data[0];
    else if (op->data_len == 2) v = ((uint32_t)op->data[0] << 8) | (uint32_t)op->data[1];
    else if (op->data_len >= 4) v = ((uint32_t)op->data[0] << 24) | ((uint32_t)op->data[1] << 16) | ((uint32_t)op->data[2] << 8) | (uint32_t)op->data[3];
    return v;
}

static uint32_t get_short_embedded(const Nd500OperandDecoded* op) {
    return (uint32_t)(op->address_code & 0x3F);
}

/*
 * One word of data in the current domain that the addressing needs: an indirect address or a word
 * of a descriptor. Neither follows an ALT prefix (ND-05.009.4 8.14, 8.2.1).
 */
static uint32_t read_data_word(Nd500Cpu* cpu, uint32_t address, int peek) {
    if (!peek) {
        return mmu_read32(cpu, address, 0, 0); /* is_write=0, is_instruction=0 */
    }
    /* A listing: the DATA table of the running domain, trap-free (see
     * decode_fetch8). A pointer that is not mapped gives no address,
     * which every listing already shows as "none" (0). */
    if (mmu_span_crosses(cpu, address, 4)) {
        /* The pointer lies in two pages: each byte has its own frame. */
        uint32_t pointer = 0;
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t pa = nd500_mmu_peek_space(cpu, address + i, (uint8_t)cpu->CED, 0);
            if (pa == 0xFFFFFFFFu) return 0;
            pointer = (pointer << 8) | (uint32_t)nd500_bus_read8(cpu->machine, pa);
        }
        return pointer;
    }
    uint32_t paddr = address;
    if (cpu->machine->mmu_enabled) {
        paddr = nd500_mmu_peek_space(cpu, address, (uint8_t)cpu->CED, 0);
    }
    return (paddr == 0xFFFFFFFFu) ? 0u : nd500_bus_read32(cpu->machine, paddr);
}

/*
 * Adds an index register to an address, in elements of the data type (8.2.2). For a bit it also
 * gives the bit number in the byte.
 */
/* *too_large is set when the index times the element size does not fit in a signed 32-bit
 * number; the address is then of no use. A bit or byte index is not scaled up. */
static uint32_t add_post_index(uint32_t address, int32_t index_value, Nd500DataType dtype,
                               uint8_t* bit_position, bool* too_large) {
    /* Determine scale factor based on data type */
    int scale;
    switch (dtype) {
        case ND500_DTYPE_BIT: {
            /* BIT addressing: index is bit offset, not byte offset
             * Per ND-500 Reference Manual page 133-134:
             * "Post indexing always counts the data elements from the left"
             * bn = 7 - REM(index/8) = 7 - (index % 8)
             *
             * Effective address = base + (bit_index / 8)
             * Bit position = 7 - (bit_index % 8), counting from MSB
             */
            *bit_position = 7 - (uint8_t)(index_value & 0x07);  /* bit position, counted from left */
            address = (uint32_t)((int32_t)address + (index_value >> 3));  /* byte offset = bit_index / 8 */
            return address;  /* Early return - no additional scaling */
        }
        case ND500_DTYPE_BYTE:       scale = 1; break;
        case ND500_DTYPE_HALFWORD:   scale = 2; break;
        case ND500_DTYPE_WORD:       scale = 4; break;
        /* F is a 4-byte data element, and "post indexing always counts
         * the data elements" (ND-500 Reference Manual, quoted above). */
        case ND500_DTYPE_FLOAT:      scale = 4; break;
        case ND500_DTYPE_DOUBLEWORD: scale = 8; break;
        default:                     scale = 1; break;
    }

    int64_t scaled = (int64_t)scale * (int64_t)index_value;
    if (scaled < INT32_MIN || scaled > INT32_MAX) *too_large = true;
    return address + (uint32_t)scaled;
}

/**
 * compute_effective_address - Calculate memory address for an operand
 *
 * This function computes the effective address for LOCAL, RECORD, PREINDEXED,
 * and ABSOLUTE addressing modes according to the ND-500 architecture.
 *
 * CRITICAL BUG FIX (2024-12-12):
 * ==============================
 * Displacements in LOCAL, RECORD, and PREINDEXED modes are UNSIGNED.
 * Previously this code incorrectly treated them as signed, causing addresses
 * like B.172 (encoded as 0xAC) to be interpreted as B.-84, resulting in
 * invalid memory accesses that underflowed segment boundaries.
 *
 * Reference: ND-05.009.4 Section 8.4 "Local addressing"
 * Quote: "Displacement values are treated as unsigned."
 *
 * This applies to:
 *   - LOCAL (0xC1-0xC3): B + unsigned_displacement
 *   - LOCAL_PI (0xD4-0xDF): B + unsigned_displacement + (I[n] * scale)
 *   - LOCAL_IND (0xC5-0xC7): @(B + unsigned_displacement)
 *   - LOCAL_IND_PI (0xE4-0xEF): @(B + unsigned_displacement) + (I[n] * scale)
 *   - RECORD (0xC9-0xCB): R + unsigned_displacement
 *   - PREINDEXED (0xF4-0xFF): I[n] + unsigned_displacement
 *
 * NOTE: Branch displacements (GO, IF*GO, LOOP*) ARE signed and are handled
 * separately in nd500_get_operand_displacement() in nd500_disasm.c.
 *
 * @param cpu   CPU state containing register values (B, R, I[1-4])
 * @param op    Decoded operand with addressing mode and displacement data
 * @param dtype Data type for post-index scaling (BYTE=1, HALF=2, WORD=4, DOUBLE=8)
 * @return      Computed effective address
 */
static uint32_t compute_effective_address(Nd500Cpu* cpu, Nd500OperandDecoded* op, Nd500DataType dtype, int peek) {
    uint32_t address = 0;
    uint32_t displacement = 0;

    /* Initialize bit_position to 0 (LSB) for non-indexed BIT addressing */
    op->bit_position = 0;

    /*
     * Extract displacement value (UNSIGNED, big-endian)
     * Per ND-05.009.4 Section 8.4: "Displacement values are treated as unsigned."
     */
    if (op->data_len == 1) {
        displacement = (uint8_t)op->data[0];
    } else if (op->data_len == 2) {
        displacement = ((uint32_t)op->data[0] << 8) | (uint32_t)op->data[1];  /* Big-endian */
    } else if (op->data_len >= 4) {
        displacement = get_operand_value32(op);
    }

    /* STEP 1: Calculate base address based on addressing mode */
    switch (op->mode) {
        case ND500_ADDR_ABSOLUTE:
        case ND500_ADDR_ABSOLUTE_PI:
            /* Absolute addressing - use displacement as absolute address */
            address = get_operand_value32(op);
            break;

        case ND500_ADDR_LOCAL:
        case ND500_ADDR_LOCAL_PI:
        case ND500_ADDR_LOCAL_IND:
        case ND500_ADDR_LOCAL_IND_PI:
            /* Local addressing - B register + displacement (unsigned) */
            address = cpu->B + displacement;
            break;

        case ND500_ADDR_LOCAL_SHORT:
            /* Local short - B + embedded value * 4 */
            address = cpu->B + (get_short_embedded(op) * 4u);
            break;

        case ND500_ADDR_RECORD:
            /* Record addressing - R register + displacement (unsigned) */
            address = cpu->R + displacement;
            break;

        case ND500_ADDR_RECORD_SHORT:
            /* Record short - R + embedded value * 4 */
            address = cpu->R + (get_short_embedded(op) * 4u);
            break;

        case ND500_ADDR_PREINDEXED:
            /* Pre-indexed - I[n] + displacement (unsigned) */
            /* The register is in the address code itself: with a DESC prefix op->reg is the
             * index register of the descriptor. */
            address = cpu->I[op->address_code & 0x03] + displacement;
            break;

        case ND500_ADDR_CONSTANT:
        case ND500_ADDR_CONSTANT_SHORT:
        case ND500_ADDR_REGISTER:
            /* Non-memory operands - return 0 */
            return 0;

        default:
            return 0;
    }

    /* STEP 2: Handle indirection (@b.xxx, @b.xxx+) */
    /* Read pointer from computed address */
    switch (op->mode) {
        case ND500_ADDR_LOCAL_IND:
        case ND500_ADDR_LOCAL_IND_PI:
            /* Indirect - read 32-bit pointer from address (DATA access, not instruction) */
            address = read_data_word(cpu, address, peek);
            break;
        default:
            break;
    }

    /* STEP 3: Handle post-indexing (b.xxx(rN), IND(b.xxx)(rN), $xxx(rN)) */
    /* Add scaled index register AFTER base+displacement (and after indirection) */
    /* CRITICAL: Index register value is multiplied by data type size (scale factor) */
    /* Note: For post-indexed modes, reg is derived from address_code bits 0-1 */
    switch (op->mode) {
        case ND500_ADDR_LOCAL_PI:
        case ND500_ADDR_LOCAL_IND_PI:
        case ND500_ADDR_ABSOLUTE_PI: {
            /* Post-indexed - add I[reg] * scale */
            /* reg from address_code: bits 0-1 give 0-3, maps to I1-I4 */
            uint8_t pi_reg = op->address_code & 0x03;
            int32_t index_value = (int32_t)cpu->I[pi_reg];

            bool too_large = false;
            address = add_post_index(address, index_value, dtype, &op->bit_position, &too_large);
            if (too_large && !peek) {
                trap_index_scaling(cpu, cpu->cur_instr_pc);
                return 0;
            }
            break;
        }
        default:
            break;
    }

    return address;
}

/*
 * DESC(<operand>)(Rn), ND-05.009.4 8.15: the element Rn of the array that the descriptor at
 * descriptor_address describes. The first word of a descriptor is the number of elements, the second
 * the address of element 0.
 *
 *  - The last element sets K, and so does an access outside the array. K is never reset here
 *    ("may set but never clear the K flag", 6.5.1).
 *  - Outside the array the descriptor range bit is set, inside it is reset. Without the trap the
 *    access is carried out. With it the instruction is not: the handler gets the index registers as
 *    they were before it (CONT-STORE-10611 565B-616B and the trap entry 627B).
 *  - The index is unsigned for the check, so a negative one is outside.
 *  - A data access counts the register, once also for an operand that is read and written.
 */
static uint32_t descriptor_element(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi,
                                   Nd500OperandDecoded* op, uint32_t descriptor_address,
                                   Nd500DataType dtype, OperandUse use, int peek) {
    uint32_t length = read_data_word(cpu, descriptor_address, peek);
    if (!peek && cpu->instr_aborted) return 0;
    uint32_t start = read_data_word(cpu, descriptor_address + 4u, peek);
    if (!peek && cpu->instr_aborted) return 0;

    uint32_t index = cpu->I[op->reg];
    /* An index that is too large to scale is outside the array: DR, not the scaling error. */
    bool too_large = false;
    uint32_t address = add_post_index(start, (int32_t)index, dtype, &op->bit_position, &too_large);
    if (peek) return address;

    uint8_t outside = (index >= length) ? 1u : 0u;
    cpu->descriptor_outside = outside;
    if (outside || index + 1u == length) {
        cpu->ST1 |= ND500_FLAG_K;
    }
    cpu->ST1 &= ~(uint32_t)TRAP_DR;
    if (outside) {
        if (nd500_ignorable_trap_enabled(cpu, TRAP_DR)) {
            nd500_take_back_descriptor_counts(cpu);
            trap_descriptor_range(cpu, fi->address);
            cpu->instr_aborted = 1;
            return 0;
        }
        cpu->ST1 |= (uint32_t)TRAP_DR;
    }
    if (use == OPERAND_DATA) {
        cpu->I[op->reg] = index + 1u;
        cpu->descriptor_counts[op->reg]++;
    }
    return address;
}

/* The effective address of one operand, with its prefixes. */
static void address_operand(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi,
                            Nd500OperandDecoded* op, uint8_t operand_idx, int peek) {
    Nd500DataType dtype = operand_data_type(fi->opcode, operand_idx, fi->data_type);

    /* A constant and a register have no address (ND-05.009.4 8.12: illegal as arguments, "as they
     * have no address"; the trap also comes for LADDR, CHAIN and the strings, drawing 5109 sheet 4,
     * gates 17B and 16B). */
    const int no_address = (op->mode == ND500_ADDR_REGISTER || op->mode == ND500_ADDR_CONSTANT ||
                            op->mode == ND500_ADDR_CONSTANT_SHORT) &&
                           operand_use(fi->opcode, operand_idx) != OPERAND_DATA;

    if (!op->has_desc_prefix) {
        if ((op->illegal_prefix || no_address) && !peek) {
            trap_illegal_operand(cpu, fi->address);
            return;
        }
        /* The operand of a string or decimal instruction is a descriptor, and the factor of a
         * post-index is then 8 (8.2.2: "8 (descriptor)"). */
        if (op->mode == ND500_ADDR_LOCAL_PI || op->mode == ND500_ADDR_LOCAL_IND_PI ||
            op->mode == ND500_ADDR_ABSOLUTE_PI) {
            if (operand_use(fi->opcode, operand_idx) == OPERAND_DESCRIPTOR) {
                dtype = ND500_DTYPE_DOUBLEWORD;
            }
        }
        op->effective_address = compute_effective_address(cpu, op, dtype, peek);
        return;
    }

    OperandUse use = operand_use(fi->opcode, operand_idx);
    if ((op->illegal_prefix || use == OPERAND_DESCRIPTOR) && !peek) {
        trap_illegal_operand(cpu, fi->address);
        return;
    }
    /* The operand inside DESC() may be post-indexed, in an array of descriptors of 8 bytes. */
    uint32_t descriptor_address = compute_effective_address(cpu, op, ND500_DTYPE_DOUBLEWORD, peek);
    if (!peek && cpu->instr_aborted) return;
    op->effective_address = descriptor_element(cpu, fi, op, descriptor_address, dtype, use, peek);
}

uint32_t read_operand_w(Nd500Cpu* cpu, const Nd500OperandDecoded* op) {
    switch (op->mode) {
        case ND500_ADDR_CONSTANT:
            return get_operand_value32(op);
        case ND500_ADDR_CONSTANT_SHORT:
            return get_short_embedded(op);
        case ND500_ADDR_REGISTER:
            /* op->reg is 1-4, cpu->I[] is 0-indexed */
            if (op->reg >= 1 && op->reg <= 4) return cpu->I[op->reg - 1];
            return 0;
        case ND500_ADDR_ABSOLUTE:
        case ND500_ADDR_ABSOLUTE_PI:
        case ND500_ADDR_LOCAL:
        case ND500_ADDR_LOCAL_PI:
        case ND500_ADDR_LOCAL_IND:
        case ND500_ADDR_LOCAL_IND_PI:
        case ND500_ADDR_RECORD:
        case ND500_ADDR_LOCAL_SHORT:
        case ND500_ADDR_RECORD_SHORT:
        case ND500_ADDR_PREINDEXED: {
            /* Use pre-computed effective address from decode (DATA access, NOT instruction fetch) */
            return mmu_read32(cpu, op->effective_address, 0, 0); /* is_write=0, is_instruction=0 */
        }
        default:
            return 0;
    }
}

void write_operand_w(Nd500Cpu* cpu, const Nd500OperandDecoded* op, uint32_t value) {
    switch (op->mode) {
        case ND500_ADDR_REGISTER:
            /* op->reg is 1-4, cpu->I[] is 0-indexed */
            if (op->reg >= 1 && op->reg <= 4) cpu->I[op->reg - 1] = value;
            break;
        case ND500_ADDR_ABSOLUTE:
        case ND500_ADDR_ABSOLUTE_PI:
        case ND500_ADDR_LOCAL:
        case ND500_ADDR_LOCAL_PI:
        case ND500_ADDR_LOCAL_IND:
        case ND500_ADDR_LOCAL_IND_PI:
        case ND500_ADDR_RECORD:
        case ND500_ADDR_LOCAL_SHORT:
        case ND500_ADDR_RECORD_SHORT:
        case ND500_ADDR_PREINDEXED: {
            /* Use pre-computed effective address from decode (DATA access, NOT instruction fetch) */
            mmu_write32(cpu, op->effective_address, value); /* is_write=1, is_instruction=0 */
            break;
        }
        default:
            break;
    }
}

/*
 * Opcodes that ND-05.009.4 lists and PLANC-500 G writes, but whose operation is
 * not known well enough to run (nd-lang docs/BUGS.md P33). Their codes are in
 * the manual, so answering them with the illegal instruction trap would be an
 * answer nobody can show the machine gives; they stop the emulator instead, by
 * name, with STOP_INSTRUCTION_NOT_BUILT.
 *
 * What is known (read 2026-12-10):
 * - PLANC-500 G (June 9, 1986, version G) writes all five with THREE operands,
 *   each a one-byte operand specifier and a four-byte displacement (its listing
 *   and object for nd-lang tests/oracle/pre/ASP51).
 * - W NCPLC FFFEH: ND-05.009.4 15.16, page 269 - two operands, PLANC descriptor
 *   from an ND-500 descriptor. A third operand is not described anywhere.
 * - BY WHOLE FE9DH, BY RHOLE FE9EH: 16.26.2 page 302, 16.26.1 page 301 - two
 *   operands, a string and a NUCLEUS hole; no third operand, and the hole table
 *   (who has access, when a hole "is a message") is not described in the manual.
 * - FE9FH: the manual gives it to TOSSP (16.30, page 313, one operand); the
 *   compiler's own instruction table calls it MHOLE, in one family with WHOLE
 *   and RHOLE, with three operands. Which one the machine runs is not known.
 * - FE77H: SSMOV, "reserved for future use" in the manual's code table; no
 *   operation is given.
 * W PLCCN FFFDH (the sixth word) is decoded with the manual's two operands
 * (instructions/SYSTEM/Plccn.c); its third operand is just as unknown.
 */
static const char* not_built_reason(uint16_t opcode) {
    switch (opcode) {
        case 0xFFFEu:
            return "W NCPLC (FFFEH): ND-05.009.4 15.16 gives two operands, PLANC-500 G writes "
                   "three; the third is not described";
        case 0xFE9Du:
            return "BY WHOLE (FE9DH): ND-05.009.4 16.26.2 gives two operands, PLANC-500 G writes "
                   "three; the third and the NUCLEUS hole table are not described";
        case 0xFE9Eu:
            return "BY RHOLE (FE9EH): ND-05.009.4 16.26.1 gives two operands, PLANC-500 G writes "
                   "three; the third and the NUCLEUS hole table are not described";
        case 0xFE9Fu:
            return "FE9FH: TOSSP with one operand in ND-05.009.4 16.30, MHOLE with three in "
                   "PLANC-500 G; which one the machine runs is not known";
        case 0xFE77u:
            return "SSMOV (FE77H): reserved for future use in ND-05.009.4, no operation given";
        default:
            return NULL;
    }
}

void nd500_execute_decoded(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi) {
    if (!cpu || !cpu->machine || !fi) return;

    /* O(1) dispatch using opcode-indexed function pointer table */
    InstrExecFunc func = nd500_instr_in_machine(cpu, fi->opcode) ? g_instr_exec_table[fi->opcode] : NULL;

    if (func == NULL) {
        const char* not_built = not_built_reason(fi->opcode);
        if (not_built != NULL) {
            printf("[STOP] instruction not built at PC=0x%08X: %s (nd-lang BUGS.md P33)\n",
                   fi->address, not_built);
            cpu->machine->run_flag = 0;
            cpu->machine->stop_reason = STOP_INSTRUCTION_NOT_BUILT;
            return;
        }
        /* No implementation for this opcode - raise illegal instruction trap */
        trap_illegal_instruction(cpu, cpu->PC, fi->opcode);
        return;
    }

    /* Manual 6.5.1: "All data status bits not mentioned are reset." The bits are kept until
     * the instruction ends, because one that is aborted has replaced nothing: raise_trap
     * puts them back before the handler or the operating system sees the status. */
    uint32_t replaced = cpu->ST1 & lookup(fi->opcode)->replaced_status;
    cpu->replaced_status = replaced;
    cpu->ST1 &= ~replaced;

    /* Call the instruction implementation */
    func(cpu, fi);
    cpu->replaced_status = 0;
    /* A trap from here on belongs to a finished instruction and takes no count back. */
    memset(cpu->descriptor_counts, 0, sizeof cpu->descriptor_counts);
}




/*
 * Recompute one operand's effective address at a DIFFERENT data type.
 *
 * WHY THIS IS NEEDED. The decode computes every operand's effective address once,
 * using the INSTRUCTION's data type, because that is the type of the operands the
 * instruction is named for. A post-indexed operand's index register is scaled by
 * that type - I[n] * 1, 2, 4 or 8 - so an operand that is a different width from
 * the instruction gets the wrong scale, and therefore the wrong address, before any
 * handler sees it.
 *
 * RIOM is the measured case (ND-05.009.4 section 16.23):
 *     H RIOM <ND-100 addr/r/W>,<buffer/w/H>,<no of halfwords>
 * The instruction is H, so the decode scales the count operand's index by 2, but
 * the count is a WORD and its table is an array of 32-bit words. Measured
 * 30-SEP-2026 on the live swapper: index 5 against the table at 0x0802403C came out
 * at 0x08024046 instead of 0x08024050, straddling entries [2] and [3], and returned
 * 0x000F0000 - a count of 983040 halfwords, which RIOM rightly refused.
 *
 * Passing the right dtype to nd500_read_operand_value() fixes the WIDTH of the read
 * and cannot fix the ADDRESS, because the address was already computed. This does
 * the other half.
 *
 * @param cpu   The CPU whose index registers are read.
 * @param op    The operand. Its effective_address is NOT modified.
 * @param dtype The data type to scale the post-index by.
 * @return The effective address at that data type.
 */
uint32_t nd500_operand_ea_at_dtype(Nd500Cpu* cpu, const Nd500OperandDecoded* op,
                                   Nd500DataType dtype) {
    if (!cpu || !op) { return 0; }
    /* The decoder has already used the operand's own type, and a second look at a descriptor would
     * count its index register again. */
    if (op->has_desc_prefix) { return op->effective_address; }
    /* compute_effective_address takes a non-const operand because the PI modes it
     * serves may update a register; the caller's copy is left alone by working on a
     * local. */
    Nd500OperandDecoded scratch = *op;
    return compute_effective_address(cpu, &scratch, dtype, 0);
}
