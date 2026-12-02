/*
 * nd500_mon_seam.c - the CPU's side of the SINTRAN monitor-call seam (nd500_mon_sintran.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * nd500_cpu holds no ndmonlib code (docs/RUN-PROGRAM-LIBRARY.md). A monitor call goes to the
 * handler the creator of the CPU gave (cpu->mon_handler); the other entry points go to the
 * services table given once per process. The ndmonlib side is the library nd500_mon
 * (src/mon/nd500_mon_glue.c), which gives both through nd500_mon_install().
 *
 * With neither given, this does what the old no-ndmonlib stub (nd500_mon_sintran_stub.c, the
 * file this one was made from) did: it does not fake SINTRAN. A monitor call stops the machine
 * with a message that says why, which is far better than silently returning success and
 * letting a DOM program wander off; NDIX needs only MON 600, served by nd500_fecall.c.
 */

#include "nd500_mon_sintran.h"
#include "nd500_indirect.h"          /* IndirectCallResult */
#include "../machine/machine_protos.h"
#include <stdio.h>

static const Nd500MonServices* g_services = NULL;

/* Read by every running program, written by the first machine start (nd500_mon_install). */
void nd500_mon_set_services(const Nd500MonServices* services) {
    __atomic_store_n(&g_services, services, __ATOMIC_RELEASE);
}
const Nd500MonServices* nd500_mon_get_services(void) {
    return __atomic_load_n(&g_services, __ATOMIC_ACQUIRE);
}

int nd500_mon_sintran_available(void) {
    return nd500_mon_get_services() != NULL;
}

int nd500_mon_sintran_call(Nd500Cpu* cpu,
                           uint32_t mon_number,
                           uint32_t instruction_addr,
                           uint32_t arg_count,
                           const uint32_t* arg_addresses,
                           uint32_t* out_resolved)
{
    if (cpu && cpu->mon_handler) {
        Nd500MonCall call;
        call.mon_number = mon_number;
        call.instruction_addr = instruction_addr;
        call.arg_count = arg_count;
        call.arg_addresses = arg_addresses;
        return cpu->mon_handler(cpu->mon_context, cpu, &call, out_resolved);
    }

    /* No handler: stop rather than continue. A MON call that silently "succeeds" corrupts
     * the guest in a way that is very hard to trace back to how the CPU was set up. */
    if (cpu && cpu->machine) {
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_MON_UNIMPLEMENTED;
        cpu->machine->stop_addr = cpu->PC;
        cpu->machine->stop_data = mon_number;
    }
    nd500_dbg_flush_console_output();

    fprintf(stderr,
            "[STOP] MON %u (octal %o) with %u args: this CPU has no SINTRAN\n"
            "       MON handler (nd500_cpu_set_mon_handler, or nd500_mon_install from\n"
            "       the nd500_mon library, which needs ndmonlib: ND500X_WITH_NDMON=ON).\n"
            "       Only MON 600 (the NDIX front-end call) is available.\n",
            mon_number, mon_number, arg_count);

    if (out_resolved && cpu) *out_resolved = cpu->pending_call_return_address;
    return INDIRECT_BREAK;
}

void nd500_mon_files_init(void)  {
    const Nd500MonServices* services = nd500_mon_get_services();
    if (services && services->files_init) services->files_init();
}
void nd500_mon_files_reset(void) {
    const Nd500MonServices* services = nd500_mon_get_services();
    if (services && services->files_reset) services->files_reset();
}

void nd500_mon_set_trace_console(void (*write_char)(void* ctx, int ch)) {
    const Nd500MonServices* services = nd500_mon_get_services();
    if (services && services->set_trace_console) services->set_trace_console(write_char);
}

void nd500_mon_log_debug(const char* fmt, ...) {
    const Nd500MonServices* services = nd500_mon_get_services();
    if (!services || !services->log_debugv) return;
    va_list ap;
    va_start(ap, fmt);
    services->log_debugv(fmt, ap);
    va_end(ap);
}

/* Every caller handles NULL (the disassembly prints "[unregistered]"). */
const char* nd500_mon_octal(uint32_t mon_number) {
    const Nd500MonServices* services = nd500_mon_get_services();
    return (services && services->octal) ? services->octal(mon_number) : NULL;
}
const char* nd500_mon_name(uint32_t mon_number) {
    const Nd500MonServices* services = nd500_mon_get_services();
    return (services && services->name) ? services->name(mon_number) : NULL;
}
const char* nd500_mon_long_name(uint32_t mon_number) {
    const Nd500MonServices* services = nd500_mon_get_services();
    return (services && services->long_name) ? services->long_name(mon_number) : NULL;
}
