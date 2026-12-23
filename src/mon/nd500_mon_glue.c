/*
 * nd500_mon_glue.c - SINTRAN III monitor-call emulation, backed by ndmonlib (library nd500_mon).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Until 2026-12-01 this was src/cpu/nd500_mon_sintran.c, compiled into nd500_cpu. It moved
 * into a library of its own so that the CPU library holds no ndmonlib code and a host
 * (nd500x, sintranx) gives the CPU its handler with a context (docs/RUN-PROGRAM-LIBRARY.md):
 * nd500_mon_glue_call is that handler, nd500_mon_install gives it and the services.
 *
 * Everything in this file was lifted verbatim out of nd500_indirect.c on
 * 2026-08-08 (memory-access callbacks, the MonContext construction, the
 * CARVE-BOUT diagnostic and the post-dispatch wait/halt/break handling). No
 * behaviour was changed by the move - only its location.
 *
 * WHY IT MOVED. nd500_indirect.c is on the path of the NDIX front-end call
 * (MON 600 = fecall), which is the ONLY monitor call NDIX makes. Because that
 * file used to #include <ndmon/mon.h>
#include <ndmon/mon_log.h>, every consumer of nd500_cpu inherited a
 * dependency on the ndmonlib submodule even when all it wanted was to boot
 * NDIX. Splitting the SINTRAN half out means:
 *
 *     MON 600  -> nd500_fecall.c            (nd500x only, no dependency)
 *     all else -> here                      (ndmonlib, optional)
 *
 * so nd500_cpu and nd500_machine can be linked into another host - nd100x's
 * WASM build in particular - without ndmonlib at all.
 */

#include "nd500_mon_glue.h"
#include "nd500_mon_sintran.h"
#include "nd500_indirect.h"
#include "nd500_mmu.h"
#include "instruction_helpers.h"
#include "cpu_protos.h"   /* nd500_quiet */
#include "../machine/machine_protos.h"
#include <ndmon/mon.h>
#include <ndmon/mon_log.h>
#include <ndmon/mon_file_table.h>
#include <ndmon/mon_session.h>
#include <stdio.h>
#include <stdlib.h>   /* getenv */
#include <string.h>
#include <stdarg.h>
#include "nd500_settings.h"   /* emulator knobs, as plain fields */

/* The segment callbacks used below are declared in nd500_mmu.h. */

/* Adapter: resolve the 0xFF "current domain" sentinel before flushing. */
static int mon_writeback_file_segment(void* cpu_ptr, uint8_t domain, uint32_t segment,
                                      const char* host_path)
{
    Nd500Cpu* c = (Nd500Cpu*)cpu_ptr;
    if (domain == 0xFF && c) domain = (uint8_t)c->CED;
    return nd500_segment_writeback(cpu_ptr, domain, segment, host_path);
}

/* =========================================================================
 * MEMORY ACCESS CALLBACKS FOR LIBMON
 *
 * These callbacks allow libmon handlers to read/write memory through
 * the ND-500 MMU when necessary.
 * ========================================================================= */

/* An argument that crosses a 2 KB page: the next page can be in any frame, so the
 * split accessors of instruction_helpers.c make the access. */
static int mon_crosses_page(const Nd500Cpu* cpu, uint32_t addr, uint32_t span) {
    return cpu->machine->mmu_enabled && (addr & (uint32_t)(NBPG - 1)) + span > (uint32_t)NBPG;
}

static uint32_t mon_read_word_cb(void* cpu_ptr, uint32_t addr) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine) return 0;
    if (mon_crosses_page(cpu, addr, 4)) return nd500_read_memory_32(cpu, addr);

    /* Use MMU if enabled, otherwise direct access */
    uint32_t phys_addr = addr;
    if (cpu->machine->mmu_enabled) {
        phys_addr = nd500_mmu_translate(cpu, addr, 0, 0); /* read, data */
    }

    /* Read 32-bit word (big-endian on ND-500) */
    uint32_t value = 0;
    value |= (uint32_t)nd500_bus_read8(cpu->machine, phys_addr) << 24;
    value |= (uint32_t)nd500_bus_read8(cpu->machine, phys_addr + 1) << 16;
    value |= (uint32_t)nd500_bus_read8(cpu->machine, phys_addr + 2) << 8;
    value |= (uint32_t)nd500_bus_read8(cpu->machine, phys_addr + 3);
    return value;
}

static void mon_write_word_cb(void* cpu_ptr, uint32_t addr, uint32_t val) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine) return;
    if (mon_crosses_page(cpu, addr, 4)) { nd500_write_memory_32(cpu, addr, val); return; }

    /* Use MMU if enabled, otherwise direct access */
    uint32_t phys_addr = addr;
    if (cpu->machine->mmu_enabled) {
        phys_addr = nd500_mmu_translate(cpu, addr, 1, 0); /* write, data */
    }

    /* Write 32-bit word (big-endian on ND-500) */
    nd500_bus_write8(cpu->machine, phys_addr, (uint8_t)(val >> 24));
    nd500_bus_write8(cpu->machine, phys_addr + 1, (uint8_t)(val >> 16));
    nd500_bus_write8(cpu->machine, phys_addr + 2, (uint8_t)(val >> 8));
    nd500_bus_write8(cpu->machine, phys_addr + 3, (uint8_t)val);
}

/* Physical-memory word access (bypasses the MMU) for fecall packets, which are
 * addressed by ND-100 word address (ND-500 byte = word<<1 - private). Operates
 * on `machine` directly. Big-endian, matching ND-500 memory order. */
static uint32_t mon_read_phys_word_cb(void* m, uint32_t phys) {
    Nd500Machine* machine = (Nd500Machine*)m;
    if (!machine) return 0;
    uint32_t v = 0;
    v |= (uint32_t)nd500_bus_read8(machine, phys)     << 24;
    v |= (uint32_t)nd500_bus_read8(machine, phys + 1) << 16;
    v |= (uint32_t)nd500_bus_read8(machine, phys + 2) << 8;
    v |= (uint32_t)nd500_bus_read8(machine, phys + 3);
    return v;
}

static void mon_write_phys_word_cb(void* m, uint32_t phys, uint32_t val) {
    Nd500Machine* machine = (Nd500Machine*)m;
    if (!machine) return;
    nd500_bus_write8(machine, phys,     (uint8_t)(val >> 24));
    nd500_bus_write8(machine, phys + 1, (uint8_t)(val >> 16));
    nd500_bus_write8(machine, phys + 2, (uint8_t)(val >> 8));
    nd500_bus_write8(machine, phys + 3, (uint8_t)val);
}

static uint8_t mon_read_phys_byte_cb(void* m, uint32_t phys) {
    Nd500Machine* machine = (Nd500Machine*)m;
    if (!machine) return 0;
    return nd500_bus_read8(machine, phys);
}

static void mon_write_phys_byte_cb(void* m, uint32_t phys, uint8_t val) {
    Nd500Machine* machine = (Nd500Machine*)m;
    if (!machine) return;
    nd500_bus_write8(machine, phys, val);
}

static uint8_t mon_read_byte_cb(void* cpu_ptr, uint32_t addr) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine) return 0;

    /* Use MMU if enabled */
    uint32_t phys_addr = addr;
    if (cpu->machine->mmu_enabled) {
        phys_addr = nd500_mmu_translate(cpu, addr, 0, 0);
    }

    return nd500_bus_read8(cpu->machine, phys_addr);
}

static void mon_write_byte_cb(void* cpu_ptr, uint32_t addr, uint8_t val) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine) return;

    /* Use MMU if enabled */
    uint32_t phys_addr = addr;
    if (cpu->machine->mmu_enabled) {
        phys_addr = nd500_mmu_translate(cpu, addr, 1, 0);
    }

    nd500_bus_write8(cpu->machine, phys_addr, val);
}

static uint16_t mon_read_halfword_cb(void* cpu_ptr, uint32_t addr) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine) return 0;
    if (mon_crosses_page(cpu, addr, 2)) return nd500_read_memory_16(cpu, addr);

    /* Use MMU if enabled */
    uint32_t phys_addr = addr;
    if (cpu->machine->mmu_enabled) {
        phys_addr = nd500_mmu_translate(cpu, addr, 0, 0);
    }

    /* Read 16-bit halfword (big-endian on ND-500) */
    uint16_t value = 0;
    value |= (uint16_t)nd500_bus_read8(cpu->machine, phys_addr) << 8;
    value |= (uint16_t)nd500_bus_read8(cpu->machine, phys_addr + 1);
    return value;
}

static void mon_write_halfword_cb(void* cpu_ptr, uint32_t addr, uint16_t val) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu || !cpu->machine) return;
    if (mon_crosses_page(cpu, addr, 2)) { nd500_write_memory_16(cpu, addr, val); return; }

    /* Use MMU if enabled */
    uint32_t phys_addr = addr;
    if (cpu->machine->mmu_enabled) {
        phys_addr = nd500_mmu_translate(cpu, addr, 1, 0);
    }

    /* Write 16-bit halfword (big-endian on ND-500) */
    nd500_bus_write8(cpu->machine, phys_addr, (uint8_t)(val >> 8));
    nd500_bus_write8(cpu->machine, phys_addr + 1, (uint8_t)val);
}

static void mon_set_k_flag_cb(void* cpu_ptr, int value) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu) return;

    if (value) {
        cpu->ST1 |= (1u << ND500_ST_BIT_K);  /* Set K flag */
    } else {
        cpu->ST1 &= ~(1u << ND500_ST_BIT_K); /* Clear K flag */
    }
}

static void mon_set_error_code_cb(void* cpu_ptr, int32_t code) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu) return;

    /* Error code goes in I1 register */
    cpu->I[0] = (uint32_t)code;
}

static void mon_set_i1_cb(void* cpu_ptr, uint32_t value) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu) return;
    cpu->I[0] = value;
}

static uint32_t mon_get_i1_cb(void* cpu_ptr) {
    Nd500Cpu* cpu = (Nd500Cpu*)cpu_ptr;
    if (!cpu) return 0;
    return cpu->I[0];
}

/* =========================================================================
 * THE DISPATCH ITSELF
 *
 * Called from nd500_indirect.c for every segment-31 call EXCEPT MON 600,
 * which is intercepted before this point and handed to nd500_fecall().
 * ========================================================================= */

/* The stop notices: printed on stdout as before, or, when the glue collects them
 * (Nd500MonGlue.collect_stop, the run call), added to glue->stop_text for the caller. */
static void glue_say(Nd500MonGlue* glue, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (glue && glue->collect_stop) {
        size_t n = strlen(glue->stop_text);
        if (n < sizeof glue->stop_text - 1)
            vsnprintf(glue->stop_text + n, sizeof glue->stop_text - n, fmt, ap);
    } else {
        vprintf(fmt, ap);
    }
    va_end(ap);
}

/* The stop text in lines of at most 80 characters, each "[STOP] " and part of text, broken at a space
 * (a word longer than a line is cut where the line is full), each ending in a new line. The consoles
 * are 80 columns wide; a longer line was cut off at the edge and the end of the reason was lost. */
void nd500_stop_wrap(const char* text, void (*line)(void* arg, const char* s), void* arg) {
    static const char prefix[] = "[STOP] ";
    enum { COLUMNS = 80 };
    const size_t room = COLUMNS - (sizeof prefix - 1u);
    char out[COLUMNS + 1];
    while (*text == ' ') text++;
    do {
        size_t n = strlen(text);
        if (n > room) {
            n = room;
            while (n > 0u && text[n] != ' ') n--;
            if (n == 0u) n = room;
        }
        snprintf(out, sizeof out, "%s%.*s", prefix, (int)n, text);
        line(arg, out);
        text += n;
        while (*text == ' ') text++;
    } while (*text != '\0');
}

typedef struct StopText { char* out; size_t size; } StopText;

static void stop_text_line(void* arg, const char* s) {
    StopText* t = (StopText*)arg;
    const size_t n = strlen(t->out);
    if (n + 1u < t->size) snprintf(t->out + n, t->size - n, "%s\n", s);
}

void nd500_stop_text_append(char* out, size_t size, const char* reason) {
    StopText t = {out, size};
    if (size == 0u) return;
    nd500_stop_wrap(reason, stop_text_line, &t);
}

static void glue_stop_line(void* arg, const char* s) {
    glue_say((Nd500MonGlue*)arg, "%s\n", s);
}

static void glue_stop(Nd500MonGlue* glue, const char* reason) {
    nd500_stop_wrap(reason, glue_stop_line, glue);
}

static int glue_call(void* context, Nd500Cpu* cpu, const Nd500MonCall* call,
                        uint32_t* out_resolved)
{
    if (!cpu || !call) return INDIRECT_ERROR;
    Nd500MonGlue* glue = (Nd500MonGlue*)context;
    const uint32_t mon_number = call->mon_number;
    const uint32_t instruction_addr = call->instruction_addr;
    const uint32_t arg_count = call->arg_count;
    const uint32_t* arg_addresses = call->arg_addresses;

    /* Build MON context */
    MonContext ctx;
    memset(&ctx, 0, sizeof(ctx));

    ctx.cpu = cpu;
    ctx.machine = cpu->machine;
    ctx.mon_number = mon_number;
    ctx.instruction_address = instruction_addr;
    ctx.return_address = cpu->pending_call_return_address;
    ctx.arg_count = arg_count;
    ctx.session = glue ? glue->session : NULL; /* NULL: the console session */

    /* Copy argument addresses, and log the arguments at DEBUG level. Logged here, not in the
     * CALL instruction, so that every ndmonlib call for a monitor call is made on the thread
     * this handler runs on (docs/RUN-PROGRAM-LIBRARY.md). */
    for (uint32_t i = 0; i < arg_count && i < MON_MAX_ARGS; i++) {
        const char* arg_mon = mon_get_name(mon_number);
        nd500_mon_log_debug("MON %oB (%s) arg[%u]: mode=%d, ea=0x%08X", mon_number,
                arg_mon ? arg_mon : "?", i, (int)cpu->extra_operands[i].mode, arg_addresses[i]);
        ctx.arg_addresses[i] = arg_addresses[i];
    }

    /* Setup memory access callbacks */
    ctx.read_word = mon_read_word_cb;
    ctx.write_word = mon_write_word_cb;
    ctx.read_halfword = mon_read_halfword_cb;
    ctx.write_halfword = mon_write_halfword_cb;
    ctx.read_byte = mon_read_byte_cb;
    ctx.write_byte = mon_write_byte_cb;
    ctx.read_phys_word = mon_read_phys_word_cb;
    ctx.write_phys_word = mon_write_phys_word_cb;
    ctx.read_phys_byte = mon_read_phys_byte_cb;
    ctx.write_phys_byte = mon_write_phys_byte_cb;

    /* Setup flag/register callbacks */
    ctx.set_k_flag = mon_set_k_flag_cb;
    ctx.set_error_code = mon_set_error_code_cb;
    ctx.set_i1 = mon_set_i1_cb;
    ctx.get_i1 = mon_get_i1_cb;

    /* Setup segment allocation callbacks */
    ctx.allocate_segment = nd500_mon_allocate_segment;
    ctx.connect_file_as_segment = nd500_mon_connect_file_as_segment;
    ctx.writeback_file_segment = mon_writeback_file_segment;
    ctx.release_file_segment = nd500_segment_release;

    /* [CARVE-BOUT] One-shot: when NC issues WFILE(120B) to the scratch file
     * 100 (octal, =64 dec), walk the ND-500 frame chain (B -> PREVB/RETA) to
     * recover which routine chose the scratch file number for the object
     * write. RETA is at frame+4, PREVB at frame+0 (see Ents.c). */
    if (nd500_settings()->carve_bout && mon_number == 80 /* 120B WFILE */ && arg_count >= 1) {
        uint32_t fno = ctx.read_word ? ctx.read_word(cpu, ctx.arg_addresses[0]) : 0xFFFFFFFF;
        uint32_t blk = (arg_count >= 4 && ctx.read_word) ? ctx.read_word(cpu, ctx.arg_addresses[3]) : 0xFFFFFFFF;
        if (fno == 64 /* file 100 octal */ && blk >= 1 && blk <= 8 /* object blocks only */) {
            fprintf(stderr, "[CARVE-BOUT] WFILE file100 block=%u object write; frame chain:\n", blk);
            uint32_t frame = cpu->B;
            for (int lvl = 0; lvl < 10 && frame != 0 && frame != 0xFFFFFFFF; lvl++) {
                uint32_t reta  = ctx.read_word(cpu, frame + 4);
                uint32_t prevb = ctx.read_word(cpu, frame + 0);
                fprintf(stderr, "[CARVE-BOUT]   L%d B=0x%08X RETA=0x%08X PREVB=0x%08X\n",
                        lvl, frame, reta, prevb);
                if (prevb == frame) break; /* self-loop guard */
                frame = prevb;
            }
        }
    }

    /* CPU time (ndmonlib mon_cpu_executed): the instructions this CPU executed since the last
     * monitor call, for the program that calls now. A reset of the count (a new machine) starts
     * again from 0. mon_cpu_executed adds to the session being served, and ndmonlib serves the
     * program's own session only inside mon_dispatch, so it is served here for the count: before,
     * every instruction went to whichever session was served (sintranx gave each ND-500 program 0
     * from 114B). What was reported is kept per machine (the glue), not once for every CPU in the
     * process: sintranx runs one ND-500 machine for each domain. */
    {
        static uint64_t reported_no_glue;
        uint64_t* reported = glue ? &glue->cpu_reported : &reported_no_glue;
        const uint64_t now = cpu->instruction_count;
        MonSession* before = ctx.session ? mon_session_serve(ctx.session) : NULL;
        mon_cpu_executed(MON_CPU_ND500, now >= *reported ? now - *reported : now);
        if (ctx.session) (void)mon_session_serve(before);
        *reported = now;
    }

    /* Dispatch MON call */
    mon_wait_enter(glue ? &glue->wait : NULL, &ctx);
    const uint32_t input_before = mon_program_input_taken(ctx.session);
    MonResult result = mon_dispatch(&ctx);
    if (mon_program_input_taken(ctx.session) != input_before) {
        nd500_fault_loop_progress(cpu);   /* the call gave the program input or file bytes */
    }
    (void)result; /* Result is informational - check flags instead */

    /* ND-500 specific: Place error code in W1 if error occurred
     * This is redundant with the set_error_code callback, but ensures
     * the error code is always placed in W1 for ND-500 */
    if (ctx.error_flag && ctx.error_code != 0) {
        cpu->I[0] = (uint32_t)ctx.error_code;  /* W1 = I[0] on ND-500 */
    }

    /* The call waits for something of its own, not for typed input (ndmonlib mon_wait.h): noted
     * in the glue, for nd500_run_execute to make on the program's thread. The CALLG is retried
     * as below. With no glue, or not under nd500_run_execute, nobody would make the wait. */
    if (mon_wait_note(glue ? &glue->wait : NULL, &ctx) < 0) {
        ctx.wait_requested = 0;
        mon_request_halt(&ctx, "the call waits for something of its own, and no run library makes the wait");
    }

    /* Check for blocking-read suspend (INBT/terminal read with no input).
     * The MON call is NOT committed: rewind PC to the CALLG instruction so
     * that when the host feeds input and resumes, the MON call re-executes
     * and this time finds the byte. Stop the run loop with STOP_WAIT_INPUT.
     * This models SINTRAN suspending the process at the point of the read
     * instead of the emulator busy-spinning on EOF. */
    if (ctx.wait_requested) {
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_WAIT_INPUT;
        cpu->machine->stop_addr = instruction_addr;
        cpu->machine->stop_data = ctx.wait_device;
        nd500_dbg_flush_console_output();
        *out_resolved = instruction_addr;  /* retry the CALLG on resume */
        return INDIRECT_WAIT;
    }

    /* Check for halt request (MON 0B LEAVE or unimplemented) */
    if (ctx.halt_requested) {
        if (glue) {
            glue->program_ended = ctx.program_ended ? 1 : 0;
            glue->user_break = ctx.user_break ? 1 : 0;
        }
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_MON_HALT;
        cpu->machine->stop_addr = cpu->PC;
        cpu->machine->stop_data = ctx.mon_number;
        nd500_dbg_flush_console_output();
        /* The quiet shell (--monitor) hides the notice of the program's own end (MON 0B, or
         * 317B starting another program: ctx.program_ended), but not a stop by any other call:
         * that is ndmonlib refusing a form nobody measured, and without the reason the run
         * looked like a clean end (nd-lang moncall probe M70: 70B with a file name ndmonlib
         * does not take). */
        if (!nd500_quiet || !ctx.program_ended) {
            char reason[1024];
            snprintf(reason, sizeof reason, "MON halt: %s", ctx.halt_reason ? ctx.halt_reason : "unknown reason");
            glue_stop(glue, reason);
        }
        *out_resolved = ctx.return_address;
        return INDIRECT_ERROR;
    }

    /* Check for break request (unimplemented MON with BREAK behavior) */
    if (ctx.break_requested) {
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_MON_UNIMPLEMENTED;
        cpu->machine->stop_addr = cpu->PC;
        cpu->machine->stop_data = ctx.mon_number;
        nd500_dbg_flush_console_output();
        const char* mon_name = mon_get_name(ctx.mon_number);
        /* The number comes from ctx.mon_number itself, not from ndmonlib's name table: a call
         * that is not in that table (BM-FILERE-B02 makes one) printed "MON ? (UNKNOWN)", so
         * the stop could not be named. */
        {
            char reason[256];
            snprintf(reason, sizeof reason, "Unimplemented MON %oB (%s) with %u args", (unsigned)ctx.mon_number,
                     mon_name ? mon_name : "not in ndmonlib's name table", ctx.arg_count);
            glue_stop(glue, reason);
        }
        for (uint32_t i = 0; i < ctx.arg_count && i < MON_MAX_ARGS; i++) {
            uint16_t val = ctx.read_word ? ctx.read_word(ctx.cpu, ctx.arg_addresses[i]) : 0;
            glue_say(glue, "  Arg[%u] @ 0x%08X = 0x%04X (%u)\n",
                   i, ctx.arg_addresses[i], val, val);
        }
        *out_resolved = ctx.return_address;
        return INDIRECT_BREAK;
    }

    /* MON call completed - return to caller */
    *out_resolved = ctx.return_address;
    return INDIRECT_HANDLED;
}

int nd500_mon_glue_call(void* context, Nd500Cpu* cpu, const Nd500MonCall* call,
                        uint32_t* out_resolved)
{
    if (!cpu || !cpu->trap_bound) return glue_call(context, cpu, call, out_resolved);
    /* A trap the call makes (a bad argument address) is this CPU's, on whatever thread it runs. */
    Nd500TrapState* before = nd500_trap_bind(&cpu->trap);
    const int r = glue_call(context, cpu, call, out_resolved);
    (void)nd500_trap_bind(before);
    return r;
}

/* =========================================================================
 * SERVICES AND INSTALL (nd500_mon_glue.h)
 * ========================================================================= */

/* SINTRAN file system tables (for MON 50/43/122/123 etc). */
static void glue_files_init(void)  { mon_file_table_init(); }
static void glue_files_reset(void) { mon_file_table_reset(); }

/* Route MON console output into the debugger's trace file. The ConsoleIO lives
 * here rather than in debug_api.c so that the machine layer needs no ndmonlib
 * types; debug_api.c passes only a plain function pointer. */
static ConsoleIO g_seam_console = {
    .read_char = NULL,
    .write_char = NULL,
    .char_available = NULL,
    .context = NULL
};

static void glue_set_trace_console(void (*write_char)(void* ctx, int ch)) {
    if (!write_char) {
        mon_file_table_set_console(NULL);   /* restore the default console */
        return;
    }
    g_seam_console.write_char = write_char;
    mon_file_table_set_console(&g_seam_console);
}

/* Passthrough to ndmonlib's logger, so CALL argument tracing is filtered by
 * the same `mon log level` setting as everything else. */
static void glue_log_debugv(const char* fmt, va_list ap) {
    mon_logv(MON_LOG_DEBUG, fmt, ap);
}

static const char* glue_octal(uint32_t n)     { return mon_get_octal(n); }
static const char* glue_name(uint32_t n)      { return mon_get_name(n); }
static const char* glue_long_name(uint32_t n) { return mon_get_long_name(n); }

static const Nd500MonServices g_glue_services = {
    .files_init = glue_files_init,
    .files_reset = glue_files_reset,
    .set_trace_console = glue_set_trace_console,
    .log_debugv = glue_log_debugv,
    .octal = glue_octal,
    .name = glue_name,
    .long_name = glue_long_name
};

const Nd500MonServices* nd500_mon_glue_services(void) { return &g_glue_services; }

void nd500_mon_install(Nd500Cpu* cpu, Nd500MonGlue* glue) {
    /* The SINTRAN file tables are the host's to set up, once (mon_init, or
     * nd500_mon_files_init): they are the same for every machine and an install must not
     * reset them. */
    if (nd500_mon_get_services() != &g_glue_services) {
        nd500_mon_set_services(&g_glue_services);
    }
    nd500_cpu_set_mon_handler(cpu, nd500_mon_glue_call, glue);
}
