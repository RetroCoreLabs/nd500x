/*
 * debug_api.c - unified debug API: memory, disassembly, registers, tracing, profiling
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include <stdio.h>
#include "../cpu/nd500_tlb.h"
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <ctype.h>
#include "machine_protos.h"
#include "breakpoints.h"
#include "../disasm/nd500_disasm.h"
#include "../cpu/cpu_protos.h"
#include "../ndlib/ndlib.h"
#include "../ndlib/ndlib_color.h"
#include "../cpu/nd500_mon_sintran.h"   /* SINTRAN MON seam - no ndmonlib here */
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

static const char* reg_names[] = {"r1", "r2", "r3", "r4"};

size_t nd500_dbg_mem_dump(Nd500Machine* m, uint32_t addr, uint32_t len, uint8_t* out, size_t out_cap) {
    if (!m || !out || out_cap == 0) return 0;
    if (addr >= m->memory_size) return 0;
    uint32_t max = (uint32_t)((addr + len) > m->memory_size ? (m->memory_size - addr) : len);
    if (max > out_cap) max = (uint32_t)out_cap;
    for (uint32_t i = 0; i < max; ++i) {
        out[i] = nd500_bus_read8(m, addr + i);
    }
    return max;
}

static _Atomic int g_show_ea = -1;       /* -1: uninitialized, 0: off, 1: on */
static int g_show_hex = -1;      /* -1: uninitialized (default on), 0: off, 1: on */
static int g_radix = 2;          /* typed numbers: 0=decimal, 1=hex, 2=octal (the default, as the ND-500 monitor reads them) */
static int g_show_radix = 2;     /* printed numbers: octal by default (nd500_dbg_get_show_radix) */
static int g_demangle = -1;      /* demangle C-style symbols (strip leading _) */
static _Atomic int g_trace_mode = -1;   /* instruction trace mode */
static _Atomic int g_profiling = -1;    /* instruction profiling mode */
static _Atomic int g_trap_invalid = -1; /* trap on invalid instruction 0x00 */
static int g_show_source = 0;   /* 0: off, 1: asm only, 2: c only, 3: both */
/* MMU logging: 0=off, 1=errors, 2=trace, 3=all.
 *
 * -1 until resolved, because the DEFAULT DEPENDS ON WHO OWNS THE CONSOLE. On the
 * standalone lane this emulator's stderr is the developer's terminal and errors
 * belong there. EMBEDDED IN A REAL MACHINE IT IS THE GUEST'S TERMINAL: the ND-100
 * is driving a SINTRAN session on the same tty, so an MMU line lands in the middle
 * of whatever the operator is typing.
 *
 * MEASURED 2026-10-04: an interactive PLACE-DOMAIN session came back as
 * "ND-5000: nc^^cpu-s" with the command mangled, because page-fault lines were
 * printed between the keystrokes. Demand paging raises page faults BY DESIGN -
 * 62 of them on one segment in a healthy run - so this is not an error channel on
 * that lane, it is a flood.
 *
 * Harness runs that want it redirect stderr to a file and set ND500X_MMULOG. */
static _Atomic int g_mmu_log_level = -1;
static int g_memtrace_flags = 0;  /* memory access trace flags (bitmask) */
static FILE* g_trace_file = NULL; /* file for trace output (NULL = stdout) */

/* Profiling data structures */
#define MAX_PROFILE_ENTRIES 256
typedef struct {
    char mnemonic[16];
    uint32_t count;
    uint32_t total_cycles;  /* Placeholder for cycle counting */
} ProfileEntry;

static ProfileEntry g_profile_entries[MAX_PROFILE_ENTRIES];
static int g_profile_count = 0;
static uint32_t g_total_instructions = 0;

/* Call stack tracking */
#define MAX_CALL_STACK 64
typedef struct {
    uint32_t pc;           /* Address where call was made */
    uint32_t return_addr;  /* Return address */
    const char* symbol;    /* Function symbol name */
} CallStackEntry;

static CallStackEntry g_call_stack[MAX_CALL_STACK];
static int g_call_stack_depth = 0;

int nd500_dbg_set_show_ea(int onoff) {
    g_show_ea = onoff ? 1 : 0;
    return g_show_ea;
}

int nd500_dbg_get_show_ea(void) {
    if (g_show_ea < 0) g_show_ea = nd500_settings()->show_ea;
    return g_show_ea;
}

int nd500_dbg_set_show_hex(int onoff) {
    g_show_hex = onoff ? 1 : 0;
    return g_show_hex;
}

int nd500_dbg_get_show_hex(void) {
    if (g_show_hex < 0) g_show_hex = nd500_settings()->show_hex;
    return g_show_hex;
}

int nd500_dbg_set_radix(int mode) {
    if (mode < 0 || mode > 2) return g_radix;
    g_radix = mode;
    g_show_radix = mode;
    return g_radix;
}

int nd500_dbg_get_show_radix(void) {
    return g_show_radix;
}

void nd500_num_text(char* out, size_t cap, uint32_t v, int bits, bool is_signed, int mode) {
    uint32_t mask = bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u);
    v &= mask;
    if (mode == 0) {
        if (is_signed && ((v >> (bits - 1)) & 1u) != 0) {
            snprintf(out, cap, "%lld", (long long)v - (1LL << bits));
        } else {
            snprintf(out, cap, "%lu", (unsigned long)v);
        }
    } else if (mode == 1) {
        char d[16];
        snprintf(d, sizeof d, "%lX", (unsigned long)v);
        snprintf(out, cap, "%s%sH", d[0] >= 'A' ? "0" : "", d);
    } else {
        snprintf(out, cap, "%loB", (unsigned long)v);
    }
}

int nd500_dbg_get_radix(void) {
    return g_radix;
}

/* Get base value for strtoul: 10, 16, or 8 */
int nd500_dbg_get_radix_base(void) {
    switch (g_radix) {
        case 1: return 16;  /* hex */
        case 2: return 8;   /* octal */
        default: return 10; /* decimal */
    }
}

/* Read one whole number typed into the monitor.
 *
 * A bare number is read in the current radix (nd500_dbg_get_radix: octal by default, as the
 * ND-500 monitor reads numeric parameters). An explicit form always wins over the radix:
 *   17B    octal      a trailing B, D or H gives the base - ND-60.136.04A ND-500 Loader
 *   15D    decimal    Monitor: "Numeric parameters are specified in octal, unless the number
 *   0FH    hex        is followed by a D, indicating decimal format, or H, indicating
 *                     hexadecimal format"; a hex number must start with a digit
 *   0x0F   hex        the C form (earlier nd500x docs, init scripts)
 *   $15    decimal    the earlier nd500x decimal form (docs/DEBUGGER_COMMAND_REFERENCE.md)
 *   017    octal      a leading zero, in the decimal radix only (C form; in the octal radix it
 *                     is octal anyway, in the hex radix 017 is hex as the manual's "redundant
 *                     leading zero" says)
 * The suffix is read first, so in the hex radix 1B is octal 1 and 1D is decimal 1, as in the
 * real monitor; type 1BH or 0x1B for the hex number. A leading '-' gives the two's complement.
 * Returns 0 and the value, or -1 when the text is not a number in its base.
 *
 * In the machine library (not the debugger) so the breakpoint conditions read their numbers
 * the same way (breakpoints.c, bp_evaluate_condition). */
int nd500_dbg_parse_number(const char* s, uint32_t* out) {
    if (!s || !*s) return -1;
    char body[64];
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    size_t n = strlen(s);
    if (n == 0 || n >= sizeof body) return -1;
    int base = nd500_dbg_get_radix_base();
    memcpy(body, s, n + 1);
    char* digits = body;
    char last = (char)toupper((unsigned char)body[n - 1]);
    if (body[0] == '$') {
        base = 10;
        digits = body + 1;
    } else if (n > 2 && body[0] == '0' && (body[1] == 'x' || body[1] == 'X')) {
        base = 16;
        digits = body + 2;
    } else if (n > 1 && isdigit((unsigned char)body[0]) && (last == 'B' || last == 'D' || last == 'H')) {
        base = last == 'B' ? 8 : last == 'D' ? 10 : 16;
        body[n - 1] = '\0';
    } else if (base == 10 && n > 1 && body[0] == '0') {
        base = 8;
    }
    if (!*digits || !isxdigit((unsigned char)digits[0])) return -1;
    char* end = NULL;
    errno = 0;
    unsigned long long v = strtoull(digits, &end, base);
    if (!end || *end != '\0' || errno != 0 || v > 0xFFFFFFFFull) return -1;
    uint32_t r = (uint32_t)v;
    *out = neg ? (uint32_t)(0u - r) : r;
    return 0;
}

static const char* maybe_demangle(const char* sym) {
    if (!sym) return NULL;
    if (g_demangle < 0) g_demangle = nd500_settings()->demangle;
    if (!g_demangle) return sym;
    /* Simple C demangle: strip single leading underscore */
    if (sym[0] == '_' && sym[1] != '\0') return sym + 1;
    return sym;
}

int nd500_dbg_set_demangle(int onoff) {
    g_demangle = onoff ? 1 : 0;
    return g_demangle;
}

int nd500_dbg_get_demangle(void) {
    if (g_demangle < 0) g_demangle = nd500_settings()->demangle;
    return g_demangle;
}

int nd500_dbg_set_show_source(int mode) {
    if (mode < 0 || mode > 3) return -1;
    g_show_source = mode;
    return g_show_source;
}

int nd500_dbg_get_show_source(void) {
    return g_show_source;
}

int nd500_dbg_set_mmu_log_level(int level) {
    if (level < MMU_LOG_OFF) level = MMU_LOG_OFF;
    if (level > MMU_LOG_ALL) level = MMU_LOG_ALL;
    g_mmu_log_level = level;
    return g_mmu_log_level;
}

int nd500_dbg_get_mmu_log_level(void) {
    const int now = g_mmu_log_level;   /* one load a call: read on every translation */
    if (now < 0) {
        int from_env = nd500_settings()->mmu_log_level;
        if (from_env >= 0) {
            g_mmu_log_level = from_env;
        } else {
            /* Embedded: silent, because the console belongs to the guest. */
            g_mmu_log_level = nd500_embedded ? MMU_LOG_OFF : MMU_LOG_ERRORS;
        }
        if (g_mmu_log_level < MMU_LOG_OFF) {
            g_mmu_log_level = MMU_LOG_OFF;
        }
        return g_mmu_log_level;
    }
    return now;
}

/* REMOVED: duplicate format_operand_impl() and helpers (fmt_signed/fmt_unsigned).
 * Now using the authoritative nd500_format_operand() from nd500_disasm.h */

static const char* map_mnemonic_symbol(const char* mnem) {
    if (!mnem) return "???";
    /* Don't map "move" - it's used for non-R_N variants; ":=" already correct */
    if (strcmp(mnem, "add") == 0) return "+";
    if (strcmp(mnem, "sub") == 0) return "-";
    if (strcmp(mnem, "mul") == 0) return "*";
    if (strcmp(mnem, "div") == 0) return "/";
    if (strcmp(mnem, "and") == 0) return "&";
    if (strcmp(mnem, "or") == 0) return "|";
    if (strcmp(mnem, "xor") == 0) return "^";
    if (strcmp(mnem, "comp") == 0) return "comp";
    if (strcmp(mnem, "neg") == 0) return "neg";
    if (strcmp(mnem, "not") == 0) return "not";
    return mnem;
}

void nd500_dbg_disasm_print(Nd500Machine* m, uint32_t addr, uint32_t len) {
    /* Print each instruction immediately - no buffer needed */
    if (!m) return;
    uint32_t end_addr = addr + len;
    /* Only clamp to physical memory size when NOT using MMU.
     * With MMU enabled, virtual addresses can exceed physical memory size. */
    if (!m->mmu_enabled && m->memory_size > 0 && end_addr > m->memory_size) {
        end_addr = m->memory_size;
    }

    for (uint32_t a = addr; a < end_addr;) {
        Nd500FetchedInstruction fi;
        if (nd500_decode_at_peek(m, a, &fi) != 0) break;

        /* Check if there's a symbol at this address - show it on its own line first */
        const char* sym_at_addr = ndlib_symbols_name_for_addr(fi.address);
        sym_at_addr = maybe_demangle(sym_at_addr);
        if (sym_at_addr && *sym_at_addr) {
            printf("%s%08X:%s                                   %s%s:%s\n",
                   color_address(), fi.address, color_reset(),
                   color_label(), sym_at_addr, color_reset());
        }

        /* Check for source line mapping */
        int source_mode = nd500_dbg_get_show_source();
        if (source_mode > 0) {
            const char* c_file = NULL;
            const char* s_file = NULL;
            int c_line = 0;
            int s_line = 0;

            /* Query both C and assembly mappings */
            int has_c = ndlib_symbols_get_c_mapping(fi.address, &c_file, &c_line);
            int has_s = ndlib_symbols_get_s_mapping(fi.address, &s_file, &s_line);

            /* Display based on mode */
            if (source_mode == 3) {
                /* Both: show C first, then asm */
                if (has_c) {
                    printf("%s  %s:%d%s\n", color_comment(), c_file, c_line, color_reset());
                }
                if (has_s) {
                    printf("%s  %s:%d%s\n", color_comment(), s_file, s_line, color_reset());
                }
            } else if (source_mode == 2) {
                /* C only */
                if (has_c) {
                    printf("%s  %s:%d%s\n", color_comment(), c_file, c_line, color_reset());
                }
            } else if (source_mode == 1) {
                /* Assembly only */
                if (has_s) {
                    printf("%s  %s:%d%s\n", color_comment(), s_file, s_line, color_reset());
                }
            }
        }

        /* If opcode is 0 or unknown, show ??? */
        if (fi.opcode == 0 || !fi.mnemonic || strcmp(fi.mnemonic, "???") == 0) {
            /* Print breakpoint marker if present */
            if (nd500_dbg_has_breakpoint_at(m, a)) {
                printf("%s*%s ", color_branch(), color_reset());  /* Red bullet for breakpoint */
            } else {
                printf("  ");  /* Two spaces for alignment */
            }

            /* Show hex bytes for unknown opcodes (if enabled) */
            printf("%s%08X:%s ", color_address(), a, color_reset());
            uint32_t unk_len = fi.total_len > 0 ? fi.total_len : 1;
            if (nd500_dbg_get_show_hex()) {
                printf("%s", color_bytes());
                for (uint32_t b = 0; b < unk_len && b < 8; b++) {
                    printf("%02X ", fi.bytes[b]);
                }
                printf("%s%-*s", color_reset(), (int)(24 - unk_len * 3), "");
            }
            printf("%s???%s %s; opcode 0x%04X%s\n",
                   color_instr(), color_reset(),
                   color_comment(), fi.opcode, color_reset());
            a += unk_len;
            continue;
        }
        const char* sy = NULL;  /* Don't show symbol inline anymore, already shown above */
        int n = 0;
        /* Build prefix: for R_N show "wN ", for non-R_N with dtype show "w " */
        char regprefix[16] = {0};
        if (nd500_instr_has_rn(fi.opcode)) {
            int dreg = nd500_instr_dest_reg(fi.opcode);
            if (dreg >= 0 && dreg < 4) {
                const char* dts = nd500_instr_dtype_prefix(fi.opcode);
                snprintf(regprefix, sizeof(regprefix), "%s%d ", dts, dreg + 1);
            }
        } else {
            /* For non-R_N instructions with dtype prefixes (excluding R_N bit), show just dtype */
            uint8_t dtype_mask = nd500_instr_prefixes_mask(fi.opcode) & 0x3F; /* Exclude R_N (0x40) */
            if (dtype_mask != 0) {
                const char* dts = nd500_instr_dtype_prefix(fi.opcode);
                snprintf(regprefix, sizeof(regprefix), "%s ", dts);
            }
        }
        const char* disp_mn = map_mnemonic_symbol(fi.mnemonic);
        char full_mn[32];
        snprintf(full_mn, sizeof(full_mn), "%s%s", regprefix, disp_mn);

        /* Determine instruction color based on opcode type */
        const char* instr_color = color_instr();
        if (nd500_instr_is_branch(fi.opcode)) {
            instr_color = color_branch();
        }

        /* Print breakpoint marker if present */
        if (nd500_dbg_has_breakpoint_at(m, fi.address)) {
            printf("%s*%s ", color_branch(), color_reset());  /* Red bullet for breakpoint */
        } else {
            printf("  ");  /* Two spaces for alignment */
        }

        /* Print address in gray */
        printf("%s%08X:%s ", color_address(), fi.address, color_reset());

        /* Print hex bytes in yellow (if enabled) */
        if (nd500_dbg_get_show_hex()) {
            printf("%s", color_bytes());
            for (uint32_t b = 0; b < fi.total_len && b < 16; b++) {
                printf("%02X ", fi.bytes[b]);
            }
            printf("%s%-*s", color_reset(), (int)(24 - fi.total_len * 3), "");
        }

        /* Print symbol in cyan and mnemonic with appropriate color */
        if (sy && *sy) {
            printf("%s<%s>%s ", color_label(), sy, color_reset());
        }
        if (fi.operand_count > 0) {
            printf("%s%-12s%s ", instr_color, full_mn, color_reset());
        } else {
            printf("%s%s%s", instr_color, full_mn, color_reset());
        }

        /* Append operands in white */
        printf("%s", color_oper());
        for (uint8_t oi = 0; oi < fi.operand_count; ++oi) {
            char obuf[64];
            int ol = nd500_format_operand(obuf, sizeof(obuf), &fi.operands[oi], fi.data_type, false);
            if (ol > 0) {
                printf("%s%s", (oi > 0) ? "," : "", obuf);
                /* EA breakdown when enabled and EA present */
                if (nd500_dbg_get_show_ea() && fi.operands[oi].effective_address != 0) {
                    /* Decode base for human-readable breakdown */
                    const char* base = NULL; char basebuf[8]; basebuf[0] = '\0';
                    switch (fi.operands[oi].mode) {
                        case ND500_ADDR_LOCAL:
                        case ND500_ADDR_LOCAL_PI:
                        case ND500_ADDR_LOCAL_IND:
                        case ND500_ADDR_LOCAL_IND_PI:
                        case ND500_ADDR_LOCAL_SHORT:
                            base = "B"; break;
                        case ND500_ADDR_RECORD:
                        case ND500_ADDR_RECORD_SHORT:
                            base = "R"; break;
                        case ND500_ADDR_PREINDEXED:
                            snprintf(basebuf, sizeof(basebuf), "I%d", (int)fi.operands[oi].reg); base = basebuf; break;
                        case ND500_ADDR_ABSOLUTE:
                        case ND500_ADDR_ABSOLUTE_PI:
                            base = "$"; break;
                        default:
                            base = NULL; break;
                    }
                    int32_t disp = 0;
                    if (fi.operands[oi].data_len == 1) disp = (int8_t)fi.operands[oi].data[0];
                    else if (fi.operands[oi].data_len == 2) disp = (int16_t)((uint16_t)fi.operands[oi].data[0] | ((uint16_t)fi.operands[oi].data[1] << 8));
                    else if (fi.operands[oi].data_len >= 4) disp = (int32_t)((uint32_t)fi.operands[oi].data[0] | ((uint32_t)fi.operands[oi].data[1] << 8) | ((uint32_t)fi.operands[oi].data[2] << 16) | ((uint32_t)fi.operands[oi].data[3] << 24));
                    printf(" %s[", color_comment());
                    if (base) printf("%s", base);
                    if (disp != 0) printf("%+d", disp);
                    printf("]->0x%08X%s", fi.operands[oi].effective_address, color_reset());
                }
            }
        }
        /* Also show extra operands for variable-operand instructions (CALL/CALLG/POLY) */
        /* Show effective addresses for CALL arguments (what actually gets passed) */
        if (m->cpu && m->cpu->extra_operand_count > 0) {
            for (uint16_t ei = 0; ei < m->cpu->extra_operand_count; ++ei) {
                printf(",0x%X", m->cpu->extra_operands[ei].effective_address);
            }
        }
        printf("%s", color_reset());

        /* === Check for relocations/unresolved externals in this instruction === */
        uint8_t is_undefined = 0;
        const char* reloc_symbol = ndlib_symbols_reloc_for_range(fi.address, fi.address + fi.total_len, &is_undefined);

        if (reloc_symbol && *reloc_symbol) {
            reloc_symbol = maybe_demangle(reloc_symbol);
            /* Show relocation comment */
            if (is_undefined) {
                /* Unresolved in red note */
                printf(" %s; %s %s(UNRESOLVED)%s", color_comment(), reloc_symbol, color_branch(), color_reset());
            } else {
                /* Resolved relocation in meta color */
                printf(" %s; -> %s%s", color_meta(), reloc_symbol, color_reset());
            }
        } else if (nd500_instr_is_branch(fi.opcode) && fi.operand_count > 0) {
            /* Show target symbols for branch/call instructions using effective addresses */
            uint32_t target = 0;
            int found_target = 0;

            /* For direct operands (branches/calls), calculate the target address */
            if (fi.operands[0].address_code == 0xFF || fi.operands[0].address_code == 0xFE) {
                int is_pc_relative = (fi.operand_count == 1);  /* Single operand = PC-relative branch */

                if (is_pc_relative) {
                    /* PC-relative branch: target = PC + length + displacement */
                    int32_t displacement = nd500_get_operand_displacement(&fi.operands[0]);
                    target = nd500_calc_branch_target(fi.address + fi.total_len, displacement);
                    found_target = 1;
                } else {
                    /* Absolute call: target is first operand value (BIG-ENDIAN) */
                    if (fi.operands[0].data_len >= 4) {
                        target = ((uint32_t)fi.operands[0].data[0] << 24) | ((uint32_t)fi.operands[0].data[1] << 16) |
                                 ((uint32_t)fi.operands[0].data[2] << 8) | (uint32_t)fi.operands[0].data[3];
                        found_target = 1;
                    }
                }
            } else {
                /* For indirect calls/branches, use pre-computed effective_address */
                /* e.g., "call r1.0", "go b.4" */
                target = fi.operands[0].effective_address;
                found_target = 1;
            }

            /* Look up symbol for target address */
            if (found_target) {
                const char* target_sym = ndlib_symbols_name_for_addr(target);
                target_sym = maybe_demangle(target_sym);
                if (target_sym && *target_sym) {
                    /* Show an explicit jump/call arrow to the symbol */
                    printf(" %s-> <%s>%s", color_meta(), target_sym, color_reset());
                }
            }
        }
        printf("\n");
        a += (uint32_t)fi.total_len;
    }
}

static size_t buf_append(char* out, size_t cap, size_t pos, const char* fmt, ...) {
    if (!out || cap == 0) return pos;
    if (pos >= cap) return pos;
    va_list ap;
    va_start(ap, fmt);
    int wrote = vsnprintf(out + pos, cap - pos, fmt, ap);
    va_end(ap);
    if (wrote < 0) return pos; /* encoding error: ignore */
    size_t inc = (size_t)wrote;
    if (pos + inc >= cap) {
        /* ensure NUL termination */
        out[cap - 1] = '\0';
        return cap - 1;
    }
    return pos + inc;
}

size_t nd500_dbg_disasm(Nd500Machine* m, uint32_t addr, uint32_t len, char* out, size_t out_cap) {
    return nd500_disasm_format_range(m, addr, len, out, out_cap);
}

void nd500_dbg_step(Nd500Machine* m, uint32_t count) {
    if (!m || !m->cpu) return;
    /* Allow stepping off a breakpoint the CPU is currently parked on */
    m->bp_resume_pc = m->cpu->PC;
    m->bp_resume_skip = 1;
    /* A program that a run library drives has its own trap store: a trap of this step is its */
    Nd500TrapState* trap_before = m->cpu->trap_bound ? nd500_trap_bind(&m->cpu->trap) : NULL;
    for (uint32_t i = 0; i < count; ++i) {
        nd500_cpu_step(m->cpu);
        /* Stop stepping if CPU was halted (e.g., MON 0B LEAVE) */
        if (m->run_flag == 0 && m->stop_reason != STOP_NONE) {
            break;
        }
    }
    if (m->cpu->trap_bound) (void)nd500_trap_bind(trap_before);
}

void nd500_dbg_pause(Nd500Machine* m) {
    if (!m) return;
    nd500_cpu_lock(m);
    if (nd500_cpu_has_external_driver(m)) m->pause_asked = 1;
    m->run_flag = 0;
    nd500_cpu_unlock(m);
}

/* Threadless fallback: set the flag and let the caller drive stepping itself.
 *
 * The guard was #ifndef __unix__, which MinGW satisfies - so a Windows build
 * took THIS version, and nothing ever executed. run_flag went to 1, the
 * frontend reported "[ndix] run", and no instruction was ever stepped, because
 * on Windows there was no run loop to pick the flag up. The threaded version in
 * machine.c was excluded by the same mistaken guard.
 *
 * WebAssembly is the only target that really has no threads, so that is what
 * the test now says. Keep this condition and machine.c's in agreement: exactly
 * one of the two files must define these. */
#ifdef __EMSCRIPTEN__
void nd500_dbg_run(Nd500Machine* m) {
    if (!m) return;
    m->pause_asked = 0;
    if (m->cpu) {
        m->bp_resume_pc = m->cpu->PC;
        m->bp_resume_skip = 1;
    }
    m->run_flag = 1;
}

void nd500_dbg_stop(Nd500Machine* m) {
    if (!m) return;
    m->run_flag = 0;
}
#endif

int nd500_dbg_is_running(Nd500Machine* m) {
    return m ? m->run_flag : 0;
}

/* Optional: expose regs snapshot through machine */
void nd500_dbg_regs(struct Nd500Cpu* cpu, Nd500Regs* out_regs) {
    nd500_cpu_get_regs(cpu, out_regs);
}

/* =======================================================
 * REGISTER ACCESS BY NAME
 * Single source of truth for the register-name-to-storage
 * mapping, shared by the CLI 'set' command and the DAP
 * adapter (setVariable / evaluate).
 * ======================================================= */

typedef struct {
    const char* name;
    size_t offset;   /* offset of the uint32_t field inside Nd500Cpu */
} RegNameEntry;

static const RegNameEntry g_reg_table[] = {
    {"PC",      offsetof(Nd500Cpu, PC)},
    /* P1 = trapping P: the instruction that caused the last trap. Exposed by
     * name so `LOOK-AT-REGISTER P1` reproduces the ND-05.017.01 ch.6 STEP 2
     * troubleshooting procedure. PC/P is the RESTART address and runs ahead. */
    {"P1",      offsetof(Nd500Cpu, P1)},
    {"I1",      offsetof(Nd500Cpu, I[0])},
    {"I2",      offsetof(Nd500Cpu, I[1])},
    {"I3",      offsetof(Nd500Cpu, I[2])},
    {"I4",      offsetof(Nd500Cpu, I[3])},
    {"A1",      offsetof(Nd500Cpu, A[0])},
    {"A2",      offsetof(Nd500Cpu, A[1])},
    {"A3",      offsetof(Nd500Cpu, A[2])},
    {"A4",      offsetof(Nd500Cpu, A[3])},
    {"E1",      offsetof(Nd500Cpu, E[0])},
    {"E2",      offsetof(Nd500Cpu, E[1])},
    {"E3",      offsetof(Nd500Cpu, E[2])},
    {"E4",      offsetof(Nd500Cpu, E[3])},
    {"L",       offsetof(Nd500Cpu, L)},
    {"B",       offsetof(Nd500Cpu, B)},
    {"R",       offsetof(Nd500Cpu, R)},
    {"TOS",     offsetof(Nd500Cpu, TOS)},
    {"LL",      offsetof(Nd500Cpu, LL)},
    {"HL",      offsetof(Nd500Cpu, HL)},
    {"THA",     offsetof(Nd500Cpu, THA)},
    {"ST1",     offsetof(Nd500Cpu, ST1)},
    {"ST2",     offsetof(Nd500Cpu, ST2)},
    {"FLAGS",   offsetof(Nd500Cpu, FLAGS)},
    {"OTE1",    offsetof(Nd500Cpu, OTE1)},
    {"OTE2",    offsetof(Nd500Cpu, OTE2)},
    {"CTE1",    offsetof(Nd500Cpu, CTE1)},
    {"CTE2",    offsetof(Nd500Cpu, CTE2)},
    {"MTE1",    offsetof(Nd500Cpu, MTE1)},
    {"MTE2",    offsetof(Nd500Cpu, MTE2)},
    {"TEMM1",   offsetof(Nd500Cpu, TEMM1)},
    {"TEMM2",   offsetof(Nd500Cpu, TEMM2)},
    {"PSTP",    offsetof(Nd500Cpu, PSTP)},
    {"DITBASE", offsetof(Nd500Cpu, DITBASE)},
    {"CED",     offsetof(Nd500Cpu, CED)},
    {"CAD",     offsetof(Nd500Cpu, CAD)},
    {"PS",      offsetof(Nd500Cpu, PS)},
};

#define REG_TABLE_COUNT ((int)(sizeof(g_reg_table) / sizeof(g_reg_table[0])))

uint32_t* nd500_dbg_reg_ptr(struct Nd500Cpu* cpu, const char* name) {
    if (!cpu || !name) return NULL;
    for (int i = 0; i < REG_TABLE_COUNT; i++) {
        if (strcmp(g_reg_table[i].name, name) == 0) {
            return (uint32_t*)((uint8_t*)cpu + g_reg_table[i].offset);
        }
    }
    return NULL;
}

int nd500_dbg_reg_get_by_name(struct Nd500Cpu* cpu, const char* name, uint32_t* out) {
    uint32_t* p = nd500_dbg_reg_ptr(cpu, name);
    if (!p || !out) return -1;
    *out = *p;
    return 0;
}

int nd500_dbg_reg_set_by_name(struct Nd500Cpu* cpu, const char* name, uint32_t value) {
    uint32_t* p = nd500_dbg_reg_ptr(cpu, name);
    if (!p) return -1;
    *p = value;
    return 0;
}

int nd500_dbg_reg_count(void) {
    return REG_TABLE_COUNT;
}

const char* nd500_dbg_reg_name(int index) {
    if (index < 0 || index >= REG_TABLE_COUNT) return NULL;
    return g_reg_table[index].name;
}

/* Read memory without side effects: bypasses the bus layer so that
 * debugger reads never trigger read watchpoints or MMU logging.
 * Returns the number of bytes copied. */
size_t nd500_dbg_mem_read_raw(Nd500Machine* m, uint32_t addr, uint32_t len, uint8_t* out, size_t out_cap) {
    if (!m || !m->memory || !out || out_cap == 0) return 0;
    if (addr >= m->memory_size) return 0;
    uint32_t max = (uint32_t)((addr + len) > m->memory_size ? (m->memory_size - addr) : len);
    if (max > out_cap) max = (uint32_t)out_cap;
    memcpy(out, m->memory + addr, max);
    return max;
}

/* Write memory without side effects: bypasses the bus layer so that
 * debugger writes never trigger write watchpoints.
 * Returns the number of bytes written. */
size_t nd500_dbg_mem_write_raw(Nd500Machine* m, uint32_t addr, const uint8_t* data, uint32_t len) {
    if (!m || !m->memory || !data) return 0;
    if (addr >= m->memory_size) return 0;
    uint32_t max = (uint32_t)((addr + len) > m->memory_size ? (m->memory_size - addr) : len);
    /* Bypasses nd500_bus_write8, so flush by hand - the debugger can overwrite a page table by hand. */
    nd500_mmu_tlb_flush(m->share, m->cpu ? m->cpu->tlb : NULL);
    memcpy(m->memory + addr, data, max);
    return max;
}

/* NOTE: nd500_dbg_load_aout_file and nd500_dbg_load_aout_buffer are now in machine_loader.c */

/* Trace mode functions */
int nd500_dbg_set_trace_mode(int onoff) {
    g_trace_mode = onoff ? 1 : 0;
    return g_trace_mode;
}

int nd500_dbg_get_trace_mode(void) {
    const int now = g_trace_mode;
    if (now >= 0) return now;
    return g_trace_mode = nd500_settings()->trace;
}

/* Track if console output needs newline separation (for trace file and stdout separately) */
static int g_trace_pending = 0;      /* For trace file: needs newline before next instruction */
static int g_stdout_pending = 0;     /* For stdout: needs newline before [STOP] messages */
static int g_out_at_line_start = 1;  /* For [OUT] prefix: are we at start of line? */

/* Console handler for capturing MON output to trace file */
static void trace_console_write_char(void* ctx, int ch) {
    (void)ctx;
    /* Write to stdout (normal console) */
    putchar(ch);
    fflush(stdout);

    /* Track stdout pending state */
    if (ch == '\n') {
        g_stdout_pending = 0;
    } else {
        g_stdout_pending = 1;
    }

    /* Also write to trace file if open, prefixed for clarity */
    if (g_trace_file) {
        if (g_out_at_line_start) {
            fprintf(g_trace_file, "[OUT] ");
            g_out_at_line_start = 0;
        }
        fputc(ch, g_trace_file);
        if (ch == '\n') {
            g_out_at_line_start = 1;
            g_trace_pending = 0;
            fflush(g_trace_file);
        } else {
            g_trace_pending = 1;
        }
    }
}

/* Trace file functions */
int nd500_dbg_set_trace_file_ex(const char* path, int append) {
    if (g_trace_file && g_trace_file != stdout) {
        fclose(g_trace_file);
        g_trace_file = NULL;
    }
    if (path == NULL) {
        g_trace_file = NULL;  /* Disable file output */
        nd500_mon_set_trace_console(NULL);  /* Restore default console */
        return 0;
    }
    g_trace_file = fopen(path, append ? "a" : "w");
    if (!g_trace_file) {
        fprintf(stderr, "Error: Cannot open trace file '%s'\n", path);
        return -1;
    }
    /* Set up console handler to capture MON output */
    nd500_mon_set_trace_console(trace_console_write_char);
    /* Also enable trace mode */
    nd500_dbg_set_trace_mode(1);
    /* Reset line start tracking for new trace session */
    g_out_at_line_start = 1;
    g_trace_pending = 0;
    g_stdout_pending = 0;
    return 0;
}

int nd500_dbg_set_trace_file(const char* path) {
    return nd500_dbg_set_trace_file_ex(path, 0);  /* Default: overwrite */
}

void nd500_dbg_close_trace_file(void) {
    if (g_trace_file && g_trace_file != stdout) {
        fclose(g_trace_file);
    }
    g_trace_file = NULL;
    nd500_mon_set_trace_console(NULL);  /* Restore default console */
}

FILE* nd500_dbg_get_trace_file(void) {
    return g_trace_file;
}

/* Flush pending console output (add newline if mid-line) */
void nd500_dbg_flush_console_output(void) {
    if (g_stdout_pending) {
        printf("\n");
        fflush(stdout);
        g_stdout_pending = 0;
    }
    if (g_trace_pending && g_trace_file) {
        fprintf(g_trace_file, "\n");
        fflush(g_trace_file);
        g_trace_pending = 0;
        g_out_at_line_start = 1;
    }
}

/* Memory trace mode functions */
int nd500_dbg_set_memtrace(int flags) {
    g_memtrace_flags = flags;
    return g_memtrace_flags;
}

int nd500_dbg_get_memtrace(void) {
    return g_memtrace_flags;
}

/* Layout constants for trace output */
#define TRACE_BYTES_PER_LINE 12  /* show up to 12 bytes on one line (includes CALL arguments) */
#define TRACE_PC_WIDTH       10  /* "0x0802D467" */
#define TRACE_BYTES_WIDTH    35  /* 12 bytes * 3 chars - 1 = 35 */
#define TRACE_DISASM_WIDTH   60  /* extended width for disassembly with operands */

/* Format flags as string: PDZSCKO (uppercase=set, lowercase=clear) */
static void format_flags(uint32_t st1, char* out) {
    /* Flag bit positions in ST1 - matching RetroCore format */
    out[0] = (st1 & (1u << 1)) ? 'P' : 'p';  /* PIA - Privileged Instructions Allowed */
    out[1] = (st1 & (1u << 4)) ? 'D' : 'd';  /* PSD - Process Switch Disabled */
    out[2] = (st1 & (1u << 5)) ? 'Z' : 'z';  /* Zero */
    out[3] = (st1 & (1u << 7)) ? 'S' : 's';  /* Sign */
    out[4] = (st1 & (1u << 6)) ? 'C' : 'c';  /* Carry */
    out[5] = (st1 & (1u << 8)) ? 'K' : 'k';  /* K (destination full) */
    out[6] = (st1 & (1u << 9)) ? 'O' : 'o';  /* Overflow */
    out[7] = '\0';
}

/*
 * Detect MON call from instruction string and format info
 *
 * Checks if mnemonic is "call $0xF8xxxxxx,..." (segment 31 = SINTRAN MON)
 * Returns formatted string like "| MON 3B [EXIT/EXITT]" or empty string
 *
 * @param mnemonic  Full instruction string (e.g., "call         $0xF8000003,$0x0")
 * @param out       Output buffer for MON info string
 * @param out_size  Size of output buffer
 * @return          1 if MON call detected, 0 otherwise
 */
static int format_mon_call_info(const char* mnemonic, char* out, size_t out_size) {
    if (!mnemonic || !out || out_size == 0) {
        out[0] = '\0';
        return 0;
    }

    /* Skip leading whitespace */
    while (*mnemonic && isspace((unsigned char)*mnemonic)) mnemonic++;

    /* Check if instruction starts with "call" (case insensitive) */
    if (strncasecmp(mnemonic, "call", 4) != 0) {
        out[0] = '\0';
        return 0;
    }

    /* Look for segment 31 address pattern: $0xF8 or $0xf8 */
    const char* addr_start = strstr(mnemonic, "$0xF8");
    if (!addr_start) addr_start = strstr(mnemonic, "$0xf8");
    if (!addr_start) {
        out[0] = '\0';
        return 0;
    }

    /* Parse the hex address after "$0x" */
    uint32_t target_addr = 0;
    if (sscanf(addr_start + 1, "0x%X", &target_addr) != 1 &&
        sscanf(addr_start + 1, "0x%x", &target_addr) != 1) {
        out[0] = '\0';
        return 0;
    }

    /* Verify segment 31 (top 5 bits = 0x1F = 31) */
    uint32_t segment = (target_addr >> 27) & 0x1F;
    if (segment != 31) {
        out[0] = '\0';
        return 0;
    }

    /* Extract MON number from address offset (lower 27 bits) */
    uint32_t mon_number = target_addr & 0x07FFFFFF;

    /* Get MON call name and octal string from registry */
    const char* octal = nd500_mon_octal(mon_number);
    const char* short_name = nd500_mon_name(mon_number);
    const char* long_name = nd500_mon_long_name(mon_number);

    /* Format output: | MON 3B [EXIT/EXITT] */
    if (short_name && long_name) {
        snprintf(out, out_size, " | MON %s [%s/%s]",
                 octal ? octal : "???",
                 short_name, long_name);
    } else if (short_name) {
        snprintf(out, out_size, " | MON %s [%s]",
                 octal ? octal : "???", short_name);
    } else if (octal) {
        snprintf(out, out_size, " | MON %s [unregistered]", octal);
    } else {
        snprintf(out, out_size, " | MON %u [unregistered]", mon_number);
    }

    return 1;
}

/*
 * Two-phase trace: before execution
 * Format: PC BYTES(max 6) MNEMONIC(40 wide) | I1[x] I2[x] I3[x] I4[x] [flags] B[x] L[x] R[x] TOS[x] [MON info]
 *         (continuation bytes if >6)
 */
void nd500_dbg_trace_before(uint32_t pc, const char* mnemonic,
                            const uint8_t* instr_bytes, int instr_len,
                            uint32_t* before_regs) {
    if (!nd500_dbg_get_trace_mode()) return;

    int nbytes = (instr_len > 32) ? 32 : instr_len;

    /* Format flags string */
    char flag_str[8];
    format_flags(before_regs[8], flag_str);

    /* Build register state string */
    char regs_str[256];
    snprintf(regs_str, sizeof(regs_str),
             "I1[%08X] I2[%08X] I3[%08X] I4[%08X] [%s] B[%08X] L[%08X] R[%08X] TOS[%08X]",
             before_regs[1], before_regs[2], before_regs[3], before_regs[4],
             flag_str,
             before_regs[6], before_regs[5], before_regs[7], before_regs[9]);

    /* Format first 6 bytes */
    char bytes_str[64];
    int bytes_pos = 0;
    int first_chunk = (nbytes > TRACE_BYTES_PER_LINE) ? TRACE_BYTES_PER_LINE : nbytes;
    for (int i = 0; i < first_chunk; i++) {
        if (i > 0) bytes_str[bytes_pos++] = ' ';
        bytes_pos += snprintf(bytes_str + bytes_pos, sizeof(bytes_str) - bytes_pos, "%02X", instr_bytes[i]);
    }
    bytes_str[bytes_pos] = '\0';

    /* Use mnemonic directly */
    const char* mnem = mnemonic ? mnemonic : "???";

    /* Check if this is a MON call (call to segment 31) */
    char mon_info[128];
    format_mon_call_info(mnem, mon_info, sizeof(mon_info));

    /* Output to trace file if set, otherwise stdout */
    FILE* out = g_trace_file ? g_trace_file : stdout;

    /* Print first line: PC + bytes + mnemonic + registers + MON info */
    fprintf(out, "0x%08X %-*s %-*s | %s%s\n",
           pc,
           TRACE_BYTES_WIDTH, bytes_str,
           TRACE_DISASM_WIDTH, mnem,
           regs_str, mon_info);

    /* Print continuation lines for remaining bytes (>6) */
    int offset = TRACE_BYTES_PER_LINE;
    while (offset < nbytes) {
        int chunk = (nbytes - offset > TRACE_BYTES_PER_LINE) ? TRACE_BYTES_PER_LINE : (nbytes - offset);
        bytes_pos = 0;
        for (int i = 0; i < chunk; i++) {
            if (i > 0) bytes_str[bytes_pos++] = ' ';
            bytes_pos += snprintf(bytes_str + bytes_pos, sizeof(bytes_str) - bytes_pos, "%02X", instr_bytes[offset + i]);
        }
        bytes_str[bytes_pos] = '\0';
        /* Indent continuation: PC_WIDTH + 1 space */
        fprintf(out, "%*s%s\n", TRACE_PC_WIDTH + 1, "", bytes_str);
        offset += TRACE_BYTES_PER_LINE;
    }
}

/*
 * Two-phase trace: after execution
 * Prints register changes: "  -> I1=xxx B=xxx L=xxx ..."
 */
void nd500_dbg_trace_after(uint32_t* before_regs, uint32_t* after_regs) {
    if (!nd500_dbg_get_trace_mode()) return;

    /* If console output occurred mid-instruction, add newline to trace file to separate */
    /* Note: Don't add newline to stdout - let program output appear exactly as intended */
    if (g_trace_pending && g_trace_file) {
        fprintf(g_trace_file, "\n");
        g_trace_pending = 0;
        g_out_at_line_start = 1;  /* Next [OUT] should get prefix */
    }

    int any_changed = 0;
    char changes[512];
    int pos = 0;

    /* Start with arrow prefix */
    pos += snprintf(changes + pos, sizeof(changes) - pos, "  -> ");

    /* Check I1-I4 */
    if (after_regs[1] != before_regs[1]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "I1=%08X ", after_regs[1]);
        any_changed = 1;
    }
    if (after_regs[2] != before_regs[2]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "I2=%08X ", after_regs[2]);
        any_changed = 1;
    }
    if (after_regs[3] != before_regs[3]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "I3=%08X ", after_regs[3]);
        any_changed = 1;
    }
    if (after_regs[4] != before_regs[4]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "I4=%08X ", after_regs[4]);
        any_changed = 1;
    }

    /* Check flags (ST1) */
    if (after_regs[8] != before_regs[8]) {
        char flag_str[8];
        format_flags(after_regs[8], flag_str);
        pos += snprintf(changes + pos, sizeof(changes) - pos, "[%s] ", flag_str);
        any_changed = 1;
    }

    /* Check B, L, R, TOS */
    if (after_regs[6] != before_regs[6]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "B=%08X ", after_regs[6]);
        any_changed = 1;
    }
    if (after_regs[5] != before_regs[5]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "L=%08X ", after_regs[5]);
        any_changed = 1;
    }
    if (after_regs[7] != before_regs[7]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "R=%08X ", after_regs[7]);
        any_changed = 1;
    }
    if (after_regs[9] != before_regs[9]) {
        pos += snprintf(changes + pos, sizeof(changes) - pos, "TOS=%08X ", after_regs[9]);
        any_changed = 1;
    }

    /* Only print if something changed */
    if (any_changed) {
        /* Remove trailing space */
        if (pos > 0 && changes[pos-1] == ' ') changes[pos-1] = '\0';
        /* Output to trace file if set, otherwise stdout */
        FILE* out = g_trace_file ? g_trace_file : stdout;
        fprintf(out, "%s\n", changes);
    }
}

/* Profiling functions */
int nd500_dbg_set_profiling(int onoff) {
    g_profiling = onoff ? 1 : 0;
    return g_profiling;
}

int nd500_dbg_get_profiling(void) {
    const int now = g_profiling;
    if (now >= 0) return now;
    return g_profiling = nd500_settings()->profile;
}

void nd500_dbg_profile_instruction(const char* mnemonic) {
    if (!nd500_dbg_get_profiling() || !mnemonic) return;

    g_total_instructions++;

    /* Find existing entry or create new one */
    for (int i = 0; i < g_profile_count; i++) {
        if (strcmp(g_profile_entries[i].mnemonic, mnemonic) == 0) {
            g_profile_entries[i].count++;
            return;
        }
    }

    /* Add new entry if we have space */
    if (g_profile_count < MAX_PROFILE_ENTRIES) {
        strncpy(g_profile_entries[g_profile_count].mnemonic, mnemonic, sizeof(g_profile_entries[g_profile_count].mnemonic) - 1);
        g_profile_entries[g_profile_count].mnemonic[sizeof(g_profile_entries[g_profile_count].mnemonic) - 1] = '\0';
        g_profile_entries[g_profile_count].count = 1;
        g_profile_entries[g_profile_count].total_cycles = 1; /* Placeholder */
        g_profile_count++;
    }
}

void nd500_dbg_show_profile(void) {
    if (g_total_instructions == 0) {
        printf("No profiling data available\n");
        return;
    }

    printf("\n=== INSTRUCTION PROFILE ===\n");
    printf("Total instructions executed: %u\n", g_total_instructions);
    printf("\nInstruction frequency:\n");
    printf("%-12s %8s %8s\n", "Mnemonic", "Count", "Percent");
    printf("%-12s %8s %8s\n", "---------", "-----", "-------");

    for (int i = 0; i < g_profile_count; i++) {
        float percent = (float)g_profile_entries[i].count * 100.0f / g_total_instructions;
        printf("%-12s %8u %7.1f%%\n",
               g_profile_entries[i].mnemonic,
               g_profile_entries[i].count,
               percent);
    }
    printf("\n");
}

void nd500_dbg_reset_profile(void) {
    g_profile_count = 0;
    g_total_instructions = 0;
    memset(g_profile_entries, 0, sizeof(g_profile_entries));
    printf("Profiling data reset\n");
}

/* Call stack functions */
void nd500_dbg_call_stack_push(uint32_t pc, uint32_t return_addr) {
    if (g_call_stack_depth >= MAX_CALL_STACK) {
        printf("Warning: Call stack overflow (max %d levels)\n", MAX_CALL_STACK);
        return;
    }

    g_call_stack[g_call_stack_depth].pc = pc;
    g_call_stack[g_call_stack_depth].return_addr = return_addr;
    g_call_stack[g_call_stack_depth].symbol = ndlib_symbols_name_for_addr(pc);
    g_call_stack_depth++;
}

void nd500_dbg_call_stack_pop(void) {
    if (g_call_stack_depth > 0) {
        g_call_stack_depth--;
    }
}

void nd500_dbg_show_backtrace(void) {
    if (g_call_stack_depth == 0) {
        printf("Call stack is empty\n");
        return;
    }

    printf("\n=== CALL STACK ===\n");
    printf("Depth  PC        Return   Symbol\n");
    printf("-----  --------  -------- ------\n");

    for (int i = g_call_stack_depth - 1; i >= 0; i--) {
        const char* symbol = g_call_stack[i].symbol;
        if (!symbol || !*symbol) symbol = "unknown";

        printf("%5d  0x%08X 0x%08X %s\n",
               g_call_stack_depth - i,
               g_call_stack[i].pc,
               g_call_stack[i].return_addr,
               symbol);
    }
    printf("\n");
}

void nd500_dbg_call_stack_reset(void) {
    g_call_stack_depth = 0;
    memset(g_call_stack, 0, sizeof(g_call_stack));
    printf("Call stack reset\n");
}

/* Invalid instruction trap functions */
int nd500_dbg_set_trap_invalid(int onoff) {
    g_trap_invalid = onoff;
    return 0;
}

int nd500_dbg_get_trap_invalid(void) {
    const int now = g_trap_invalid;
    if (now == -1) {
        /* NOTE: the code this replaced assigned 1 in BOTH branches, so
         * ND500X_TRAP_INVALID has never had any effect - trapping invalid
         * opcodes is unconditionally on. Reproduced exactly; see the catalog
         * note in nd500_settings.h. */
        return g_trap_invalid = nd500_settings()->trap_invalid;
    }
    return now;
}

void nd500_dbg_toggle_trap_invalid(void) {
    int current = nd500_dbg_get_trap_invalid();
    nd500_dbg_set_trap_invalid(!current);
    printf("Invalid instruction trap: %s\n", !current ? "ON" : "OFF");
}

/* Trap state management functions */
void nd500_dbg_clear_traps(void) {
    nd500_trap_clear();
}

int nd500_dbg_trap_occurred(void) {
    return nd500_trap_occurred();
}

const char* nd500_dbg_get_trap_description(void) {
    const Nd500TrapState* trap = nd500_trap_get_state();
    if (trap && trap->trap_occurred) {
        return trap->trap_description;
    }
    return NULL;
}

/* Breakpoint helper functions */
bool nd500_dbg_has_breakpoint_at(Nd500Machine* m, uint32_t addr) {
    if (!m || !m->bp_mgr) return false;

    for (int i = 0; i < m->bp_mgr->bp_count; i++) {
        if (m->bp_mgr->breakpoints[i].enabled &&
            m->bp_mgr->breakpoints[i].address == addr) {
            return true;
        }
    }
    return false;
}


