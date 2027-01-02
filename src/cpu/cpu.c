/*
 * cpu.c - CPU state, step loop and trap raising
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include "cpu_protos.h"
#include "instruction_helpers.h"
#include "nd500_mmu.h"
#include "nd500_domain.h"
#include "nd500_fecall.h"
#include "../machine/machine_protos.h"
#include "../machine/breakpoints.h"
#include "../disasm/nd500_disasm.h"
#include "nd500_settings.h"   /* emulator knobs, as plain fields */
#include "nd500_tlb.h"

/* Trap state.
 *
 * g_trap_state is the DEFAULT store: one ND-500 per process, which is what
 * standalone nd500x, its debugger and the NDIX browser build are. An embedder
 * that runs several CPUs gives each its own store and binds it on the thread
 * that is about to step that CPU, with nd500_trap_bind_thread_state(). Without
 * that, four CPUs on four host threads share one trap_occurred flag: a trap
 * raised by one CPU aborts the instruction another is executing, and a clear
 * by one loses the other's fault.
 *
 * The binding is per THREAD and not per CPU argument because
 * nd500_trap_occurred() has about 300 callers with no CPU in reach. A build
 * with no threads (WebAssembly) has one "thread", so binding before each
 * CPU's step still separates them. */
Nd500TrapState g_trap_state = {0};
static _Thread_local Nd500TrapState *t_trap_state = NULL;

static inline Nd500TrapState *trap_state(void)
{
    return (t_trap_state != NULL) ? t_trap_state : &g_trap_state;
}

Nd500TrapState *nd500_trap_bind(Nd500TrapState *state)
{
    Nd500TrapState *before = t_trap_state;
    t_trap_state = state;
    return before;
}

/* A CPU in a run is touched by a thread that has not bound its store: its trap would go to another
 * program, silently. Checked in debug builds. */
static inline void trap_check_bound(const Nd500Cpu *cpu)
{
#ifndef NDEBUG
    if (cpu != NULL && cpu->trap_bound && t_trap_state != &cpu->trap)
    {
        fprintf(stderr, "ND-500: this thread has not bound the trap store of the CPU it uses "
                        "(nd500_trap_bind)\n");
        abort();
    }
#else
    (void)cpu;
#endif
}

void nd500_trap_bind_thread_state(Nd500TrapState *state)
{
    t_trap_state = state;   /* NULL goes back to the process-wide default */
}

/* The memory lock of a test-and-set. One pair for the whole process: the lock is
 * the bus-wide mutex of the shared MFbus pool, not a per-CPU object. Both NULL
 * when nothing shares this CPU's memory (standalone nd500x, NDIX in the browser),
 * and then begin/end do nothing. Installed before any CPU thread starts and
 * removed after the last one has been joined, so the pointers are not written
 * while a CPU is reading them. */
static void (*s_tset_lock_fn)(void) = NULL;
static void (*s_tset_unlock_fn)(void) = NULL;

void nd500_set_tset_lock(void (*lock)(void), void (*unlock)(void))
{
    /* Both or neither: half a pair could take a lock it cannot give back. */
    if (lock == NULL || unlock == NULL) {
        s_tset_lock_fn = NULL;
        s_tset_unlock_fn = NULL;
        return;
    }
    s_tset_lock_fn = lock;
    s_tset_unlock_fn = unlock;
}

void nd500_tset_lock_begin(void)
{
    if (s_tset_lock_fn != NULL) {
        s_tset_lock_fn();
    }
}

void nd500_tset_lock_end(void)
{
    if (s_tset_unlock_fn != NULL) {
        s_tset_unlock_fn();
    }
}

/* What a TSET found, told to the embedder AFTER the lock is released. A guest
 * waiting on a semaphore runs TSET / branch / TSET at emulated speed and burns a
 * whole host core; on real hardware that costs the other CPUs nothing, here it
 * can starve the host thread that holds the lock. The embedder uses this to
 * yield. key is the address of the TSET instruction: the same key failing over
 * and over is one wait loop. NULL when nobody wants to know. */
static void (*s_tset_result_fn)(uint32_t key, int taken) = NULL;

void nd500_set_tset_result_hook(void (*fn)(uint32_t key, int taken))
{
    s_tset_result_fn = fn;
}

/* The device external to the CPU that WEXT writes and REXT reads - the octobus,
 * through the ACCP. It belongs to the embedder, not to the CPU: one that has an
 * octobus installs both hooks. Each returns 0 when the word was transferred and
 * non-zero when it was not (WEXT: "unable to write data"; REXT: "nothing read"),
 * which the instruction reports in K. With no hook there is no device. */
static int (*s_ext_write_fn)(Nd500Cpu* cpu, uint32_t device, uint32_t value) = NULL;
static int (*s_ext_read_fn)(Nd500Cpu* cpu, uint32_t device, uint32_t* value) = NULL;

void nd500_set_ext_device_hooks(int (*write)(Nd500Cpu* cpu, uint32_t device, uint32_t value),
                                int (*read)(Nd500Cpu* cpu, uint32_t device, uint32_t* value))
{
    s_ext_write_fn = write;
    s_ext_read_fn = read;
}

int nd500_ext_device_write(Nd500Cpu* cpu, uint32_t device, uint32_t value)
{
    /* Device 0 is the octobus / ACCP of the ND-5000. That an ND-500 has nothing there is inferred
     * from the manual calling WEXT an '87 extension; it is not measured. */
    if (cpu->generation != ND500_GENERATION_ND5000) return 1;
    return (s_ext_write_fn != NULL) ? s_ext_write_fn(cpu, device, value) : 1;
}

int nd500_ext_device_read(Nd500Cpu* cpu, uint32_t device, uint32_t* value)
{
    return (s_ext_read_fn != NULL) ? s_ext_read_fn(cpu, device, value) : 1;
}

void nd500_tset_result(uint32_t key, int taken)
{
    if (s_tset_result_fn != NULL) {
        s_tset_result_fn(key, taken);
    }
}

/* Stop-diagnostics ring buffer: the last N instruction PCs, so any run-ending
 * path (trap, breakpoint, invalid opcode, decode failure) can print how
 * execution got there. Populated at the top of every nd500_cpu_step; dumped to
 * stderr when ND500X_STOPDBG is set. Cheap and off the hot path unless enabled. */
#define ND500_PC_RING_LEN ND500_LAST_ADDRESSES
/* One ring per host thread: with several CPUs on their own threads a shared
 * ring would interleave their PCs and be written without synchronization. */
static _Thread_local uint32_t g_pc_ring[ND500_PC_RING_LEN];
/* Domain/handler context of each recorded PC. Without it the ring cannot tell a
 * user-domain PC from a kernel one, and the two look identical in the dump -
 * which is exactly the ambiguity that stalled the ENTS/ISE hunt. */
static _Thread_local uint8_t  g_pc_ring_ced[ND500_PC_RING_LEN];
static _Thread_local uint8_t  g_pc_ring_cad[ND500_PC_RING_LEN];
static _Thread_local uint8_t  g_pc_ring_inh[ND500_PC_RING_LEN];
static _Thread_local uint32_t g_pc_ring_pos = 0;
uint32_t nd500_cpu_last_addresses(uint32_t* out, uint32_t max, uint64_t steps) {
    uint32_t n = max < ND500_PC_RING_LEN ? max : ND500_PC_RING_LEN;
    if (steps < n) n = (uint32_t)steps;
    for (uint32_t i = 0; i < n; i++)
        out[i] = g_pc_ring[(g_pc_ring_pos + ND500_PC_RING_LEN - n + i) % ND500_PC_RING_LEN];
    return n;
}

static void nd500_dump_stop_ring(const char* tag) {
    if (!nd500_settings()->stopdbg) return;
    fprintf(stderr, "[STOPDBG] %s - last %d instruction PCs (oldest -> newest):\n",
            tag, ND500_PC_RING_LEN);
    for (uint32_t k = 0; k < ND500_PC_RING_LEN; k++) {
        uint32_t i = (g_pc_ring_pos + k) % ND500_PC_RING_LEN;
        fprintf(stderr, "  %2u: 0x%08X  CED=%u CAD=%u inH=%u\n", k, g_pc_ring[i],
                g_pc_ring_ced[i], g_pc_ring_cad[i], g_pc_ring_inh[i]);
    }
}

/* Convert trap condition to StopReason enum */
static StopReason trap_to_stop_reason(uint64_t trap_condition) {
    if (trap_condition & TRAP_PGF)  return STOP_TRAP_PAGE_FAULT;
    if (trap_condition & TRAP_PV)   return STOP_TRAP_PROTECTION_VIOLATION;
    if (trap_condition & TRAP_IIC)  return STOP_TRAP_ILLEGAL_INSTRUCTION;
    if (trap_condition & TRAP_IOS)  return STOP_TRAP_ILLEGAL_OPERAND;
    if (trap_condition & TRAP_DZ)   return STOP_TRAP_DIVIDE_BY_ZERO;
    if (trap_condition & TRAP_FO)   return STOP_TRAP_FLOATING_OVERFLOW;
    if (trap_condition & TRAP_FU)   return STOP_TRAP_FLOATING_UNDERFLOW;
    if (trap_condition & TRAP_IVO)  return STOP_TRAP_INVALID_OPERATION;
    if (trap_condition & TRAP_STO)  return STOP_TRAP_STACK_OVERFLOW;
    if (trap_condition & TRAP_STU)  return STOP_TRAP_STACK_UNDERFLOW;
    if (trap_condition & TRAP_IOV)  return STOP_TRAP_INTEGER_OVERFLOW;
    /* DT and DE have no dedicated StopReason - they are reported through the
     * generic one, which still names the trap in the log line. Adding enum
     * values would ripple through every consumer of StopReason for no gain. */
    return STOP_TRAP_OTHER;
}

void nd500_cpu_init(Nd500Cpu* cpu, Nd500Machine* machine) {
    if (!cpu) return;
    memset(cpu, 0, sizeof(*cpu));
    cpu->machine = machine;
    cpu->generation = nd500_settings()->generation;
    cpu->same_trap.pc = cpu->same_trap.data = 0xFFFFFFFFu;
    if (machine) machine->cpu = cpu;

    /* Build the instruction metadata table NOW, on the thread that creates the
     * CPU. It is built lazily on first lookup, and with several CPUs starting on
     * their own host threads two of them could build it at once. */
    (void)nd500_instr_mnemonic(0);

    /* Initialize ND-100 I/O Processor Bridge */
    /* The ND-100 operand mapping defaults to the ND-500 3022 convention: an absolute
     * physical WORD address, 2 host bytes per unit, nothing subtracted. An embedding on
     * a different transport MUST call nd500_cpu_set_nd100_mapping; see the field comment
     * in cpu_protos.h for why the unconfigured state is tracked separately. */
    cpu->nd100_memory_offset = 0x40000;  /* Default: ND-100 memory at physical offset 0x40000 */
    cpu->nd100_bytes_per_unit = 2;       /* Default: the 3022 word-address convention */
    cpu->nd100_window_base = 0;          /* Default: subtract nothing */
    cpu->nd100_mapping_configured = 0;

    /* This CPU's own translation cache, and its slot in the shootdown registry.
     * Allocated rather than embedded because Nd500Tlb is about 48KB and tests
     * put Nd500Cpu on the stack. A failed allocation is not fatal: tlb stays
     * NULL and this CPU walks every access, which is exactly ND500X_NOTLB. */
    cpu->tlb = (Nd500Tlb*)calloc(1, sizeof(Nd500Tlb));
    if (cpu->tlb != NULL && !nd500_tlb_register(machine ? machine->share : NULL, cpu->tlb)) {
        free(cpu->tlb);
        cpu->tlb = NULL;
    }

    /* This CPU's MMU state. The struct itself is small and always present, so
     * every cpu->mmu-> access is safe; the PST and PCB tables inside it are
     * still allocated on first use. */
    cpu->mmu = nd500_mmu_state_create();

    /* MMU and domain tables are NOT pre-allocated.
     * User must configure MMU via init script commands before 'mmu enable'.
     * Tables are allocated on first use (lazy initialization). */
}

void nd500_cpu_set_mon_handler(Nd500Cpu* cpu, Nd500MonHandler handler, void* context) {
    if (!cpu) return;
    cpu->mon_handler = handler;
    cpu->mon_context = context;
}

/* Release what nd500_cpu_init() allocated. Detaching from the registry FIRST
 * matters: a CPU still listed there would be handed a shootdown through a freed
 * pointer the next time any other CPU edited a page table. */
void nd500_cpu_free(Nd500Cpu* cpu) {
    if (!cpu) return;
    if (cpu->tlb != NULL) {
        nd500_tlb_unregister(cpu->tlb);
        free(cpu->tlb);
        cpu->tlb = NULL;
    }
    nd500_mmu_state_free(cpu->mmu);
    cpu->mmu = NULL;
    /* nd500_machine_free frees the machine's CPU: not one that has been freed already, whose
     * storage may be gone. */
    if (cpu->machine && cpu->machine->cpu == cpu) cpu->machine->cpu = NULL;
}

void nd500_cpu_reset(Nd500Cpu* cpu) {
    if (!cpu) return;
    cpu->PC = 0;
    cpu->FLAGS = 0;
    memset(cpu->I, 0, sizeof(cpu->I));
    memset(cpu->A, 0, sizeof(cpu->A));
    memset(cpu->E, 0, sizeof(cpu->E));
    cpu->L = cpu->B = cpu->R = 0;
    cpu->TOS = cpu->LL = cpu->HL = cpu->THA = 0;
    cpu->OTE1 = cpu->OTE2 = cpu->CTE1 = cpu->CTE2 = 0;
    cpu->MTE1 = cpu->MTE2 = 0;
    /* TEMM (Trap Enable Modification Mask): a real domain loads TEMM from its
     * Domain Information Table (manual line 8133). At cold boot / in a bare
     * (root) context no mother has restricted us, so every OTE bit is
     * modifiable. Default to all-ones so SETE/CLTE/OTE:= work until a domain
     * installs a restrictive mask; a zero default would trap every OTE write. */
    cpu->TEMM1 = cpu->TEMM2 = 0xFFFFFFFFu;
    /* Initialize status registers - CPU boots in PRIVILEGED mode (PIA=1)
     * This allows the OS kernel to execute privileged instructions during boot
     * (DCTSB, PCTSB, INIT, etc.) before user mode is established.
     * User programs must explicitly set PIA=0 before returning to user space. */
    cpu->ST1 = (1u << ND500_ST_BIT_PIA);  /* Set PIA bit - privileged mode */
    cpu->ST2 = 0;
    cpu->trap_dispatch_pending = 0;       /* dispatch->ENTT interlock, see cpu_protos.h */
    /* The rest of the ENTT/RETT bookkeeping. in_trap_handler was left set by a
     * reset, so a RETT executed after a reset was accepted as a return from a
     * handler that no longer existed (corpus: rett_NoTrapContext_ISE run after a
     * TrapDelivery case). */
    cpu->in_trap_handler = false;
    cpu->trap_saved_PC = cpu->trap_resume_PC = cpu->trap_report_restart_PC = 0;
    cpu->trap_saved_OTE1 = cpu->trap_saved_OTE2 = 0;
    cpu->trap_saved_ST1 = cpu->trap_saved_ST2 = 0;
    cpu->trap_number = 0;
    cpu->trap_cross_domain = 0;
    cpu->trap_saved_CED = cpu->trap_saved_CAD = 0;
    cpu->trap_saved_fault_addr = cpu->trap_saved_info = 0;

    /* Initialize MMU registers */
    cpu->PSTP = cpu->DITBASE = cpu->CED = cpu->CAD = cpu->PS = 0;

    /* Clear CALL/ENT handshake state */
    cpu->pending_call_return_address = 0;
    cpu->pending_call_arg_count = 0;
    memset(cpu->pending_call_arg_addresses, 0, sizeof(cpu->pending_call_arg_addresses));
    /* ...and the trap-nesting save stack for it (cpu_protos.h trap_seq). */
    cpu->trap_seq_head = 0;
    cpu->trap_seq_count = 0;
    memset(cpu->trap_seq, 0, sizeof(cpu->trap_seq));

    /* Clear variable operand buffer */
    cpu->extra_operand_count = 0;
    memset(cpu->extra_operands, 0, sizeof(cpu->extra_operands));

    /* Cycle counter and the SOLO-region start marker.
     *
     * These were the only pieces of CPU state a reset left running, and the
     * pair is dangerous together: check_solo_timeout() raises DT when
     * (instruction_count - solo_start_icount) exceeds SOLO_MAX_CYCLES, so a
     * stale non-zero count against a zero marker looks like a SOLO region that
     * has already overrun - even though no SOLO was ever executed.
     *
     * It bit the conformance harness, which resets the CPU between
     * tests but shares one process. Noop_Default loads ST1 = 0x12345678, and
     * that word happens to set PSD (bit 4) with PIA clear - an UNPRIVILEGED
     * SOLO region. On its own the test passed; after 257 earlier tests had
     * run, instruction_count was past 256 and the very first step raised DT.
     * DT has no entry in nd500_trap_set_state's name table, so it surfaced as
     * the useless "Trap: Unknown ()". The 256-cycle limit is exactly why the
     * failure appeared at 257 preceding tests and not at 256.
     *
     * Zeroing both is also just what a reset should do: a real CPU coming out
     * of reset is not mid-SOLO with a cycle count carried over. */
    cpu->instruction_count = 0;
    cpu->solo_start_icount = 0;

    /* Clear any pending traps */
    nd500_trap_clear();
}



/* STOP THE MACHINE ON A TRAP THAT DID NOT VECTOR.
 *
 * Every trap site in nd500_mmu.c raises the trap and then returns the
 * UNTRANSLATED virtual address, with the comment "trap will stop execution".
 * That contract makes the caller responsible: nothing may use the returned
 * address, because it is not a physical address at all. This is the one place
 * that turns a pending trap into a machine stop, so the two callers - the top
 * of nd500_cpu_step() and the instruction fetch inside it - cannot drift apart
 * on the stop reason or on the registers they record.
 */
static void nd500_stop_on_pending_trap(Nd500Cpu* cpu)
{
    const Nd500TrapState* trap = nd500_trap_get_state();
    cpu->machine->run_flag = 0;
    cpu->machine->stop_addr = trap ? trap->trap_pc : cpu->PC;
    cpu->machine->stop_data = trap ? trap->trap_data_addr : 0;
    cpu->machine->stop_reason = trap ? trap_to_stop_reason(trap->trap_condition) : STOP_TRAP_OTHER;
    /* P1 = the TRAPPING P: the instruction that actually failed. PC/stop_addr is
     * the RESTART P and normally runs AHEAD of it, so this line printed alone
     * sends a reader to the wrong instruction. ND-05.017.01 ch.6 STEP 2 has the
     * engineer read BOTH registers for exactly that reason. Disassemble P1. */
    /* NOT AT ALL WHEN EMBEDDED. Inside another machine neither stdout nor stderr
     * is ours: in nd100x's interactive mode BOTH are the guest's terminal, so
     * moving this line to stderr still put it in the middle of the SINTRAN
     * session (measured 05-OCT-2026: seven of these around NC's banner). On that
     * lane this function runs for every fetch-side demand page fault, which is
     * normal operation, and the embedding logs each one itself with the address,
     * the segment and the access class ("parked on trap ..."), so nothing is
     * lost. A free-running nd500x prints to stdout exactly as before. */
    if (!nd500_embedded)
    {
        printf("[STOP] %s at PC=0x%08X data=0x%08X P1=0x%08X <- failing instruction\n",
               nd500_stop_reason_str(cpu->machine->stop_reason),
               cpu->machine->stop_addr, cpu->machine->stop_data, cpu->P1);
    }
    nd500_dump_stop_ring("trap");
    nd500_trap_clear();
}

static void take_pending_before_trap(Nd500Cpu* cpu);
static void end_of_instruction(Nd500Cpu* cpu, uint32_t trapping_p, uint32_t instruction_p, bool entered);

bool nd500_cpu_step(Nd500Cpu* cpu) {
    if (!cpu || !cpu->machine) return false;
    trap_check_bound(cpu);

    /* Cross-CPU TLB shootdown, tested ONCE PER INSTRUCTION - never per memory
     * access. Another CPU wrote to a page some walk read a page table from and
     * set this flag; drop the cache before the instruction can use it. See
     * nd500_tlb.h for why once-per-instruction is safe (it is already stricter
     * than the real machine, where the guest issues DCTSB / PCTSB itself). */
    (void)nd500_tlb_take_pending(cpu->tlb);

    /* Name the instruction about to be fetched BEFORE anything can fault -
     * including the invalid-00 heuristic's own translate below. A page fault
     * raised while fetching an instruction must restart at ITS START, and for
     * an instruction straddling a page boundary the fault address is the NEXT
     * page, not the instruction. Setting this later left it naming the
     * PREVIOUS instruction during those faults. */
    cpu->cur_instr_pc = cpu->PC;

    /* Clear the previous instruction's abort flag at the TOP of the step -
     * BEFORE fetch/decode. The guarded mmu_read/write helpers refuse access
     * while instr_aborted is set; clearing it only just before execute (as
     * before) made the fetch of the instruction FOLLOWING an aborted one read
     * all-zero bytes -> bogus illegal-instruction stop. */
    cpu->instr_aborted = 0;

    /* Post-trap step trace (ND500X_PTDBG=<hexPC>): once a trap is raised at
     * that PC, log PC/CED/B for the following instructions - shows exactly
     * where the kernel handler goes and where it resumes. */
    {
        extern _Atomic unsigned long g_ptdbg_count;
        if (g_ptdbg_count) {
            g_ptdbg_count--;
            fprintf(stderr, "[PTDBG] PC=0x%08X CED=%u CAD=%u B=0x%08X inTrap=%d\n",
                    cpu->PC, cpu->CED, cpu->CAD, cpu->B, cpu->in_trap_handler);
        }
    }

    /* Record this PC in the stop-diagnostics ring before any stop check below. */
    g_pc_ring[g_pc_ring_pos] = cpu->PC;
    g_pc_ring_ced[g_pc_ring_pos] = (uint8_t)cpu->CED;
    g_pc_ring_cad[g_pc_ring_pos] = (uint8_t)cpu->CAD;
    g_pc_ring_inh[g_pc_ring_pos] = (uint8_t)(cpu->in_trap_handler ? 1 : 0);
    g_pc_ring_pos = (g_pc_ring_pos + 1u) % ND500_PC_RING_LEN;


    /* SLPDBG: env-gated probe at the panic("sleep") call site in _sleep
     * (kern_synch.c:121). PC 0x11F75 is the `call _panic` for "sleep"; at that
     * point u.u_procp and its fields still hold the values that failed the guard
     * `chan==0 || rp->p_stat!=SRUN || rp->p_rlink`. Dump the real bytes so we can
     * tell WHICH of the three conditions fired, without guessing frame layout. */
    {
        static _Atomic int slpdbg_once = -1;
        int slpdbg = slpdbg_once;
        if (slpdbg < 0) slpdbg_once = slpdbg = nd500_settings()->slpdbg;
        if (slpdbg && cpu->PC == 0x00011F75u) {
            uint32_t pu = nd500_mmu_peek(cpu, 0xE8000008u); /* &u.u_procp (seg 29) */
            uint32_t procp = (pu != 0xFFFFFFFFu) ? nd500_bus_read32(cpu->machine, pu) : 0xDEADBEEF;
            fprintf(stderr, "[SLPDBG] panic(sleep) site: B=0x%08X L=0x%08X R=0x%08X u.u_procp=0x%08X\n",
                    cpu->B, cpu->L, cpu->R, procp);
            /* chan candidate at B+20 (b.20 tested in guard); read via data MMU. */
            uint32_t pch = nd500_mmu_peek(cpu, cpu->B + 20u);
            uint32_t chan = (pch != 0xFFFFFFFFu) ? nd500_bus_read32(cpu->machine, pch) : 0xDEADBEEF;
            fprintf(stderr, "[SLPDBG]   chan(b.20)=0x%08X\n", chan);
            if (procp != 0 && procp != 0xDEADBEEF) {
                uint32_t pp = nd500_mmu_peek(cpu, procp);          /* p_link @0 */
                uint32_t prl = nd500_mmu_peek(cpu, procp + 4u);    /* p_rlink @4 */
                uint32_t pst = nd500_mmu_peek(cpu, procp + 31u);   /* p_stat  @31 */
                uint32_t v_link  = (pp  != 0xFFFFFFFFu) ? nd500_bus_read32(cpu->machine, pp) : 0xDEADBEEF;
                uint32_t v_rlink = (prl != 0xFFFFFFFFu) ? nd500_bus_read32(cpu->machine, prl) : 0xDEADBEEF;
                uint8_t  v_stat  = (pst != 0xFFFFFFFFu) ? nd500_bus_read8(cpu->machine, pst) : 0xFF;
                fprintf(stderr, "[SLPDBG]   proc: p_link=0x%08X p_rlink=0x%08X p_stat=%u (SRUN=3)\n",
                        v_link, v_rlink, v_stat);
            }
        }
    }

    /* PAGEINDBG: dump pagein(space,vaddr,...) args at _pagein entry (0x2FD24).
     * The kernel reads the faulting address from cx_vaddr (ENTT-built trap frame);
     * memory's ENTT fault-address fix must deliver the REAL vaddr (0x08000014 /
     * 0xF0000000), not the bogus 0x32 (=arg-count N). Args are on the stack at B+. */
    {
        static _Atomic int pidbg_once = -1;
        int pidbg = pidbg_once;
        if (pidbg < 0) pidbg_once = pidbg = nd500_settings()->pageindbg;
        if (pidbg && cpu->PC == 0x0002FD24u) {
            for (uint32_t off = 0x14; off <= 0x28; off += 4) {
                uint32_t pa = nd500_mmu_peek(cpu, cpu->B + off);
                uint32_t v = (pa != 0xFFFFFFFFu) ? nd500_bus_read32(cpu->machine, pa) : 0xDEADBEEF;
                fprintf(stderr, "[PAGEINDBG] B+0x%02X = 0x%08X  (B=0x%08X CED=%u CAD=%u)\n", off, v, cpu->B, cpu->CED, cpu->CAD);
            }
        }
    }

    /* Check for pending traps before executing instruction */
    if (nd500_trap_occurred()) {
        nd500_stop_on_pending_trap(cpu);
        return false;
    }

    /* Check breakpoints before executing instruction.
     * A resume (step/continue) from a PC that has a breakpoint must
     * execute that instruction instead of immediately re-breaking. */
    int bp_skip = 0;
    if (cpu->machine->bp_resume_skip) {
        bp_skip = (cpu->machine->bp_resume_pc == cpu->PC);
        cpu->machine->bp_resume_skip = 0;
    }
    if (!bp_skip && cpu->machine->bp_mgr &&
        bp_should_break_at(cpu->machine->bp_mgr, cpu->PC, cpu)) {
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_BREAKPOINT;
        cpu->machine->stop_addr = cpu->PC;
        fprintf(stderr, "[STOP] Breakpoint at PC=0x%08X\n", cpu->PC);
        return false;
    }

    /* A debugger's step over a source line ends here (Nd500Machine.step_hook) */
    if (cpu->machine->step_hook && cpu->machine->step_hook(cpu->machine, cpu->PC)) {
        cpu->machine->step_hook = NULL;
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_STEP;
        cpu->machine->stop_addr = cpu->PC;
        return false;
    }

    /* A trap of the group that is handled before the instruction, already on in the status:
     * taken here, so that both addresses name an instruction that has not run. */
    if ((cpu->ST1 & (uint32_t)(TRAP_DE | TRAP_BEFORE_IGNORABLE)) != 0u) {
        uint32_t p = cpu->PC;
        /* An embedding may leave the run flag at 0 for good, so only a stop made here counts. */
        const bool was_running = cpu->machine->run_flag != 0;
        take_pending_before_trap(cpu);
        if (nd500_trap_occurred()) {
            nd500_stop_on_pending_trap(cpu);
            return false;
        }
        if (was_running && cpu->machine->run_flag == 0) return false;
        if (cpu->PC != p) return true;       /* the handler starts with the next step */
    }

    /* Trap on invalid instruction 0x00 (uninitialized memory) */
    if (nd500_dbg_get_trap_invalid()) {
        /* Use MMU-aware read for instruction fetch */
        uint8_t opcode_byte;
        uint32_t paddr = cpu->PC;
        uint32_t fetch_pc = cpu->PC;
        if (cpu->machine->mmu_enabled) {
            /* Translate virtual -> physical address */
            paddr = nd500_mmu_translate(cpu, cpu->PC, 0, 1); /* is_write=0, is_instruction=1 */
            /* THE FAULT THAT DOES NOT VECTOR STILL FAULTED.
             *
             * A translate that fails returns the virtual address, so `paddr` is not
             * a physical address and must not be read. Testing whether the trap
             * VECTORED - whether PC moved - only catches the faults that had a trap
             * handler to go to. An ND-5000 process started over the mailbox has
             * THA = 0, so trap delivery is off by design: its page faults are meant
             * to be reported to SINTRAN on the process's own message, not vectored
             * inside the ND-500.
             *
             * MEASURED on the octobus: PLACE-DOMAIN CPU-STAT mapped segment 1 to
             * psn 14, PST entry 14 was zero, the MMU raised the page fault twice,
             * PC never moved, this guard missed it, and the fetch read byte 0x00
             * from the UNTRANSLATED 0x08000004 - reported as "Invalid instruction
             * 0x00 (uninitialized memory)". The page fault was never reported to
             * SINTRAN, which polled until it timed out, and CPU-STAT printed
             * nothing at all.
             *
             * Ask the trap state, which is what the MMU's contract actually sets. */
            if (nd500_trap_occurred()) {
                nd500_stop_on_pending_trap(cpu);
                return false;
            }
            if (cpu->PC != fetch_pc) {
                /* The translate FAULTED and the trap already vectored
                 * (PC now points at the handler; on a demand fetch fault
                 * this is the normal pagein path). The byte we would
                 * read is meaningless - skip the invalid-00 heuristic
                 * and let the next step fetch the handler. */
                goto invalid00_done;
            }
            opcode_byte = nd500_bus_read8(cpu->machine, paddr);
            if (nd500_settings()->icodedbg && cpu->CED != 0) {
                uint32_t cap_addr = cpu->DITBASE + (uint32_t)cpu->CED * 256u + 0u
                                  + ((uint32_t)((cpu->PC >> SGSHIFT) & 0x1F)) * 2u;
                uint16_t gcap = (uint16_t)(((uint32_t)nd500_bus_read8(cpu->machine, cap_addr) << 8)
                                         |  (uint32_t)nd500_bus_read8(cpu->machine, cap_addr + 1));
                printf("[ICODEDBG] fetch PC=0x%08X CED=%u seg=%u paddr=0x%08X byte=0x%02X guest_pcap=0x%04X\n",
                       cpu->PC, cpu->CED, (cpu->PC >> SGSHIFT) & 0x1F, paddr, opcode_byte, gcap);
            }
        } else {
            opcode_byte = nd500_bus_read8(cpu->machine, cpu->PC);
        }
        if (opcode_byte == 0x00) {
            /* ND500X_NO_INVALID00=1: report but keep running. The heuristic
             * assumes a zero opcode means uninitialized memory, but a
             * demand-paged text page can legitimately read as zero for a
             * moment while its disk read is in flight - halting there hides
             * whether the page arrives. */
            static _Atomic int nz = -1;
            if (nz < 0) nz = nd500_settings()->no_invalid00;
            if (nz) {
                static unsigned zc = 0;
                if (zc++ < 40)
                    fprintf(stderr, "[ZEROFETCH] PC=0x%08X CED=%u paddr=0x%08X (continuing)\n",
                            cpu->PC, cpu->CED, paddr);
                goto invalid00_done;
            }
            /* WITH AN ND-100 BESIDE THE CPU THIS IS TRAP 41B, NOT A PRIVATE STOP
             * - sink-attached lane only.
             *
             * The stop below raises no trap, so the sink is never called, the
             * embedding has no trap number to report, and SINTRAN polls a
             * process that will never answer. The reference has no opcode-zero
             * heuristic at all: opcode 0x0000 is not in its instruction set
             * (Instructionset.Init.cs registers nothing below 0x0002), so a
             * zero byte is its ordinary unknown-opcode path -
             * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.Execute.cs:796-806:
             *     regs.PC += fi.TotalLength;
             *     ...
             *     TrapIllegalInstruction(instructionAddress, reason);
             * and TrapIllegalInstruction is RaiseTrap(IIC, pc, 0)
             * (CpuND500.Trap.cs:1986-1989). IIC is bit 33 = 41B.
             *
             * Mirrored in that order: P moves past the one opcode byte, then
             * IIC is raised naming the instruction's own address, data 0.
             * raise_trap then does what it does for any non-ignorable trap on
             * this lane - a locally enabled handler, or the sink and a stop.
             * A pending trap state after it means "stop and report"; none
             * means a local handler was entered and the next step fetches it.
             *
             * A free-running nd500x (cpu->trap_sink == NULL) does the same when the
             * program has enabled the trap and has a handler table. Otherwise it keeps
             * the STOP_INVALID_INSTRUCTION_00 stop below. */
            if (cpu->trap_sink != NULL ||
                (cpu->THA != 0u && nd500_trap_is_enabled(cpu, TRAP_IIC))) {
                cpu->PC = fetch_pc + 1u;
                trap_illegal_instruction(cpu, fetch_pc, 0u);
                if (nd500_trap_occurred()) {
                    nd500_stop_on_pending_trap(cpu);
                    return false;
                }
                return true;
            }
            cpu->machine->run_flag = 0;
            cpu->machine->stop_reason = STOP_INVALID_INSTRUCTION_00;
            cpu->machine->stop_addr = cpu->PC;
            {
                uint32_t pa = cpu->machine->mmu_enabled ? nd500_mmu_translate(cpu, cpu->PC, 0, 1) : cpu->PC;
                printf("[STOP] Invalid instruction 0x00 at PC=0x%08X (uninitialized memory) CED=%u CAD=%u B=0x%08X paddr=0x%08X "
                       "fetch_paddr=0x%08X byte_at_repaddr=0x%02X in_trap=%d\n",
                       cpu->PC, cpu->CED, cpu->CAD, cpu->B, pa,
                       paddr, nd500_bus_read8(cpu->machine, pa),
                       (int)cpu->in_trap_handler);
            }
            nd500_dump_stop_ring("invalid-00");
            return false;
        }
invalid00_done: ;
    }

    /* ND-100 front-end interrupt tick: at the kernel base level, deliver a
     * pending disk/dctl completion or a periodic clock tick (vectoring PC to
     * _intvec). The kernel's diintr()->iodone() wakes biowait() sleepers and
     * hardclock() drives the scheduler. Has its own fast path (no-op most
     * instructions). */
    {
        nd500_fecall_tick(cpu);
    }
    if (nd500_settings()->piadbg) {
        static _Atomic int prev_pia = -1;
        static uint32_t prev_pc = 0;
        int pia = (cpu->ST1 >> 1) & 1;   /* PIA = ST1 bit 1 */
        if (prev_pia == 1 && pia == 0)
            fprintf(stderr, "[PIADBG] PIA 1->0 cleared BY instruction @PC=0x%08X (now PC=0x%08X ST1=0x%08X CED=%u CAD=%u)\n",
                    prev_pc, cpu->PC, cpu->ST1, cpu->CED, cpu->CAD);
        prev_pia = pia; prev_pc = cpu->PC;
    }
    if (nd500_settings()->pcsample) {
        static uint64_t pcn = 0;
        if ((pcn++ % 500000) == 0) {
            uint32_t iplp = nd500_bus_read32(cpu->machine, 0x1cb20u); /* *_iplp = iplrec ptr */
            uint32_t ipw  = nd500_bus_read32(cpu->machine, iplp + 4u); /* ip_current(short@4)|ip_mask(short@6) */
            uint32_t ipnx = nd500_bus_read32(cpu->machine, iplp + 0u); /* ip_next */
            uint32_t lock = nd500_bus_read32(cpu->machine, iplp + 8u); /* ip_lock */
            fprintf(stderr, "[PCSAMPLE] PC=0x%08X CED=0x%X iplrec=0x%08X ip_curr=0x%04X ip_mask=0x%04X ip_next=0x%08X lock=0x%08X fe_pend=%d gen=%d (n=%llu)\n",
                cpu->PC, cpu->CED, iplp, (ipw >> 16) & 0xFFFF, ipw & 0xFFFF, ipnx, lock,
                (int)cpu->fe_int_count,
                (int)(cpu->fe_int_count ? cpu->fe_int_q[cpu->fe_int_head].gen : 0),
                (unsigned long long)pcn);
        }
    }

    /* A clean shutdown requested earlier fires HERE - before the PC is latched,
     * so that when it redirects us to _boot this very step decodes and executes
     * _boot with the CALL/ENTS interlock it just set up.
     *
     * Doing this AFTER the decode does not work: the instruction at the safe
     * point still executes, and at the syscall dispatcher that instruction is
     * an ENTS, which clears the interlock again ("[TRAP] ENTS: Must be preceded
     * by CALL/CALLG", then a kernel stack underflow panic). */
    if (nd500_ndix_halt_pending())
        nd500_ndix_halt_check(cpu, cpu->PC);

    /* Decode, execute, then advance PC by decoded length */
    Nd500FetchedInstruction fi;
    uint32_t old_pc = cpu->PC;

    /* A CALL and its entry instruction are one instruction for the traps. */
    const bool waits_for_entry = cpu->pending_call_return_address != 0u;
    const uint32_t trapping_p = nd500_inside_call(cpu) ? cpu->call_pc : old_pc;
    if (!waits_for_entry) {
        cpu->jumped = 0;
        cpu->fetched_in_area = 0;
        cpu->data_requested = 0;
    }
    cpu->data_checks_on = 1;

    if (nd500_decode_at(cpu->machine, old_pc, &fi) != 0) {
        cpu->data_checks_on = 0;
        /* Instruction decode failed. This was previously a SILENT run-ending
         * path (return false with no message) - the reason `run` appeared to
         * "just stop" with no [STOP] line. Report it loudly, and on ND500X_STOPDBG
         * dump the last PCs that led here so the real stopping point is visible
         * (works around the debug prompt's buffered/reset register view). */
        /* WITH AN ND-100 BESIDE THE CPU THIS IS TRAP 41B - sink-attached lane
         * only. The stop below raises no trap and so never reaches the sink.
         * The reference raises Illegal Instruction Code for a failed fetch,
         * naming the instruction's own address and WITHOUT moving P -
         * $RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.Execute.cs:669-676:
         *     TrapIllegalInstruction(instructionPC, reason); return;
         * Same handling of the result as the opcode-zero site above.
         *
         * NOTE: nd500_decode_at returns non-zero only for a NULL machine or
         * output pointer (cpu_instr.c), neither of which can happen here, so
         * this branch has no caller today - exactly like the reference's
         * `fi == null` test: CpuND500.Fetch.cs has no `return null`. It is
         * ported so the two stay the same shape if a decode failure is ever
         * introduced.
         *
         * A free-running nd500x (cpu->trap_sink == NULL) keeps the stop below
         * unchanged. */
        if (cpu->trap_sink != NULL) {
            trap_illegal_instruction(cpu, old_pc, 0u);
            if (nd500_trap_occurred()) {
                nd500_stop_on_pending_trap(cpu);
                return false;
            }
            return true;
        }
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_TRAP_OTHER;
        cpu->machine->stop_addr = old_pc;
        cpu->machine->stop_data = 0;
        printf("[STOP] decode failed at PC=0x%08X (bad opcode or unmapped instruction fetch)\n", old_pc);
        nd500_dump_stop_ring("decode-failed");
        return false;
    }
    if (cpu->LL != cpu->HL) {
        /* The ND-500 compares the address the instruction starts at and nothing else: "It is
         * the starting address of the access that is checked against LL and HL" (ND-05.009.4,
         * 6.5.3); DESMODUR, part ERBE-ENTT at 41D9H, fails when later bytes count. The ND-5000
         * looks at every byte here; what the real one does has not been read. */
        const uint32_t compared = cpu->generation == ND500_GENERATION_ND500 ? 1u : fi.total_len;
        for (uint32_t i = 0; i < compared; i++) {
            if (nd500_in_guarded_area(cpu, old_pc + i)) cpu->fetched_in_area = 1;
        }
    }
    if (nd500_settings()->d1dbg && cpu->CED == 1 && old_pc <= 0x40) {
        static uint64_t d1n = 0;
        if (d1n++ < 8) {
            uint32_t pa = nd500_mmu_translate(cpu, old_pc, 0, 1);
            uint8_t b[8]; for (int i=0;i<8;i++) b[i]=nd500_bus_read8(cpu->machine, pa+i);
            fprintf(stderr, "[D1DBG] CED=1 PC=0x%08X pa=0x%08X op=0x%04X '%s' bytes=%02x %02x %02x %02x %02x %02x %02x %02x len=%u nops=%u B=0x%08X L=0x%08X R=0x%08X\n",
                    old_pc, pa, fi.opcode, fi.mnemonic ? fi.mnemonic : "?",
                    b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],
                    fi.total_len, fi.operand_count, cpu->B, cpu->L, cpu->R);
        }
    }

    /* Trace instruction execution if enabled - save state before execution */
    static uint32_t saved_regs[10];
    int do_trace = nd500_dbg_get_trace_mode();
    if (do_trace) {
        saved_regs[0] = cpu->PC;
        saved_regs[1] = cpu->I[0]; saved_regs[2] = cpu->I[1];
        saved_regs[3] = cpu->I[2]; saved_regs[4] = cpu->I[3];
        saved_regs[5] = cpu->L;    saved_regs[6] = cpu->B;
        saved_regs[7] = cpu->R;    saved_regs[8] = cpu->ST1;
        saved_regs[9] = cpu->TOS;
        /* Format instruction with operands and output trace */
        char instr_str[256];
        nd500_format_instruction(instr_str, sizeof(instr_str) - 128, &fi);

        /* Build effective address comment for indirect/memory operands */
        size_t pos = strlen(instr_str);
        int has_values = 0;

        /* For CALL/CALLG: show extra operand effective addresses */
        /* Extra operands are the CALL arguments which use indirect addressing */
        /* Note: Use remaining space calculation with overflow protection */
        #define SAFE_SNPRINTF(fmt, ...) do { \
            if (pos < sizeof(instr_str) - 1) { \
                int written = snprintf(instr_str + pos, sizeof(instr_str) - pos, fmt, ##__VA_ARGS__); \
                if (written > 0) pos += (size_t)written; \
                if (pos >= sizeof(instr_str)) pos = sizeof(instr_str) - 1; \
            } \
        } while(0)

        if (cpu->extra_operand_count > 0) {
            for (uint16_t i = 0; i < cpu->extra_operand_count && i < 16; i++) {
                Nd500AddrMode mode = cpu->extra_operands[i].mode;
                /* Include all memory-referencing operands */
                if (mode != ND500_ADDR_CONSTANT && mode != ND500_ADDR_CONSTANT_SHORT &&
                    mode != ND500_ADDR_REGISTER && mode != ND500_ADDR_UNKNOWN) {
                    if (!has_values) {
                        SAFE_SNPRINTF(" ; ");
                        has_values = 1;
                    } else {
                        SAFE_SNPRINTF(",");
                    }
                    SAFE_SNPRINTF("0x%X", cpu->extra_operands[i].effective_address);
                }
            }
        } else {
            /* For non-CALL instructions: check regular operands for indirect addressing */
            for (int i = 0; i < fi.operand_count && i < 8; i++) {
                Nd500AddrMode mode = fi.operands[i].mode;
                if (mode == ND500_ADDR_LOCAL_IND || mode == ND500_ADDR_LOCAL_IND_PI) {
                    if (!has_values) {
                        SAFE_SNPRINTF(" ; ");
                        has_values = 1;
                    } else {
                        SAFE_SNPRINTF(",");
                    }
                    SAFE_SNPRINTF("0x%X", fi.operands[i].effective_address);
                }
            }
        }
        #undef SAFE_SNPRINTF

        int instr_len = fi.total_len ? fi.total_len : fi.opcode_len;
        nd500_dbg_trace_before(old_pc, instr_str, fi.bytes, instr_len, saved_regs);
    }

    /* Profile instruction execution if enabled */
    if (nd500_dbg_get_profiling()) {
        nd500_dbg_profile_instruction(fi.mnemonic);
    }

    /* Bounded trap-handler control-flow trace (env ND500X_HDLRTRACE): prints the
     * PC sequence executed while inside a trap handler, to see where the NDIX
     * kernel PGF stub branches (the PC=0x93 mid-instruction blocker). */
    if (nd500_settings()->hdlrtrace && cpu->in_trap_handler) {
        /* Log only taken control transfers: whenever this PC is not the sequential
         * successor of the previous instruction, print from->to with the SOURCE
         * instruction bytes. Directly exposes the branch that reaches PC=0x04. */
        static uint32_t exp_next = 0xFFFFFFFFu, prev_pc = 0, prev_len = 0;
        if (old_pc != exp_next && exp_next != 0xFFFFFFFFu) {
            uint32_t ppa = nd500_mmu_translate(cpu, prev_pc, 0, 1);
            printf("[HBR] 0x%08X (len %u, bytes %02X %02X %02X %02X %02X %02X) --> 0x%08X  PiA=%u ST1=0x%08X B=0x%08X L=0x%08X\n",
                   prev_pc, prev_len,
                   nd500_bus_read8(cpu->machine, ppa), nd500_bus_read8(cpu->machine, ppa+1),
                   nd500_bus_read8(cpu->machine, ppa+2), nd500_bus_read8(cpu->machine, ppa+3),
                   nd500_bus_read8(cpu->machine, ppa+4), nd500_bus_read8(cpu->machine, ppa+5),
                   old_pc, (unsigned)((cpu->ST1 >> ND500_ST_BIT_PIA) & 1u), cpu->ST1, cpu->B, cpu->L);
        }
        if (old_pc == 0x165u) {
            uint32_t base = cpu->I[2];  /* W3 = I3 = lregbl base operand */
            printf("[LREGBL] base(I3)=0x%08X  THA+256=0x%08X\n", base, cpu->THA + 256u);
            for (int rn = 0; rn <= 6; rn++) {
                uint32_t va = base + (uint32_t)rn * 4u;
                printf("[LREGBL]   [base+%d]=0x%08X\n", rn * 4,
                       nd500_read_memory_32(cpu, va));
            }
        }
        prev_pc = old_pc;
        prev_len = (fi.total_len ? fi.total_len : fi.opcode_len);
        exp_next = old_pc + prev_len;
    }

    /* Record the faulting-instruction PC for restartable traps (PGF): the
     * PC advance below moves cpu->PC past this instruction before execute,
     * but a page fault must restart THIS instruction (see raise_trap). */
    cpu->cur_instr_pc = old_pc;
    /* (instr_aborted is cleared at the top of the step, before fetch/decode) */

    /* A fault raised during FETCH/DECODE has already vectored cpu->PC at the
     * trap handler. Advancing the PC below (and executing the half-decoded
     * instruction) would DESTROY that vector. This bites whenever an
     * instruction straddles a page boundary and only its tail bytes are
     * missing: the decode completes from garbage, PC becomes old_pc+len, the
     * handler never runs, and the program silently continues in the middle of
     * a page it does not have - the ls -l failure (instruction at 0x0FFC
     * spanning into the unmapped page at 0x1000 resumed at 0x1003, in kernel
     * text, with the user's B). Faults at the FIRST byte were unaffected,
     * which is why most demand paging worked. */
    if (cpu->instr_aborted) {
        return true;
    }

    /* Advance PC BEFORE execution (like C# implementation)
     * Branch/jump instructions will overwrite PC as needed */
    cpu->PC = old_pc + (fi.total_len ? fi.total_len : fi.opcode_len);

    /* Boot-flow trace (env ND500X_BOOTDBG): log kernel (CED==0) entry to key
     * scheduling / mount / I/O functions to map where the boot stalls and what
     * proc[0] sleeps on. sleep()'s wchan is arg1 (register I1 at entry). */
    if (nd500_settings()->bootdbg && cpu->CED == 0) {
        const char* nm =
            old_pc == 0x2319du ? "mountfs" :
            old_pc == 0x0f578u ? "newproc" :
            old_pc == 0x11f38u ? "sleep"   :
            old_pc == 0x37d1fu ? "swtch"   :
            old_pc == 0x32ac4u ? "sched"   :
            old_pc == 0x20712u ? "bread"   :
            old_pc == 0x212c7u ? "biowait" :
            old_pc == 0x1213bu ? "wakeup"  :
            old_pc == 0x1228fu ? "setrun"  :
            old_pc == 0x3ee79u ? "xgintr"  :
            old_pc == 0x35a3bu ? "swapconf": NULL;
        if (nm) {
            static uint32_t last = 0; static int rep = 0;
            static int dumped = 0;
            if (!dumped && old_pc == 0x11f38u) {   /* first sleep: dump drvtab */
                dumped = 1;
                for (int g = 0; g < 8; g++) {
                    uint32_t intr = nd500_read_memory_32(cpu, 0x1c034u + (uint32_t)g*16u + 4u);
                    fprintf(stderr, "[BOOTDBG] drvtab[%d].fr_intr=0x%08X (gen %d)\n", g, intr, g+1);
                }
            }
            if (old_pc == last) { rep++; }
            else {
                if (rep > 0) fprintf(stderr, "[BOOTDBG]   (x%d)\n", rep+1);
                rep = 0; last = old_pc;
                uint32_t a0 = cpu->pending_call_arg_count > 0 ? cpu->pending_call_arg_addresses[0] : 0;
                uint32_t chan = a0 ? nd500_read_memory_32(cpu, a0) : 0;
                fprintf(stderr, "[BOOTDBG] %-8s L=0x%08X argc=%u arg0@0x%08X=0x%08X\n",
                        nm, cpu->L, cpu->pending_call_arg_count, a0, chan);
            }
        }
    }

    /* One-shot frame-chain dump at the swtch() idle loop (env ND500X_SWTCHDBG):
     * walk B -> PREVB(@0)/RETA(@4) to reveal who called swtch() and thus what
     * proc[0] is waiting on when the scheduler goes idle with no runnable proc. */
    if (nd500_settings()->swtchdbg && cpu->CED == 0 && old_pc == 0x844u) {
        static int done = 0;
        if (!done) {
            done = 1;
            uint32_t b = cpu->B;
            fprintf(stderr, "[SWTCHDBG] swtch idle. frame chain (B=0x%08X):\n", b);
            for (int lvl = 0; lvl < 12 && b >= 0xE8000000u && b < 0xE8100000u; lvl++) {
                uint32_t prevb = nd500_read_memory_32(cpu, b + 0);
                uint32_t reta  = nd500_read_memory_32(cpu, b + 4);
                fprintf(stderr, "[SWTCHDBG]   L%d B=0x%08X RETA=0x%08X\n", lvl, b, reta);
                if (prevb == b || prevb == 0) break;
                b = prevb;
            }
        }
    }

    /* init-domain instruction trace (env ND500X_INITDBG): logs init (CED==1)
     * execution of its low pcode + the current value of its syscall-code slot
     * b.0x14, to see whether the page-faulting instruction (PC=4, sets code
     * 0x3B) re-executes after the pagein or is skipped by the restart P. */
    if (cpu->CED == 1 && old_pc < 0x40 && nd500_settings()->initdbg) {
        printf("[INITDBG] CED=1 old_pc=0x%08X newPC=0x%08X B=0x%08X\n",
               old_pc, cpu->PC, cpu->B);
    }

    /* ioctl-path trace (env ND500X_IOCDBG): which kernel routines a user ioctl
     * actually reaches. Addresses from the parsed vmunix symbol table (only
     * locore + properly relocated symbols; verified against _splx@0x83A). */
    {
        static _Atomic int iod = -1;
        if (iod < 0) iod = nd500_settings()->iocdbg;
        if (iod && cpu->CED == 0) {
            const char* n =
                old_pc == 0x173B4u ? "ioctl(syscall)" :
                old_pc == 0x18C0Au ? "ino_ioctl"      :
                old_pc == 0x3DDA6u ? "mxioctl"        :
                old_pc == 0x1A336u ? "ttioctl"        :
                old_pc == 0x19C55u ? "soo_ioctl"      :
                old_pc == 0x00F75u ? "ifioctl"        :
                old_pc == 0x1CE36u ? "nullioctl"      :
                old_pc == 0x0DA10u ? "getf"           : NULL;
            if (n) {
                static unsigned k = 0;
                if (k++ < 200)
                    fprintf(stderr, "[IOCDBG] %-14s B=0x%08X I1=0x%08X I2=0x%08X I3=0x%08X\n",
                            n, cpu->B, cpu->I[0], cpu->I[1], cpu->I[2]);
            }
        }
    }

    /* ttioctl compare-chain window (env ND500X_TTYDBG): the kernel's ttioctl
     * dispatch on the ioctl command, to see which arm it takes / where it
     * falls through to the ENOTTY default. Window covers the embedded
     * TIOCGETD/TIOCGETP constants at 0x1AB61/0x1AB90. */
    {
        static _Atomic int td2 = -1;
        if (td2 < 0) td2 = nd500_settings()->ttydbg;
        if (td2 && cpu->CED == 0 && old_pc >= 0x1AB30u && old_pc <= 0x1ABE0u) {
            static unsigned q = 0;
            if (q++ < 300)
                fprintf(stderr, "[TTYDBG] PC=0x%05X I1=0x%08X B=0x%08X\n", old_pc, cpu->I[0], cpu->B);
        }
    }

    /* Syscall-path trace (env ND500X_SYSDBG): log kernel (CED==0) entry to the
     * syscall dispatcher / fuword / execve / nosys to see how init's execve
     * syscall is decoded and where it errors. */
    if (cpu->CED == 0 && nd500_settings()->sysdbg) {
        const char* nm = (old_pc == 0x38f7a) ? "_syscall"
                       : (old_pc == 0x655)   ? "_fuword"
                       : (old_pc == 0xdba6)  ? "_execve"
                       : (old_pc == 0x38874) ? "_nosys"
                       : (old_pc == 0x6a2)   ? "_fuerror" : NULL;
        if (nm)
            printf("[SYSDBG] enter %s  B=0x%08X L=0x%08X R=0x%08X I1=0x%08X I2=0x%08X\n",
                   nm, cpu->B, cpu->L, cpu->R, cpu->I[0], cpu->I[1]);
        /* ND500X_SYSCNO: at the syscall dispatcher, print the SYSCALL NUMBER the
         * kernel decoded (locore's _domain_call stores the user's code in the
         * kernel frame; syscall() reads it) plus the frame, so a failing call can
         * be named instead of guessed. Bounded. */
        {
            static _Atomic int scn = -1;
            if (scn < 0) scn = nd500_settings()->syscno;
            if (scn && old_pc == 0x38f7a) {
                static unsigned n = 0;
                if (n++ < 4000) {
                    uint32_t code = nd500_read_memory_32(cpu, cpu->B + 20);
                    fprintf(stderr, "[SYSCNO] syscall code=%u (0x%X) B=0x%08X CAD=%u\n",
                            code, code, cpu->B, cpu->CAD);
                }
            }
        }
        /* Execution-window trace (env ND500X_EXEDBG): every CED=0 instruction
         * in the fu*-routine window [0x640,0x6C0] - shows whether the faulting
         * fubyte at ~0x678 is re-executed after the _Udata pagein. */
        {
            static _Atomic int exed = -1;
            if (exed < 0) exed = nd500_settings()->exedbg;
            if (exed && old_pc >= 0x640 && old_pc < 0x6E0) {
                static uint64_t xn = 0;
                if (xn++ < 400)
                    fprintf(stderr, "[EXEDBG] CED=0 PC=0x%04X B=0x%08X I1=0x%08X I2=0x%08X\n",
                            old_pc, cpu->B, cpu->I[0], cpu->I[1]);
            }
        }
        /* At fuword's add3 (0x657, after ENTS), b.24 holds the uaddr arg. */
        if (old_pc == 0x657) {
            /* Trap-free reads only. fuword's whole job is to probe a user
             * address that MAY be bad, so uaddr is 0xFFFFFFFF often enough:
             * translating _Udata+0xFFFFFFFF = 0xEFFFFFFF through the faulting
             * path made the probe itself raise a kernel page fault, and the
             * boot then died in a runaway trap loop at PC=0x657 - with
             * ND500X_SYSDBG=1 the machine never reached login: at all.
             * Also stderr, not stdout: stdout is the guest console. */
            uint32_t pa24 = nd500_mmu_peek(cpu, cpu->B + 24);
            uint32_t pa20 = nd500_mmu_peek(cpu, cpu->B + 20);
            uint32_t a24 = (pa24 == 0xFFFFFFFFu) ? 0xFFFFFFFFu : nd500_bus_read32(cpu->machine, pa24);
            uint32_t a20 = (pa20 == 0xFFFFFFFFu) ? 0xFFFFFFFFu : nd500_bus_read32(cpu->machine, pa20);
            uint32_t uva = 0xF0000000u + a24;
            uint32_t pau = nd500_mmu_peek(cpu, uva);
            if (pau == 0xFFFFFFFFu)
                fprintf(stderr, "[SYSDBG] fuword add3: B=0x%08X [B+20]=0x%08X [B+24]=0x%08X (uaddr) -> _Udata+uaddr=0x%08X UNMAPPED\n",
                        cpu->B, a20, a24, uva);
            else
                fprintf(stderr, "[SYSDBG] fuword add3: B=0x%08X [B+20]=0x%08X [B+24]=0x%08X (uaddr) -> _Udata+uaddr=0x%08X *uaddr=0x%08X\n",
                        cpu->B, a20, a24, uva, nd500_bus_read32(cpu->machine, pau));
        }
    }

    cpu->in_execute = 1;
    nd500_execute_decoded(cpu, &fi);
    cpu->in_execute = 0;
    cpu->data_checks_on = 0;

    /* -------------------------------------------------------------------
     * CAD-change trace (opt-in via ND500X_CADDBG). Prints every time the
     * live CAD register changes value, with the PC of the instruction that
     * caused it and the current CED. Used to determine how (or whether) CAD
     * ever becomes non-zero during the NDIX boot before the /etc/init launch
     * RET at PC=0x29 (manual 4.2.5.2: domain-return gate is CAD!=CED && CAD!=0).
     * ------------------------------------------------------------------- */
    {
        static _Atomic int caddbg = -1;
        static uint32_t last_cad = 0xFFFFFFFFu;
        if (caddbg < 0) caddbg = nd500_settings()->caddbg;
        if (caddbg && cpu->CAD != last_cad) {
            printf("[CADDBG] CAD %u -> %u at PC=0x%08X (instr@0x%08X) CED=%u\n",
                   last_cad == 0xFFFFFFFFu ? 0 : last_cad,
                   cpu->CAD, old_pc, old_pc, cpu->CED);
            last_cad = cpu->CAD;
        }
    }

    /* -------------------------------------------------------------------
     * WORKAROUND (opt-in via ND500X_NC_TYPETAG_GUARD): NC type-confusion guard
     *
     * Compiling B.C, NC's list-builder helper at 0x08024829 computes a list
     * size as  count = mem16[recordA] + mem16[recordB]  via:
     *   0x08024834  h1 := IND(b.20)   ; h1 = mem16[recordA]
     *   0x08024837  h2 := IND(b.24)   ; h2 = mem16[recordB]
     *   0x0802483A  w1 + W2           ; count = h1 + h2
     * At instr ~1,196,914 recordA (0x1802A1B0) is a LIVE type-3 object
     * (tag byte 0x03 at offset 0), so mem16[recordA] = 0x0300 (the tag) is
     * misread as a count -> 0x0300 + 2 = 770 -> an over-sized list whose walk
     * later dereferences a wild pointer -> PV at 0x080241FC.
     *
     * The type-confusion is upstream and NOT resolvable by tracing without a
     * hardware/manual oracle. This guard does not FIX it - it validates the record's
     * type tag at the count read and, when the source is a type-3 object,
     * substitutes a 0 count contribution so execution proceeds past this
     * crash and exposes the NEXT blocker. Disabled unless the env var is set.
     * ------------------------------------------------------------------- */
    if (old_pc == 0x08024834u) {
        static _Atomic int guard_mode = -1; /* -1 unread, 0 off, 1 on */
        if (guard_mode < 0) guard_mode = nd500_settings()->nc_typetag_guard;
        /* h1 (cpu->I[0]) now holds mem16[recordA], big-endian, so its high
         * byte is the record's tag byte at offset 0. A type-3 object has
         * tag 0x03; a genuine count-record here holds a tiny value (1,2).
         * Only the high byte is inspected - no memory access, so no host
         * fault risk on non-type-3 invocations. */
        if (guard_mode && ((cpu->I[0] >> 8) & 0xFF) == 0x03) {
            uint32_t rec_ptr = (fi.operand_count >= 1)
                               ? fi.operands[0].effective_address : 0;
            printf("[NC-GUARD] type-3 tag (mem16=0x%04X) at record 0x%08X read as "
                   "list count at PC=0x%08X instr=%llu; substituting count 0\n",
                   (unsigned)(cpu->I[0] & 0xFFFF), rec_ptr, old_pc,
                   (unsigned long long)cpu->instruction_count);
            fflush(stdout);
            cpu->I[0] = 0;
        }
    }

    /* Trace register changes after execution */
    if (do_trace) {
        uint32_t after_regs[10] = {cpu->PC, cpu->I[0], cpu->I[1], cpu->I[2], cpu->I[3],
                                   cpu->L, cpu->B, cpu->R, cpu->ST1, cpu->TOS};
        nd500_dbg_trace_after(saved_regs, after_regs);
    }

    /* Increment instruction counter (used by MON 11B TIME) */
    cpu->instruction_count++;

    /* AN INSTRUCTION THAT A TRAP HAS STOPPED HAS NO END, so the end-of-instruction
     * routine below does not run for it: its trap is already on the way to a handler,
     * to the ND-100 or to a stop. The reference unwinds such an instruction straight out of
     * the step: "CheckPendingTraps must NOT run - delivering an
     * end-of-instruction ignorable trap for an instruction that never completed
     * would report a fault the hardware never raises"
     * ($RETROCORE/Emulated.HW/ND/CPU/ND500/CpuND500.Execute.cs:716-722; the
     * return also skips CheckSoloTimeout).
     *
     * MEASURED on LINKER-B01 under SINTRAN: the swapper could not supply a page
     * and SINTRAN restarted the process with the Programmed Trap bit set in its
     * status. The restarted instruction faulted again; check_pending_traps then
     * found the Programmed Trap pending and enabled, entered the program's own
     * handler, and the page fault was never reported back to SINTRAN. */
    if (cpu->instr_aborted == 0u) {
        end_of_instruction(cpu, trapping_p, old_pc,
                           waits_for_entry && cpu->pending_call_return_address == 0u);
    }

    /* Check if a non-ignorable trap occurred during execution */
    if (nd500_trap_occurred()) {
        const Nd500TrapState* trap = nd500_trap_get_state();
        if (trap && (trap->trap_condition & TRAP_INTERRUPT_MASK)) {
            cpu->machine->run_flag = 0;
            if (cpu->machine->stop_reason != STOP_FAULTS_WITHOUT_END) {
                cpu->machine->stop_reason = trap_to_stop_reason(trap->trap_condition);
            }
            cpu->machine->stop_addr = trap->trap_pc;
            cpu->machine->stop_data = trap->trap_data_addr;
            /* NOT ON AN EMBEDDING GUEST'S CONSOLE, and not when asked to be quiet.
             * stdout here is the HOST guest's terminal when this CPU runs inside
             * another machine, and in that lane a trap is the NORMAL path - an
             * ND-5000 page fault is reported to SINTRAN, which services it - so an
             * unconditional line per trap both corrupts SINTRAN's own output and
             * describes an event that is not an error. The embedding logs the park
             * itself, with more detail, through its logger. */
            if (!nd500_embedded && !nd500_quiet) {
                printf("[STOP] %s at PC=0x%08X data=0x%08X (B=0x%08X R=0x%08X L=0x%08X)\n",
                       nd500_stop_reason_str(cpu->machine->stop_reason),
                       trap->trap_pc, trap->trap_data_addr, cpu->B, cpu->R, cpu->L);
            }
            nd500_dump_stop_ring("trap-exec");
            return false;
        }
    }

    /* Check register watchpoints. Guarded by wp_count so the cost is a
     * single compare per instruction when no watchpoints exist. */
    if (cpu->machine->bp_mgr && cpu->machine->bp_mgr->wp_count > 0) {
        uint32_t wp_regs[WP_REG_INDEX_COUNT] = {
            cpu->PC, cpu->I[0], cpu->I[1], cpu->I[2], cpu->I[3],
            cpu->L, cpu->B, cpu->R
        };
        int hit = wp_check_registers(cpu->machine->bp_mgr, wp_regs);
        if (hit >= 0) {
            cpu->machine->run_flag = 0;
            cpu->machine->stop_reason = STOP_WATCHPOINT_REGISTER;
            cpu->machine->stop_addr = cpu->PC;
            cpu->machine->stop_data =
                cpu->machine->bp_mgr->watchpoints[hit].last_value;
            printf("[STOP] Register watchpoint (%s) at PC=0x%08X\n",
                   cpu->machine->bp_mgr->watchpoints[hit].register_name, cpu->PC);
            return false;
        }
    }

    return true;
}

void nd500_cpu_get_regs(Nd500Cpu* cpu, Nd500Regs* out) {
    if (!cpu || !out) return;
    out->PC = cpu->PC;
    out->FLAGS = cpu->FLAGS;
    for (int i = 0; i < 4; ++i) { out->I[i] = cpu->I[i]; out->A[i] = cpu->A[i]; out->E[i] = cpu->E[i]; }
    out->L = cpu->L; out->B = cpu->B; out->R = cpu->R;
    out->TOS = cpu->TOS; out->LL = cpu->LL; out->HL = cpu->HL; out->THA = cpu->THA;
    out->OTE1 = cpu->OTE1; out->OTE2 = cpu->OTE2; out->CTE1 = cpu->CTE1; out->CTE2 = cpu->CTE2;
    out->MTE1 = cpu->MTE1; out->MTE2 = cpu->MTE2; out->TEMM1 = cpu->TEMM1; out->TEMM2 = cpu->TEMM2;
    out->ST1 = cpu->ST1; out->ST2 = cpu->ST2;
    out->PSTP = cpu->PSTP; out->DITBASE = cpu->DITBASE; out->CED = cpu->CED;
    out->CAD = cpu->CAD; out->PS = cpu->PS;
}

/* ======================================================= */
/* ND-500 TRAP SYSTEM IMPLEMENTATION */
/* ======================================================= */

/**
 * Raise a trap condition in the ND-500 CPU
 *
 * @param cpu       CPU structure to modify
 * @param trapBit   The trap bit(s) to set (use TRAP_xxx defines)
 * @param trapPC    PC where trap occurred (the trapping instruction, NOT the next one)
 * @param dataAddr  Related memory address (if applicable)
 *
 * For non-ignorable/fatal traps: Sets status bit and stops execution
 * For ignorable traps:
 *   - If enabled in OTE and handler exists: invoke handler immediately
 *   - If enabled in OTE but no handler: stop execution
 *   - If not enabled in OTE: just set status bit, continue execution
 */
/* When set (by the shell for a clean prompt), suppress informational CPU-side
 * printf output (domain allocation, MMU-enable, MON-halt notices). Default 0
 * keeps existing behaviour for the debugger, --run and tests. */
int nd500_quiet = 0;
/* 0 = the free-running nd500x binary owns stdout. An embedder sets 1. See
 * cpu_protos.h for why this is separate from nd500_quiet. */
int nd500_embedded = 0;

/* --- Real NDIX DIT accessors ---------------------------------------------
 * The live kernel DIT is 256 bytes/domain (PCBSIZ) at physical DITBASE; field
 * offsets verified against kernel/MASTER/machine/pcb.h (struct pcb, 8-bit
 * packed) AND ND-500 Reference Manual ND-05.009.4 Table 6 (octal offsets):
 *   OTE @226B=150  MTE @246B=166  THA @266B=182  Mother @272B=186
 *   Inside-trap-handler flag @273B=187  TOS/LL/HL = struct order 188/192/196
 *   Trap save area: Trapped @213B=139  Alt @214B=140  Status @216B=142/146
 * DITBASE is PHYSICAL, so use the bus accessors (not the MMU). (A 16-byte-a-domain layout
 * in nd500_domain.c, never called, was removed 2026-12-03.) */
#define NDIX_DIT_STRIDE   256u
#define DIT_OFF_TRAPPED   139u
#define DIT_OFF_TRAP_ALT  140u
#define DIT_OFF_TRAP_ST1  142u
#define DIT_OFF_TRAP_ST2  146u
#define DIT_OFF_OTE1      150u
#define DIT_OFF_OTE2      154u
#define DIT_OFF_CTE1      158u
#define DIT_OFF_CTE2      162u
#define DIT_OFF_MTE1      166u
#define DIT_OFF_MTE2      170u
#define DIT_OFF_TEMM1     174u
#define DIT_OFF_TEMM2     178u
#define DIT_OFF_THA       182u
#define DIT_OFF_MD        186u
#define DIT_OFF_ITH       187u
#define DIT_OFF_TOS       188u
#define DIT_OFF_LL        192u
#define DIT_OFF_HL        196u
#define DIT_OFF_PIA       200u   /* pcb_pia / domain status (PiA = bit 0), manual 310B=200 */

static inline uint32_t ndix_dit_r32(Nd500Cpu* cpu, uint32_t dom, uint32_t off) {
    return nd500_bus_read32(cpu->machine, cpu->DITBASE + dom * NDIX_DIT_STRIDE + off);
}
static inline uint8_t ndix_dit_r8(Nd500Cpu* cpu, uint32_t dom, uint32_t off) {
    return nd500_bus_read8(cpu->machine, cpu->DITBASE + dom * NDIX_DIT_STRIDE + off);
}
static inline void ndix_dit_w32(Nd500Cpu* cpu, uint32_t dom, uint32_t off, uint32_t v) {
    nd500_bus_write32(cpu->machine, cpu->DITBASE + dom * NDIX_DIT_STRIDE + off, v);
}
static inline void ndix_dit_w8(Nd500Cpu* cpu, uint32_t dom, uint32_t off, uint8_t v) {
    nd500_bus_write8(cpu->machine, cpu->DITBASE + dom * NDIX_DIT_STRIDE + off, (uint8_t)v);
}

/* THE TRAP HANDLER ADDRESS IS A DOMAIN REGISTER, AND NOTHING WAS SOURCING IT.
 *
 * THA lives in the context block (NDBUS_CTX_DIT_THA at 0x58) but NEWCNTXT does
 * not load it from there - it is one of the DIT-sourced domain registers - so
 * the octobus context load deliberately skips it. Nothing then filled it from
 * the DIT either, and cpu.c:129 leaves it zero at reset, so it stayed zero.
 *
 * MEASURED on PLACE-DOMAIN CPU-STAT: THA = 0 for all 1,017,829 traced steps of
 * a whole run. The swapper routine at 0x08004743 copies THA into its frame
 * (0x0800474E: tha=: b.0x14) and installs trap handlers 9..41 through that copy
 * at THA + trapno*4. With THA = 0 the stores land at 0 + n*4, inside the frame;
 * the one at n = 12 overwrites the copy itself with 0x080047E6, and the next
 * goes to 0x080047E6 + 13*4 = 0x0800481A and faults outside segment 12. That is
 * the whole of the "segment 12 bounds" symptom.
 *
 * The swapper cannot be the one to set it: its 256 KB program image holds FIVE
 * tha=: reads (0x08001571, 0x08004125, 0x08004131, 0x08004153, 0x0800474E) and
 * ZERO tha:= writes (byte scan for FD CA against FD CB), so THA must already be
 * valid when the process is loaded - which is the hardware's job, from the DIT.
 *
 * Read with the DOCUMENTED layout above (stride 256, offset 182), not the stale
 * 16-byte one in nd500_domain.c. Corroboration, not proof: at the DITBASE this
 * lane derives from PST[PS] (0x8C000), the word at +182 is 0x08001628 - a
 * logical address in the same trap-handling band as the handler addresses the
 * install loop writes (0x08001060 + k*12, and a parallel table at 0x08000F60) -
 * and it reads as a clean address only at exactly offset 182, which is itself
 * unaligned because struct pcb is 8-bit packed. */
uint32_t nd500_dit_read_tha(Nd500Cpu* cpu, uint32_t domain) {
    if (!cpu || !cpu->machine || !cpu->dit_configured) return 0u;
    return ndix_dit_r32(cpu, domain, DIT_OFF_THA);
}

/* THA:= GOES INTO THE DOMAIN INFORMATION TABLE TOO. ND-05.009.4 section 16.27:
 * "Registers residing in the domain information table are modified whenever
 * they are changed. These registers are loaded from the domain information
 * table before execution is started." THA is one of them (Table 6, 266B,
 * category O/M). A lane that reloads THA from the table on activation (nd100x
 * mfbus_bridge.c, the octobus lane) otherwise hands a program that set its own
 * handler with THA:= the old table value again at its next monitor call or
 * park. No table declared (free-running nd500x): nothing is written. */
void nd500_dit_write_tha(Nd500Cpu* cpu, uint32_t domain, uint32_t value) {
    if (!cpu || !cpu->machine || !cpu->dit_configured) return;
    ndix_dit_w32(cpu, domain, DIT_OFF_THA, value);
}

/* THE INSIDE-TRAP-HANDLER FLAG IS A DIT FIELD TOO, and keeping it only in a C
 * field loses it across a context switch.
 *
 * ND-05.009.4 Table 6 puts it at DIT offset 273B = 187, beside THA, and the
 * cross-domain handler search above already reads it from there. This emulator
 * also keeps it in Nd500Cpu::in_trap_handler, which no context save or load
 * carries - so a handler that page-faults, parks and is restarted comes back
 * with the flag clear and its own RETT is refused.
 *
 * MEASURED 04-OCT-2026 on PLACE-DOMAIN CPU-STAT, once the handler at 0x08004924
 * could be reached at all: the handler was entered, faulted on 0x08001800 at
 * P=0x08004924, parked, restarted, ran to its RETT at 0x08004A28 - and the CPU
 * printed "RETT at PC=0x08004A28: Not in trap handler" 502 times while SINTRAN
 * polled with nothing to run. */
bool nd500_dit_read_ith(Nd500Cpu* cpu, uint32_t domain) {
    if (!cpu || !cpu->machine || !cpu->dit_configured) return false;
    return ndix_dit_r8(cpu, domain, DIT_OFF_ITH) != 0u;
}

void nd500_dit_write_ith(Nd500Cpu* cpu, uint32_t domain, bool inside) {
    if (!cpu || !cpu->machine || !cpu->dit_configured) return;
    /* The ND-500 has the flag in the register block of the process. */
    if (cpu->generation != ND500_GENERATION_ND5000) return;
    ndix_dit_w8(cpu, domain, DIT_OFF_ITH, (uint8_t)(inside ? 1u : 0u));
}

/* THE FLAG IS THE DIT'S, SO ASK THE DIT. A C field alone goes stale, because a
 * parked process restarted on the SAME X5CPU does no context load at all - the
 * microcode's own check at 011473B skips both the save and the load when the
 * wanted process is the loaded one - so nothing is there to restore it.
 *
 * MEASURED 05-OCT-2026: the refused RETT printed
 *   Not in trap handler (CED=0 PS=0xA B=0x08001728 THA=0x08001628 DIT=0x8C000 dit_ITH=1)
 * 502 times. PS=0xA is the right process, not the swapper, and the DIT's own ITH
 * byte says 1 while the C field says false. The DIT was right and the copy was
 * stale.
 *
 * With no DIT configured (the conformance corpus, a free-running nd500x) the C
 * field is all there is, and these behave exactly as before. */
bool nd500_is_in_trap_handler(Nd500Cpu* cpu) {
    if (!cpu) return false;
    if (cpu->machine && cpu->dit_configured && cpu->generation == ND500_GENERATION_ND5000) {
        return nd500_dit_read_ith(cpu, cpu->CED);
    }
    return cpu->in_trap_handler;
}

/* ---- A program that faults without end (Nd500FaultLoop, cpu_protos.h) ---------------------
 * instruction_count goes up after an instruction has executed (aborted or not), so while one
 * executes (in_execute) the count does not hold it yet. */

/* Where the count stands when the instruction now executing, if any, is behind us. */
static uint64_t fault_loop_now(const Nd500Cpu* cpu) {
    return cpu->instruction_count + (cpu->in_execute ? 1u : 0u);
}

static void same_trap_reset(Nd500Cpu* cpu) {
    cpu->same_trap.pc = cpu->same_trap.data = 0xFFFFFFFFu;
    cpu->same_trap.rep = 0;
    cpu->same_trap.bit = 0;
}

void nd500_fault_loop_start(Nd500Cpu* cpu, uint32_t limit) {
    if (!cpu) return;
    same_trap_reset(cpu);   /* a program does not start with the identical traps of the one before */
    memset(&cpu->fault_loop, 0, sizeof cpu->fault_loop);
    cpu->fault_loop.limit = limit;
    cpu->fault_loop.last_fault = cpu->instruction_count;
    cpu->fault_loop.outside_from = cpu->instruction_count;
}

void nd500_fault_loop_progress(Nd500Cpu* cpu) {
    if (cpu) cpu->fault_loop.count = 0;
}

void nd500_fault_loop_flag(Nd500Cpu* cpu, bool inside) {
    if (cpu->fault_loop.limit == 0 || cpu->in_trap_handler == inside) return;
    if (inside) {
        /* Entering a handler: what completed outside one since the mark is progress. The
         * instruction that trapped completed only when the trap did not abort it. */
        const uint64_t end = cpu->instr_aborted ? cpu->instruction_count : fault_loop_now(cpu);
        if (end > cpu->fault_loop.outside_from) cpu->fault_loop.count = 0;
    }
    /* Leaving one: the instruction that leaves it is not progress, the next one can be. */
    cpu->fault_loop.outside_from = fault_loop_now(cpu);
}

/* A fatal trap. Returns 1 when the program is to be ended: limit traps without progress. */
static int fault_loop_trap(Nd500Cpu* cpu, uint64_t trapBit, uint32_t trapPC, uint32_t dataAddr) {
    Nd500FaultLoop* f = &cpu->fault_loop;
    if (f->limit == 0 || cpu->trap_sink != NULL) return 0;
    if (!cpu->in_trap_handler) {
        if (cpu->instruction_count > f->outside_from) f->count = 0;
        f->outside_from = fault_loop_now(cpu);   /* this instruction is aborted */
    }
    if (cpu->instruction_count - f->last_fault > ND500_FAULT_LOOP_GAP) f->count = 0;
    f->last_fault = cpu->instruction_count;
    const uint32_t at = (uint32_t)(f->total % ND500_FAULT_LOOP_KEPT);
    f->last[at].trap = (uint8_t)nd500_trap_number(trapBit);
    f->last[at].pc = trapPC;
    f->last[at].data = dataAddr;
    f->total++;
    f->count++;
    if (f->count < f->limit) return 0;
    cpu->instr_aborted = 1;
    nd500_trap_set_state(trapBit, trapPC, dataAddr, NULL);
    if (cpu->machine) {
        cpu->machine->run_flag = 0;
        cpu->machine->stop_reason = STOP_FAULTS_WITHOUT_END;
        cpu->machine->stop_addr = trapPC;
        cpu->machine->stop_data = dataAddr;
    }
    return 1;
}

void nd500_set_in_trap_handler(Nd500Cpu* cpu, bool inside) {
    if (!cpu) return;
    nd500_fault_loop_flag(cpu, inside);
    cpu->in_trap_handler = inside;
    nd500_dit_write_ith(cpu, cpu->CED, inside);
}

/* The trap enable modification mask has no register of its own in the ND-5000: OTE1:=, OTE2:=,
 * SETE, CLTE, TEMM1=: and TEMM2=: read it from the domain information table each time (012137B,
 * 012076B, 012230B). Without a table, and in the ND-500, the register holds it. */
void nd500_take_trap_enable_mask(Nd500Cpu* cpu) {
    if (!cpu || !cpu->machine || !cpu->dit_configured) return;
    if (cpu->generation != ND500_GENERATION_ND5000) return;
    cpu->TEMM1 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_TEMM1);
    cpu->TEMM2 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_TEMM2);
}

void nd500_load_domain_tha(Nd500Cpu* cpu) {
    if (!cpu || !cpu->machine || !cpu->dit_configured) return;
    cpu->THA = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_THA);
}

uint32_t nd500_trap_table_of_domain(Nd500Cpu* cpu, uint32_t domain) {
    if (!cpu->machine || !cpu->dit_configured || domain == cpu->CED) return cpu->THA;
    return ndix_dit_r32(cpu, domain, DIT_OFF_THA);
}

void nd500_note_trapped_domain(Nd500Cpu* cpu, uint32_t trapped, uint32_t alternative) {
    if (!cpu->machine || !cpu->dit_configured) return;
    ndix_dit_w8(cpu, cpu->CED, DIT_OFF_TRAPPED,  (uint8_t)trapped);       /* ND-5000 013141B */
    ndix_dit_w8(cpu, cpu->CED, DIT_OFF_TRAP_ALT, (uint8_t)alternative);   /* 013142B */
}

/* The domain number comes from the table, not from the trap frame, so a handler cannot choose the
 * domain (ND-5000 013452B-013456B). Without a table there is one domain, and its registers stay
 * (ND-500 011743B, 011744B, 011751B, 011752B). */
void nd500_return_to_trapped_domain(Nd500Cpu* cpu, uint32_t tha) {
    if (cpu->machine && cpu->dit_configured) {
        const uint32_t handling = cpu->CED;
        cpu->CAD = ndix_dit_r8(cpu, handling, DIT_OFF_TRAP_ALT);
        cpu->CED = ndix_dit_r8(cpu, handling, DIT_OFF_TRAPPED);
        if (cpu->CED != handling) {
            cpu->CTE1 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_CTE1);
            cpu->CTE2 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_CTE2);
            cpu->MTE1 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_MTE1);
            cpu->MTE2 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_MTE2);
            cpu->TEMM1 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_TEMM1);
            cpu->TEMM2 = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_TEMM2);
        }
        ndix_dit_w32(cpu, cpu->CED, DIT_OFF_THA, tha);                    /* 013466B */
    }
    cpu->THA = tha;
}

void nd500_store_domain_limits(Nd500Cpu* cpu) {
    if (!cpu || !cpu->machine || !cpu->DITBASE) return;
    ndix_dit_w32(cpu, cpu->CED, DIT_OFF_TOS, cpu->TOS);
    ndix_dit_w32(cpu, cpu->CED, DIT_OFF_LL, cpu->LL);
    ndix_dit_w32(cpu, cpu->CED, DIT_OFF_HL, cpu->HL);
}

void nd500_load_domain_limits(Nd500Cpu* cpu) {
    if (!cpu || !cpu->machine || !cpu->DITBASE) return;
    cpu->TOS = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_TOS);
    cpu->LL = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_LL);
    cpu->HL = ndix_dit_r32(cpu, cpu->CED, DIT_OFF_HL);
}

void nd500_keep_trapped_status(Nd500Cpu* cpu) {
    cpu->trap_saved_ST1 = cpu->ST1;
    cpu->trap_saved_ST2 = cpu->ST2;
    /* The ND-5000 has the two words in the domain information table (216B, 222B), the ND-500 in the
     * register block of the process. */
    if (!cpu->machine || !cpu->dit_configured || cpu->generation != ND500_GENERATION_ND5000) return;
    ndix_dit_w32(cpu, cpu->CED, DIT_OFF_TRAP_ST1, cpu->ST1);
    ndix_dit_w32(cpu, cpu->CED, DIT_OFF_TRAP_ST2, cpu->ST2);
}

void nd500_kept_trapped_status(Nd500Cpu* cpu, uint32_t* st1, uint32_t* st2) {
    const bool table = cpu->machine && cpu->dit_configured && cpu->generation == ND500_GENERATION_ND5000;
    *st1 = table ? ndix_dit_r32(cpu, cpu->CED, DIT_OFF_TRAP_ST1) : cpu->trap_saved_ST1;
    *st2 = table ? ndix_dit_r32(cpu, cpu->CED, DIT_OFF_TRAP_ST2) : cpu->trap_saved_ST2;
}

/* Privilege (PIA, ST1 bit 1) is a DOMAIN attribute on the ND-500 (domain status
 * PiA @ DIT 310B=200), so it must follow the executing domain across every domain
 * transition. Apply the given domain's PiA to the live ST1. Called on trap
 * dispatch (-> handler domain), RETT (-> restored domain) and domain return
 * (-> launched domain). No-op when no real DIT is present (single-domain SINTRAN). */
void nd500_apply_domain_pia(Nd500Cpu* cpu, uint32_t domain) {
    if (!cpu || !cpu->machine || !cpu->DITBASE) return;
    uint8_t pia = ndix_dit_r8(cpu, domain, DIT_OFF_PIA);
    if (pia & 1u) cpu->ST1 |=  (1u << ND500_ST_BIT_PIA);
    else          cpu->ST1 &= ~(1u << ND500_ST_BIT_PIA);
}

_Atomic unsigned long g_ptdbg_target = 0, g_ptdbg_count = 0;
/*
 * Mother-domain trap dispatch, factored out of raise_trap so BOTH the
 * non-ignorable path and the ignorable path can use it.
 *
 * MTE (Mother Trap Enable) means "this trap is handled by the mother domain",
 * so an MTE-enabled trap MUST switch domains before the handler vector is
 * read - THA points into the kernel's u-area (segment 29, 0xE8000000), which a
 * user domain has no data capability for. Dispatching PRT without this switch
 * produced, from user domain 3:
 *     [MMU] TRAP: No data capability! domain=3 segment=29 vaddr=0xE80007B0
 *     [TRAP] No trap handler at THA[29] (THA=0xE800073C, ptr=0xE80007B0)
 *
 * Returns false when no domain up the chain handles it (MICRO-5800-B30 013737B, 013741B): then
 * it is a report to the ND-100. True without a domain table, where there is nobody else to ask.
 */
static bool nd500_trap_maybe_cross_domain(Nd500Cpu* cpu, uint64_t trapBit) {
    bool handled = true;
    cpu->trap_cross_domain = 0;
    /* Env-gated PRT dispatch probe (ND500X_PRTDBG). */
    {   static int prtdbg = -1; static unsigned n = 0;
        if (prtdbg < 0) prtdbg = nd500_settings()->prtdbg;
        if (prtdbg && (trapBit & TRAP_PRT) && n++ < 12)
            fprintf(stderr, "[PRTDBG] xdom entry: DITBASE=0x%08X inH=%d CED=%u MD(CED)=%u\n",
                    cpu->DITBASE, cpu->in_trap_handler, cpu->CED,
                    cpu->DITBASE ? ndix_dit_r8(cpu, cpu->CED, DIT_OFF_MD) : 0);
    }
    if (cpu->DITBASE && !cpu->trap_dispatch_pending) {
        int tn2 = 0; for (int i = 0; i < 64; i++) { if ((trapBit >> i) & 1) { tn2 = i; break; } }
        uint32_t d = cpu->CED, handler = 0xFFFFFFFFu;
        /* The walk of the ND-5000 microprogram (MICRO-5800-B30 013730B-014007B):
         *  - the domain itself handles it when its OWN enable is on and it is not in a handler;
         *  - else its mother, when she is not in a handler and her CHILD enable (CTE) has the bit;
         *  - else her mother in turn. A domain that is its own mother is the top: nobody handles
         *    it, and it is reported to the ND-100.
         * It asks the mother's CTE and not the child's MTE, which was used here until 2027-01-01.
         * The manual has it the same way: "A bit set in the CTE indicates that this domain has a
         * trap handler routine to be used when the corresponding trap condition occurs in child
         * domains" (ND-05.009.4 6.3). The mother does not have to own-enable it as well. NDIX:
         * the kernel's CTE is T_CMTE1 = 0xF413D800 and "should correspond with the MTE in all
         * other domains" (machine/vm_machdep.c); its own mask T_KOTE1 = 0xD601D800 lacks exactly
         * SIT, BPT and PRT, and PRT is how NDIX delivers every pending signal, profiling tick
         * and reschedule.
         * The enables of the running domain are the live registers too: they are 0 in a handler. */
        uint64_t ote = (uint64_t)ndix_dit_r32(cpu, d, DIT_OFF_OTE1)
                     | ((uint64_t)ndix_dit_r32(cpu, d, DIT_OFF_OTE2) << 32);
        ote |= ((uint64_t)cpu->OTE2 << 32) | cpu->OTE1;
        if (((ote >> tn2) & 1) && ndix_dit_r8(cpu, d, DIT_OFF_ITH) == 0u) {
            handler = d;
        }
        for (int hops = 0; hops < 256 && handler == 0xFFFFFFFFu; hops++) {
            uint32_t mother = ndix_dit_r8(cpu, d, DIT_OFF_MD);
            if (mother == d) break;      /* reached the top of the tree */
            d = mother;
            if (ndix_dit_r8(cpu, d, DIT_OFF_ITH) != 0u) continue;
            uint64_t cte = (uint64_t)ndix_dit_r32(cpu, d, DIT_OFF_CTE1)
                         | ((uint64_t)ndix_dit_r32(cpu, d, DIT_OFF_CTE2) << 32);
            if ((cte >> tn2) & 1) handler = d;
        }
        handled = handler != 0xFFFFFFFFu;
        if (handler != 0xFFFFFFFFu && handler != cpu->CED) {
            /* Save the trapping context into the handler domain's DIT trap area */
            ndix_dit_w8 (cpu, handler, DIT_OFF_TRAPPED,  (uint8_t)cpu->CED);
            ndix_dit_w8 (cpu, handler, DIT_OFF_TRAP_ALT, (uint8_t)cpu->CAD);
            ndix_dit_w32(cpu, handler, DIT_OFF_TRAP_ST1, cpu->ST1);
            ndix_dit_w32(cpu, handler, DIT_OFF_TRAP_ST2, cpu->ST2);
            /* Stash trapping CED/CAD so ENTT records them (arg25/26) for RETT */
            cpu->trap_saved_CED = cpu->CED;
            cpu->trap_saved_CAD = cpu->CAD;
            /* Switch: CAD <- trapping domain (manual: "CAD is loaded with CED of
             * the trapping domain"), CED <- handling mother domain. */
            cpu->CAD = cpu->CED;
            cpu->CED = handler;
            /* Load ONLY the handler domain's THA from its DIT (needed to locate
             * the handler vector). Deliberately leave TOS/LL/HL as the trapping
             * program's live values so the register block that ENTT saves - and
             * RETT restores - carries the trapping domain's stack registers, not
             * the handler's. (If the kernel handler proves to need its own TOS,
             * add DIT save/restore of TOS/LL/HL across the switch here + in RETT.) */
            /* THA is the one in the handling domain's table (014011B, 014012B: word 266B). NDIX
             * sets it for each process and nesting level with THA:= in the kernel's __resume
             * (_u + U_CXB0 + traplev*496), and THA:= writes the table. Only before the first
             * __resume is the table's value the static &Ktrap of kpcbinit, which is 6 bytes off
             * (U_CXB0 vs _Ktrap) and misaligned; the kernel then still runs with the live THA. */
            uint32_t old_tha = cpu->THA;  /* the trapping domain's (for debug below) */
            nd500_load_domain_tha(cpu);
            /* Privilege follows the handler domain (kernel pcb_pia=1) so its
             * handler can run privileged instructions (e.g. entrap's dcc/pctsb). */
            nd500_apply_domain_pia(cpu, handler);
            cpu->trap_cross_domain = 1;
            if (nd500_settings()->domdbg) {
                printf("[DOMTRAP] trap bit %d in domain %u -> mother domain %u  DIT.THA=0x%08X  live.THA(pre)=0x%08X\n",
                       tn2, cpu->CAD, cpu->CED, cpu->THA, old_tha);
                for (int s = tn2 - 1; s <= tn2 + 1; s++) {
                    uint32_t va = old_tha + (uint32_t)s * 4u;
                    uint32_t pa = nd500_mmu_translate(cpu, va, 0, 0);
                    printf("[DOMTRAP]   live.THA[%d] @va=0x%08X pa=0x%08X = 0x%08X\n",
                           s, va, pa, nd500_bus_read32(cpu->machine, pa));
                }
                /* Dump the handler-vector slots around this trap number so we
                 * can see whether THA points at a valid start-address vector. */
                for (int s = tn2 - 2; s <= tn2 + 1; s++) {
                    if (s < 0) continue;
                    uint32_t va = cpu->THA + (uint32_t)s * 4u;
                    uint32_t pa = nd500_mmu_translate(cpu, va, 0, 0);
                    printf("[DOMTRAP]   THA[%d] @va=0x%08X pa=0x%08X = 0x%08X\n",
                           s, va, pa, nd500_bus_read32(cpu->machine, pa));
                }
            }
        }
    }
    return handled;
}

/* CALL/ENT* sequence-interlock save stack. See the long note in cpu_protos.h for
 * why this is a keyed ring and not a single slot or a plain depth counter.
 * RetroCore CpuND500.Trap.cs must match this exactly. */
void nd500_trap_seq_push(Nd500Cpu* cpu, uint32_t frame_base) {
    uint32_t slot = cpu->trap_seq_head;
    cpu->trap_seq[slot].frame_base     = frame_base;
    cpu->trap_seq[slot].return_address = cpu->pending_call_return_address;
    uint32_t n = cpu->pending_call_arg_count;
    if (n > TRAP_SEQ_MAXARG) n = TRAP_SEQ_MAXARG;
    cpu->trap_seq[slot].arg_count = n;
    for (uint32_t i = 0; i < n; i++)
        cpu->trap_seq[slot].arg_addresses[i] = cpu->pending_call_arg_addresses[i];

    cpu->trap_seq_head = (slot + 1u) % TRAP_SEQ_RING;
    if (cpu->trap_seq_count < TRAP_SEQ_RING)
        cpu->trap_seq_count++;
    /* else: the oldest entry has just been overwritten. Nesting that deep means
     * the guest is not unwinding, so the oldest is the least likely to be wanted. */
}

/* Restore the interlock belonging to the trap frame at frame_base. Searches
 * newest-first, so properly nested traps match their own dispatch. On a hit,
 * everything pushed after it is discarded - those are frames the guest abandoned
 * (a process killed by SIGSEGV never runs its RETT), and keeping them would let
 * the ring fill with corpses. No match restores a cleared interlock, which is the
 * old single-slot behaviour and the safe direction. */
void nd500_trap_seq_pop(Nd500Cpu* cpu, uint32_t frame_base) {
    for (uint32_t back = 1; back <= cpu->trap_seq_count; back++) {
        uint32_t slot = (cpu->trap_seq_head + TRAP_SEQ_RING - back) % TRAP_SEQ_RING;
        if (cpu->trap_seq[slot].frame_base != frame_base)
            continue;

        cpu->pending_call_return_address = cpu->trap_seq[slot].return_address;
        cpu->pending_call_arg_count      = cpu->trap_seq[slot].arg_count;
        for (uint32_t i = 0; i < cpu->trap_seq[slot].arg_count; i++)
            cpu->pending_call_arg_addresses[i] = cpu->trap_seq[slot].arg_addresses[i];

        cpu->trap_seq_head   = slot;            /* drop this entry and any above it */
        cpu->trap_seq_count -= back;
        return;
    }
    cpu->pending_call_return_address = 0;
    cpu->pending_call_arg_count = 0;
}

/* Restore the interlock from the NEWEST entry, whatever frame it belongs to.
 *
 * NDIX does not return from a kernel trap with RETT: machine/locore.c trapex ends
 * the handler with `lregbl $CNTXMASK,r3`, reloading P/ST1/CED/CAD straight out of
 * the saved context block (see the note in SYSTEM/Lregbl.c). So the frame-keyed
 * pop above never runs under NDIX - measured 132 pushes and 0 pops across one boot,
 * which left the ring saturated and every interlock lost. An lregbl trap-return
 * carries no frame address to key on, but handler entry/exit is strictly nested,
 * so the newest entry is by definition the one this return belongs to. */
void nd500_trap_seq_pop_top(Nd500Cpu* cpu) {
    if (cpu->trap_seq_count == 0) {
        cpu->pending_call_return_address = 0;
        cpu->pending_call_arg_count = 0;
        return;
    }
    uint32_t slot = (cpu->trap_seq_head + TRAP_SEQ_RING - 1u) % TRAP_SEQ_RING;
    nd500_trap_seq_pop(cpu, cpu->trap_seq[slot].frame_base);
}

uint16_t nd500_trap_number(uint64_t trap_bit) {
    /* The BIT INDEX is the trap number - the same scan RetroCore's
     * CpuND500.Trap.cs GetTrapNumber performs. Verified against two known
     * values: TRAP_PGF is bit 38 and SINTRAN calls a page fault 46B
     * (38 decimal == 46 octal), TRAP_PV is bit 36 and SINTRAN calls a protect
     * violation 44B. */
    for (uint16_t i = 0; i < 64u; i++) {
        if ((trap_bit >> i) & 1ULL) {
            return i;
        }
    }
    return 0xFFFFu;  /* no condition set - not a trap number */
}

int nd500_cpu_set_trap_sink(Nd500Cpu* cpu,
                            int (*sink)(void *ctx, uint16_t trap_number,
                                        uint32_t trapping_pc, uint32_t trap_address),
                            void *ctx) {
    if (!cpu) {
        return -1;
    }
    cpu->trap_sink = sink;
    cpu->trap_sink_ctx = ctx;
    return 0;
}

/* Offer a trap no local handler took to the embedding. Returns nonzero when the
 * embedding reported it outward and the CPU should park instead of halting.
 *
 * The global trap state is set BEFORE the call and cleared again when the sink
 * declines, because a trap state left behind is not inert: the top-of-step check
 * in nd500_cpu_step reads it on the NEXT step and stops there, with P1 naming the
 * earlier instruction. That is the defect this helper exists to make impossible
 * to reintroduce - MEASURED 04-OCT-2026 on the live octobus lane, where a stack
 * overflow raised at 0x08008E09 with THA=0 surfaced as a stop at 0x08008E0F and
 * SINTRAN was told nothing at all. */
/* SET THE TRAP STATE AND STOP, which is how a trap reaches the host on a lane
 * that has one: the sink only RECORDS the raise (mfbus_trap_sink returns 0 by
 * design and says so), and the stop is what the bridge turns into a park and
 * reports to SINTRAN. Factored out of raise_trap's tail. (The handler-residency
 * check in invoke_trap_handler used to call it directly; since 2026-12-01 an
 * absent handler page goes through the walk and raise_trap instead, so its
 * report carries that page's own fault record.) */
static void nd500_stop_on_trap(Nd500Cpu* cpu, uint64_t trapBit,
                               uint32_t trapPC, uint32_t dataAddr) {
    nd500_trap_set_state(trapBit, trapPC, dataAddr, NULL);
    if (cpu->machine) {
        cpu->machine->run_flag = 0;
        if (cpu->machine->stop_reason == STOP_NONE) {
            cpu->machine->stop_reason = trap_to_stop_reason(trapBit);
            cpu->machine->stop_addr = trapPC;
            cpu->machine->stop_data = dataAddr;
        }
    }
}

/* Where the program goes on after this trap: see trap_resume_PC. */
static uint32_t restart_address(const Nd500Cpu* cpu, uint64_t trapBit, uint32_t trappingP) {
    return (trapBit & (TRAP_AFTER_MASK | TRAP_PRT)) ? cpu->PC : trappingP;
}

static int nd500_offer_trap_to_sink(Nd500Cpu* cpu, uint64_t trapBit,
                                    uint32_t trapPC, uint32_t restartPC, uint32_t dataAddr) {
    if (!cpu || cpu->trap_sink == NULL) {
        return 0;
    }
    uint16_t trap_number = nd500_trap_number(trapBit);
    if (trap_number == 0xFFFFu) {
        return 0;
    }
    cpu->trap_report_restart_PC = restartPC;
    nd500_trap_set_state(trapBit, trapPC, dataAddr, NULL);
    if (cpu->trap_sink(cpu->trap_sink_ctx, trap_number, trapPC, dataAddr) != 0) {
        return 1;
    }
    /* Declined. Leave nothing behind for the next step to trip over. */
    nd500_trap_clear();
    return 0;
}

/* Is this IGNORABLE trap enabled, so that raising it dispatches a handler rather
 * than only setting its status bit? Enabled by EITHER the own-domain mask (OTE) or
 * the mother-domain mask (MTE) - see the same combination and its rationale in
 * check_pending_traps(). raise_trap() decides with this, and an instruction whose
 * microcode tests the enable before it commits (ENTS/ENTSN on stack overflow,
 * CONT-STORE-10611 002423B-002424B) asks the same question, so the two cannot
 * disagree. */
int nd500_ignorable_trap_enabled(Nd500Cpu* cpu, uint64_t trapBit) {
    uint64_t ote = ((uint64_t)cpu->OTE2 << 32) | cpu->OTE1;
    uint64_t mte = ((uint64_t)cpu->MTE2 << 32) | cpu->MTE1;
    /* Until the entry instruction of a call into another domain is done the enables are still those
     * of the caller (MICRO-5800-B30: TRAPSET0 is called at 004131B, after the overflow check). */
    const uint32_t domain = (cpu->call_changed_domain && nd500_inside_call(cpu)) ? cpu->call_caller_CED : cpu->CED;
    if ((trapBit & TRAP_IGNORABLE_MASK) && cpu->DITBASE) {
        mte |= (uint64_t)ndix_dit_r32(cpu, domain, DIT_OFF_MTE1)
             | ((uint64_t)ndix_dit_r32(cpu, domain, DIT_OFF_MTE2) << 32);
    }
    return (trapBit & (ote | mte) & TRAP_IGNORABLE_MASK) != 0;
}

void nd500_take_back_descriptor_counts(Nd500Cpu* cpu) {
    for (unsigned i = 0; i < 4u; i++) {
        cpu->I[i] -= cpu->descriptor_counts[i];
        cpu->descriptor_counts[i] = 0;
    }
}

/* ---- Trap trace (see cpu_protos.h for the line forms) --------------------
 * The file is opened at the first trap after the setting names it, and opened
 * again (truncated) when the setting changes to another path. Each line is
 * flushed, so the file is whole up to the last trap even when the run is
 * ended from outside (a time limit, a kill). Several CPUs share the one file;
 * each line is a single fprintf, which stdio writes under its own lock. */
static FILE* s_trap_trace_file = NULL;
static char  s_trap_trace_path[512];

static FILE* trap_trace_out(void) {
    const char* path = nd500_settings()->trap_trace_path;
    if (!path || !*path) return NULL;
    if (s_trap_trace_path[0] == '\0' || strcmp(path, s_trap_trace_path) != 0) {
        if (s_trap_trace_file) fclose(s_trap_trace_file);
        snprintf(s_trap_trace_path, sizeof s_trap_trace_path, "%s", path);
        s_trap_trace_file = fopen(path, "w");
        if (!s_trap_trace_file)
            fprintf(stderr, "nd500x: trap trace: cannot open %s for writing\n", path);
    }
    return s_trap_trace_file;
}

void nd500_trap_trace_close(void) {
    if (s_trap_trace_file) fclose(s_trap_trace_file);
    s_trap_trace_file = NULL;
    s_trap_trace_path[0] = '\0';
}

static int trap_number_of(uint64_t trapBit) {
    return trapBit ? __builtin_ctzll(trapBit) : -1;
}

/* RAISE line. The instruction text comes from a second decode at the trapping
 * P with the peek decoder, which cannot fault. That decoder also rebuilds the
 * CPU's CALL/CALLG argument list (extra_operands) - a trap raised in the
 * middle of a CALL must find the list as it was - so the list is saved and
 * put back around it: the trace must not change what the program does. */
static void trap_trace_raise(Nd500Cpu* cpu, uint64_t trapBit, uint32_t trapPC, uint32_t dataAddr) {
    FILE* f = trap_trace_out();
    if (!f) return;
    char text[192] = "?";
    if (cpu->machine) {
        Nd500OperandDecoded saved_ops[ND500_MAX_OPERANDS];
        uint16_t saved_count = cpu->extra_operand_count;
        memcpy(saved_ops, cpu->extra_operands, sizeof saved_ops);
        Nd500FetchedInstruction fi;
        if (nd500_decode_at_peek(cpu->machine, trapPC, &fi) == 0)
            nd500_format_instruction(text, sizeof text, &fi);
        else
            snprintf(text, sizeof text, "(no instruction readable at P)");
        memcpy(cpu->extra_operands, saved_ops, sizeof saved_ops);
        cpu->extra_operand_count = saved_count;
    }
    fprintf(f, "%llu CED=%u CAD=%u RAISE n=%d %s P=%08X data=%08X %s\n",
            (unsigned long long)cpu->instruction_count, cpu->CED, cpu->CAD,
            trap_number_of(trapBit), nd500_stop_reason_str(trap_to_stop_reason(trapBit)),
            trapPC, dataAddr, text);
    fflush(f);
}

static void trap_trace_enter(Nd500Cpu* cpu, int trapNumber, uint32_t trappingP,
                             uint32_t handlerAddr, uint32_t resumeP) {
    FILE* f = trap_trace_out();
    if (!f) return;
    fprintf(f, "%llu CED=%u CAD=%u ENTER n=%d P=%08X handler=%08X resume=%08X\n",
            (unsigned long long)cpu->instruction_count, cpu->CED, cpu->CAD,
            trapNumber, trappingP, handlerAddr, resumeP);
    fflush(f);
}

void nd500_trap_trace_return(Nd500Cpu* cpu, uint32_t rettP, uint32_t toP) {
    FILE* f = trap_trace_out();
    if (!f || !cpu) return;
    fprintf(f, "%llu CED=%u CAD=%u RETURN at=%08X to=%08X\n",
            (unsigned long long)cpu->instruction_count, cpu->CED, cpu->CAD, rettP, toP);
    fflush(f);
}

void nd500_call_started(Nd500Cpu* cpu, uint32_t call_pc, uint32_t old_L) {
    cpu->call_pc = call_pc;
    cpu->call_return = cpu->pending_call_return_address;
    cpu->call_ced = cpu->CED;
    cpu->call_old_L = old_L;
    cpu->call_changed_domain = 0;
}

void nd500_call_changes_domain(Nd500Cpu* cpu, uint32_t target_domain) {
    cpu->call_changed_domain = 1;
    cpu->call_caller_CED = cpu->CED;
    cpu->call_caller_CAD = cpu->CAD;
    cpu->call_caller_B = cpu->B;
    cpu->call_ced = target_domain;
}

void nd500_domain_entered(Nd500Cpu* cpu, uint32_t return_address) {
    /* ND-05.009.4 4.2.3.3 c and 4.2.5.2; MICRO-5800-B30 004121B-004126B: the save area is written
     * here and not at the CALL, so that a CALL that is done again finds it free. */
    const uint32_t area = cpu->DITBASE + cpu->CED * NDIX_DIT_STRIDE;
    nd500_bus_write8 (cpu->machine, area + 128u, (uint8_t)cpu->call_caller_CED);
    nd500_bus_write8 (cpu->machine, area + 129u, (uint8_t)cpu->call_caller_CAD);
    nd500_bus_write32(cpu->machine, area + 131u, return_address);
    nd500_bus_write32(cpu->machine, area + 135u, cpu->call_caller_B);
    const uint32_t called = cpu->CED;
    cpu->CED = cpu->call_caller_CED;
    nd500_store_domain_limits(cpu);
    cpu->CED = called;
    nd500_load_domain_limits(cpu);
    cpu->call_changed_domain = 0;
}

/* A trap stops the entry instruction of a call into another domain: the process is still in
 * the domain of the caller, and the CALL is done again from there. */
static void back_to_calling_domain(Nd500Cpu* cpu) {
    if (!cpu->call_changed_domain || !nd500_inside_call(cpu)) return;
    cpu->CED = cpu->call_caller_CED;
    cpu->CAD = cpu->call_caller_CAD;
    cpu->B = cpu->call_caller_B;
    cpu->call_ced = cpu->CED;
    cpu->call_changed_domain = 0;
    nd500_apply_domain_pia(cpu, cpu->CED);
    nd500_load_domain_tha(cpu);
}

bool nd500_inside_call(const Nd500Cpu* cpu) {
    return cpu->pending_call_return_address != 0u
        && cpu->pending_call_return_address == cpu->call_return
        && cpu->CED == cpu->call_ced;
}

/* The enable register the machine works with, bits 0-31: own OR mother. In a machine with a
 * domain information table the mother's enables are in the table of the current domain. */
static uint32_t enabled_traps_1(Nd500Cpu* cpu) {
    uint32_t te = cpu->OTE1 | cpu->MTE1;
    if (cpu->DITBASE) te |= ndix_dit_r32(cpu, cpu->CED, DIT_OFF_MTE1);
    return te;
}

/* The same for bits 16-23 only, one byte of the table: this is asked after every instruction,
 * and all four trace conditions are in it. */
static uint32_t enabled_traps_16_to_23(Nd500Cpu* cpu) {
    uint32_t te = (cpu->OTE1 | cpu->MTE1) & 0x00FF0000u;
    if (cpu->DITBASE) te |= (uint32_t)ndix_dit_r8(cpu, cpu->CED, DIT_OFF_MTE1 + 1u) << 16;
    return te;
}

void nd500_look_at_data_address(Nd500Cpu* cpu, uint32_t address, bool is_write) {
    /* "Set/reset for each instruction with memory access" (6.5.3.1): the first access takes
     * away what an earlier instruction left. An instruction without one leaves it. */
    if (cpu->data_requested == 0u) {
        cpu->data_requested = 1;
        cpu->data_at_zero = 0;
        cpu->ST1 &= ~(uint32_t)(TRAP_ATR | TRAP_ATW);
        if (cpu->program_at_zero == 0u) cpu->ST1 &= ~(uint32_t)TRAP_AZ;
    }
    if (address == 0u) {
        cpu->data_at_zero = 1;
        cpu->ST1 |= (uint32_t)TRAP_AZ;
    }
    /* "if both ATF and ATR/ATW traps are enabled ATF will be trapped, and ATR/ATW trap
     * conditions are ignored" - the bits are not even set while ATF is enabled. */
    if (nd500_in_guarded_area(cpu, address) &&
        (enabled_traps_16_to_23(cpu) & (uint32_t)TRAP_ATF) == 0u) {
        cpu->ST1 |= (uint32_t)(is_write ? TRAP_ATW : TRAP_ATR);
    }
}

/* The instruction is stopped and has done nothing: it has replaced no status bit and counted
 * no index register, and a CALL that waited for its entry instruction is to be done again. */
static void abandon_instruction(Nd500Cpu* cpu) {
    cpu->instr_aborted = 1;
    cpu->ST1 |= cpu->replaced_status;
    cpu->replaced_status = 0;
    nd500_take_back_descriptor_counts(cpu);
    if (nd500_inside_call(cpu)) {
        cpu->L = cpu->call_old_L;
        cpu->pending_call_return_address = 0;
        cpu->pending_call_arg_count = 0;
    }
}

/* Which other status bits the entry to the handler clears in the status it saves. DE is never one of
 * them: the handler of the trap that came inside a SOLO region finds it on, and DE itself traps when
 * that handler returns (ND-500 011354B, constant 17777777777B; both tables of TRAP-N-7 in Norsk Data's
 * test program).
 *  - Trap handled before the instruction: every other pending bit that is enabled.
 *  - After it: only the enabled BPT, DR, STO and STU; the others trap at the return.
 * MICRO-5800-B30 constant 34573775000B; ND-500 011350B-011362B, which besides clears PRT in the
 * second. */
static void choose_cleared_status(Nd500Cpu* cpu, uint64_t trapBit) {
    uint32_t enabled = enabled_traps_1(cpu) | (uint32_t)TRAP_DT;
    uint32_t traps = (uint32_t)(TRAP_IGNORABLE_MASK | TRAP_DT);
    if (trapBit & (TRAP_AFTER_MASK | TRAP_PRT)) traps = (uint32_t)TRAP_BEFORE_IGNORABLE;
    cpu->trap_cleared_ST1 = enabled & traps;
}

/* Undo the change to the domain that was to handle the trap. */
static void leave_handling_domain(Nd500Cpu* cpu) {
    if (cpu->trap_cross_domain == 0) return;
    cpu->CED = cpu->trap_saved_CED;
    cpu->CAD = cpu->trap_saved_CAD;
    nd500_apply_domain_pia(cpu, cpu->CED);
    nd500_load_domain_tha(cpu);
    cpu->trap_cross_domain = 0;
}

/* TRAP HANDLER MISSING, number 37 (ND-05.009.4 6.5.3.2; ND-500 011162B-011167B, ND-5000
 * 013421B). The trap is enabled, but its place in the handler table is zero or does not point
 * to an ENTT. Always reported, never handled by the program, with the P of the first trap; the
 * program does not go on. */
static void report_missing_handler(Nd500Cpu* cpu, uint64_t trapBit, uint32_t trappingP) {
    leave_handling_domain(cpu);
    cpu->ST2 |= (uint32_t)(TRAP_THM >> 32);
    if (nd500_offer_trap_to_sink(cpu, TRAP_THM, trappingP,
                                 restart_address(cpu, trapBit, trappingP), 0u)) return;
    nd500_stop_on_trap(cpu, TRAP_THM, trappingP, 0u);
}

/* Give an ignorable trap that is on and enabled to its handler. */
static void deliver_ignorable_trap(Nd500Cpu* cpu, uint64_t trapBit, uint32_t trapPC, uint32_t dataAddr) {
    /* The trapping P of this trap, which is also taken at the end of an instruction and before
     * one, where raise_trap has not been. */
    cpu->P1 = trapPC;

    /* NO HANDLER TABLE AT ALL -> there is no local handler to find, so offer
     * the trap outward instead of reading a vector out of address 0.
     *
     * The non-ignorable path of raise_trap guards its dispatch with `cpu->THA != 0`;
     * this path did not, and the asymmetry was the defect. MEASURED
     * 04-OCT-2026 on the live octobus lane: the SINTRAN swapper has stack
     * overflow ENABLED in its OTE but runs with THA=0, so a stack overflow at
     * 0x08008E09 set the global trap state, called invoke_trap_handler, which
     * read THA[27] from address 0x6C, logged "No trap handler at THA[27]
     * (THA=0x00000000)", cleared the status bit and RETURNED - leaving the
     * trap state set. The next step's top-of-step check then stopped the CPU
     * at 0x08008E0F with P1 still naming 0x08008E09, and because the stop was
     * not a page fault the bridge reported nothing and SINTRAN polled until it
     * timed out. On real hardware that trap is a TRAP_GENx stop reported to
     * the ND-100, which is what the sink performs.
     *
     * The same for a trap inside a trap handler, in a machine without a domain table: there
     * is one frame, so the domain cannot take a second trap (ND-500 011606B: the in-handler
     * flag sends it to the ND-100). */
    bool no_table = (cpu->THA == 0u && cpu->trap_sink != NULL);
    bool second_level = (cpu->DITBASE == 0u && cpu->in_trap_handler);
    if (no_table || second_level) {
        cpu->ST1 &= ~(uint32_t)trapBit;
        if (nd500_offer_trap_to_sink(cpu, trapBit, trapPC,
                                     restart_address(cpu, trapBit, trapPC), dataAddr)) return;
        /* An ENABLED trap with no handler table anywhere is not a status bit:
         * the program asked to be told and there is nothing to tell it with.
         * Stop, exactly as the non-ignorable path does for a missing handler,
         * so the embedding sees the stop rather than a CPU that silently ran
         * on past a fault it had enabled. */
        nd500_stop_on_trap(cpu, trapBit, trapPC, dataAddr);
        return;
    }
    choose_cleared_status(cpu, trapBit);
    /* An MTE-delegated trap is handled by the MOTHER domain, so switch there
     * before invoke_trap_handler reads the vector: THA points into the kernel
     * u-area (segment 29), which a user domain has no capability for. */
    if (!nd500_trap_maybe_cross_domain(cpu, trapBit) && cpu->trap_sink != NULL) {
        cpu->ST1 &= ~(uint32_t)trapBit;
        if (nd500_offer_trap_to_sink(cpu, trapBit, trapPC,
                                     restart_address(cpu, trapBit, trapPC), dataAddr)) return;
        nd500_stop_on_trap(cpu, trapBit, trapPC, dataAddr);
        return;
    }
    if (invoke_trap_handler(cpu, trapBit, trapPC) == 0) {
        report_missing_handler(cpu, trapBit, trapPC);
    }
}

/* DE and the ignorable traps handled before an instruction, found on in the status when an
 * instruction is about to start: the status was loaded with them, or SOLO held them back. */
static void take_pending_before_trap(Nd500Cpu* cpu) {
    if (cpu->trap_dispatch_pending != 0u || cpu->pending_call_return_address != 0u) return;
    if (cpu->ST1 & (uint32_t)TRAP_DE) {
        raise_trap(cpu, TRAP_DE, cpu->PC, 0u);
        return;
    }
    if (cpu->ST1 & ND500_FLAG_PSD) return;
    uint32_t pending = cpu->ST1 & (uint32_t)TRAP_BEFORE_IGNORABLE & enabled_traps_1(cpu);
    if (pending == 0u) return;
    cpu->trap_saved_fault_addr = 0;
    cpu->trap_saved_info = 0;
    deliver_ignorable_trap(cpu, 1ULL << (31 - __builtin_clz(pending)), cpu->PC, 0u);
}

/* What is looked at when an instruction has ended (6.5.3.1; drawing 5109, sheet 4).
 * trapping_p: the instruction, or the CALL when this was the entry instruction of one. */
static void end_of_instruction(Nd500Cpu* cpu, uint32_t trapping_p, uint32_t instruction_p, bool entered) {
    /* AZ of the program: "A jump to address zero will also cause an AZ trap condition". */
    if (instruction_p == 0u) {
        cpu->program_at_zero = 1;
        cpu->ST1 |= (uint32_t)TRAP_AZ;
    } else if (cpu->program_at_zero != 0u) {
        cpu->program_at_zero = 0;
        if (cpu->data_at_zero == 0u) cpu->ST1 &= ~(uint32_t)TRAP_AZ;
    }

    /* From a CALL to the end of its entry instruction is one instruction. */
    if (cpu->pending_call_return_address != 0u) return;

    /* The trace conditions are made new at every end, and come on only when enabled. The
     * instruction that returns from a trap handler has none, so that a program that is
     * stepped gets one instruction further each time (ND-500 012024B). */
    uint32_t trace = enabled_traps_16_to_23(cpu) & TRAP_TRACE_MASK;
    if (trace != 0u || (cpu->ST1 & TRAP_TRACE_MASK) != 0u) {
        uint32_t on = (uint32_t)TRAP_SIT;
        if (cpu->jumped)          on |= (uint32_t)TRAP_BT;
        if (entered)              on |= (uint32_t)TRAP_CT;
        if (cpu->fetched_in_area) on |= (uint32_t)TRAP_ATF;
        cpu->ST1 &= ~TRAP_TRACE_MASK;
        if (cpu->trace_skip == 0u) cpu->ST1 |= on & trace;
    }
    cpu->trace_skip = 0;

    /* DT: has this SOLO region outstayed its welcome? Checked before the
     * ignorable traps because a timeout is non-ignorable and outranks them. */
    check_solo_timeout(cpu, trapping_p);
    if (cpu->instr_aborted || cpu->trap_dispatch_pending || nd500_trap_occurred()) return;

    /* The address passed is that of the instruction that has ended, not the
     * already-advanced cpu->PC. */
    check_pending_traps(cpu, trapping_p);
}

void raise_trap(Nd500Cpu* cpu, uint64_t trapBit, uint32_t trapPC, uint32_t dataAddr) {
    if (!cpu) return;
    trap_check_bound(cpu);

    /* The access that gave the trap may have been one to the alternative domain. The trap entry
     * is not. */
    cpu->use_alternative_domain = 0;

    /* Latch P1 = the TRAPPING P (see cpu_protos.h for the register's provenance).
     * Done for EVERY trap, and before anything below can return early, so a
     * handler or a post-mortem always sees the instruction the trap was raised
     * for rather than a stale address from an earlier fault. The PGF/PV block
     * further down adjusts the RESTART P; this is the separate trapping P and the
     * two must not be conflated. */
    if (cpu->cur_instr_pc != 0) cpu->P1 = cpu->cur_instr_pc;

    { static _Atomic int init = 0;
      if (!init) { init = 1; g_ptdbg_target = nd500_settings()->ptdbg_target; }
      if (g_ptdbg_target && dataAddr == (uint32_t)g_ptdbg_target && !g_ptdbg_count)
          g_ptdbg_count = 60; }

    /* A PAGE FAULT is restartable: after the missing page is mapped, the
     * faulting instruction must RE-EXECUTE (so its memory access completes).
     * The emulator advances cpu->PC to the next instruction BEFORE execute,
     * so trap_page_fault passes that advanced PC (e.g. init's PC=4 store to
     * its stack faults with cpu->PC already=8). Restarting at 8 would SKIP
     * the faulting store -- init's `move $0x3B,b.0x14` (the execve syscall
     * code) never lands, so execve gets code 0 and fails (K set). Use the
     * faulting instruction's own start PC as the trapping/restart P. */
    /* The same correction applies to a PROTECT VIOLATION, and for the same
     * reason: the trapping P must name the instruction that made the access,
     * not the one after it. The architecture keeps the two apart deliberately -
     * the context block has BOTH a "Trapping P register" and a "Restart P
     * register" (ND-05.017.01 Appendix A.1, registers 0 and 1).
     * Mirrored from RetroCore 2026-07-27, where a protect violation in the
     * SINTRAN swapper was reported at 0x0800913B while the instruction
     * responsible was at 0x08009137 - four bytes earlier - which sent the
     * investigation to the wrong instruction entirely. */
    /* And for EVERY trap that stops its instruction: the caller's address is only used when
     * nothing is being executed. cur_instr_pc is set before the first fetch of a step, so it
     * always names the instruction that faulted - also for a fault on its own first byte after
     * a domain return, and for a fetch that straddles a page boundary (where dataAddr is the
     * NEXT page, not the instruction start).
     *
     * INSIDE A CALL the trap names the CALL, not the entry instruction, and the CALL is done
     * again: ND-500 011075B, 011076B, 012425B; ND-5000 012643B-012651B. */
    if (trapBit & (TRAP_INTERRUPT_MASK | TRAP_BEFORE_IGNORABLE)) {
        /* A stack overflow that is not enabled only sets its status bit, and the entry
         * instruction goes on in the called domain (MICRO-5800-B30 003741B-003743B). */
        if ((trapBit & TRAP_INTERRUPT_MASK) || nd500_ignorable_trap_enabled(cpu, trapBit))
            back_to_calling_domain(cpu);
        if (nd500_inside_call(cpu)) {
            trapPC = cpu->call_pc;
            /* P1 as well: an embedding with an ND-100 starts the process again at P1, and the
             * entry instruction without its CALL gives an instruction sequence error. */
            cpu->P1 = cpu->call_pc;
        } else if (cpu->cur_instr_pc != 0) {
            trapPC = cpu->cur_instr_pc;
        }
    }

    /* After the correction above, so the line names the instruction
     * that made the access. */
    trap_trace_raise(cpu, trapBit, trapPC, dataAddr);

    /* NOTE on cpu->instr_aborted: it signals the currently-executing
     * instruction to ABORT (no destination commit) - invoke_trap_handler
     * clears the global trap state synchronously, so the flag is the only
     * reliable mid-instruction fault indicator left when control returns
     * into the instruction implementation. It is set ONLY on the paths
     * below that actually dispatch or halt: an IGNORABLE trap that is not
     * OTE-enabled merely records a status bit and the instruction MUST
     * complete normally (setting the flag there made the guarded
     * mmu_write helpers drop legitimate stores). Cleared at the top of
     * cpu_step. */

    /* Remember the faulting logical address for ENTT to place in the trap frame's
     * N field (B+16), which the NDIX kernel (locore entrap) copies to cx_vaddr and
     * pagein() faults in. Without this ENTT wrote the literal arg count 50 (=0x32)
     * there and the kernel paged in address 0x32 instead of the real fault address,
     * so no user stack/data page was ever mapped (panic: pagein valid page). */
    cpu->trap_saved_fault_addr = dataAddr;
    /* For a page fault, hand the kernel the fault-location code (MMWHERE nibble)
     * in cx_info so its PGF handler recognises a demand-paging fault and calls
     * pagein() rather than panicking. The MMU walk records where the walk found a
     * zero PTE (PFZ2 for the common 2nd-level miss); default to PFZ2 when unset. */
    if (trapBit & TRAP_PGF)
        cpu->trap_saved_info = cpu->mmu_pgf_where ? cpu->mmu_pgf_where : 0xFu /*PFZ2*/;
    else if (trapBit & TRAP_PV)
        /* A PROTECT VIOLATION carries a fault-location code too, and the kernel
         * needs it: machine/trap.c gates BOTH T_PV (:314) and T_PV+USER (:360)
         * on (info&MMWHERE)==PVWVIOL && (info&MMINST)==0 before calling
         * pagein(). With cx_info left at 0 that gate never fired, so a write to
         * a write-protected page - the one protect violation NDIX recovers from
         * - went straight to panic("Kernel Protect Violation") in kernel mode
         * and SIGSEGV in user mode, and fuword/suword could never fault a user
         * page in. The MMU walk records which check rejected the access
         * (MMW_PVWVIOL / MMW_ZEROCAP / MMW_INDEXERR / MMW_IND_*); 0 when the
         * violation came from somewhere other than the walk. */
        cpu->trap_saved_info = cpu->mmu_pgf_where;
    else
        cpu->trap_saved_info = 0;

    /* THE OTHER TWO THIRDS OF THE LATCH. Only an MMU-class trap has them; for
     * anything else they are 0 = "not collected", which is the honest answer and
     * the one the reference gives. A trap that never touched memory must not be
     * reported with some earlier fault's physical segment and direction - see the
     * field comments in cpu_protos.h for the measurement. */
    if (trapBit & (TRAP_PGF | TRAP_PV)) {
        cpu->trap_saved_psn      = cpu->mmu_pgf_psn;
        cpu->trap_saved_is_write = cpu->mmu_pgf_is_write;
    } else {
        cpu->trap_saved_psn      = 0;
        cpu->trap_saved_is_write = 0;
    }

    cpu->mmu_pgf_where = 0;
    /* mmu_pgf_psn AND mmu_pgf_is_write ARE DELIBERATELY LEFT ALONE.
     *
     * Clearing them here was tried and it broke two existing assertions in
     * test_mmu_translation - including one named "it names the REAL physical
     * segment, not the stale 0", written precisely to catch a lost psn. Those
     * tests read the live fields after a trap to check what the WALK recorded, so
     * the live fields are the walk's last reading by contract and keeping them is
     * correct.
     *
     * The staleness that mattered was never the fields themselves, it was a
     * consumer treating the last walk's reading as if it belonged to THIS trap.
     * trap_saved_psn / trap_saved_is_write above are that per-trap record and are
     * what the embedding reads; a trap with no MMU access in it gets 0 from them,
     * which is "not collected" rather than somebody else's segment. Anything
     * reporting a specific trap uses the saved pair, not these two. */

    /* Diagnostic (env ND500X_FUWDBG): a kernel-domain (CED==0) trap on a
     * _Udata/_Ustack window address (>=0xF0000000) is the fuword() read of a
     * user syscall arg faulting because domain-0 seg 30/31 DATA capability is
     * not mapped to the current user's data/stack. */
    if ((trapBit & TRAP_INTERRUPT_MASK) && cpu->CED == 0 && dataAddr >= 0xF0000000u && nd500_settings()->fuwdbg)
        printf("[FUWDBG] kernel trap bit=%d trapPC=0x%08X faultaddr=0x%08X B=0x%08X CAD=%u\n",
               __builtin_ctzll(trapBit), trapPC, dataAddr, cpu->B, cpu->CAD);

    /* Diagnostic (env ND500X_KSUDBG): a kernel-domain (CED==0) trap taken while B is
     * below _Ktrap (0xE8000736) is what makes locore trapex panic "kernel stack
     * underflow detected during trap" on return. Log the trap that causes it. */
    if ((trapBit & TRAP_INTERRUPT_MASK) && cpu->CED == 0 && cpu->B < 0xE8000736u) {
        static _Atomic int ksudbg = -1;
        if (ksudbg < 0) ksudbg = nd500_settings()->ksudbg;
        if (ksudbg)
            fprintf(stderr, "[KSUDBG] kernel trap bit=%d trapPC=0x%08X B=0x%08X L=0x%08X R=0x%08X TOS=0x%08X CAD=%u data=0x%08X\n",
                    __builtin_ctzll(trapBit), trapPC, cpu->B, cpu->L, cpu->R, cpu->TOS, cpu->CAD, dataAddr);
    }

    /* Trap tracing, off by default - it was firing on every ignorable trap (AZ,
     * stack-overflow, ...) and polluting normal program output. Enable with
     * ND500X_TRAPLOG=1 when debugging traps. */
    static _Atomic int traplog = -1;
    if (traplog < 0) traplog = nd500_settings()->traplog;
    if (traplog) {
        fprintf(stderr, "[DEBUG] raise_trap: trapBit=0x%llX trapPC=0x%08X dataAddr=0x%08X INTERRUPT=%d instr_count=%llu\n",
                (unsigned long long)trapBit, trapPC, dataAddr,
                (trapBit & TRAP_INTERRUPT_MASK) ? 1 : 0,
                (unsigned long long)cpu->instruction_count);
    }

    if ((trapBit & TRAP_NONIGNORABLE_MASK) &&
        fault_loop_trap(cpu, trapBit, trapPC, dataAddr)) {
        return;
    }

    /* Runaway-trap-loop guard. A program whose data/stack segment is not mapped
     * (e.g. a DOM whose runtime expects DSEG at segment 30 / 0xF0000000 that the
     * loader never mapped) re-faults on the IDENTICAL (trapPC, dataAddr) forever:
     * the trap dispatches to the program's handler, the handler retries the
     * faulting instruction, and it faults again - an infinite loop that also
     * floods the MMU error log. Legitimate page-fault handling makes progress
     * (the retry succeeds, so the identical trap does not repeat), so a long run
     * of identical consecutive traps only happens in a genuine dead loop. Detect
     * it and HALT instead of spinning.
     *
     * DT and DE are covered too: a handler that returns without clearing PSD
     * would otherwise re-time-out immediately, for ever. */
    if (trapBit & TRAP_NONIGNORABLE_MASK) {
        /* Per CPU: with several CPUs on their own threads a shared
         * counter would add up the traps of DIFFERENT CPUs running the same
         * code and halt one of them as a runaway. Found by ThreadSanitizer
         * with four CPUs ending on the same bp, 11-OCT-2026. */
        if (trapPC == cpu->same_trap.pc && dataAddr == cpu->same_trap.data && trapBit == cpu->same_trap.bit) {
            if (++cpu->same_trap.rep > 500) {
                fprintf(stderr, "[TRAP] Runaway trap loop: %s at PC=0x%08X data=0x%08X "
                        "repeated - HALTING (likely an unmapped data/stack segment)\n",
                        nd500_stop_reason_str(trap_to_stop_reason(trapBit)), trapPC, dataAddr);
                nd500_trap_set_state(trapBit, trapPC, dataAddr, NULL);
                if (cpu->machine) {
                    cpu->machine->run_flag = 0;
                    cpu->machine->stop_reason = trap_to_stop_reason(trapBit);
                    cpu->machine->stop_addr = trapPC;
                    cpu->machine->stop_data = dataAddr;
                }
                same_trap_reset(cpu);
                return;
            }
        } else {
            cpu->same_trap.rep = 0;
            cpu->same_trap.pc = trapPC; cpu->same_trap.data = dataAddr; cpu->same_trap.bit = trapBit;
        }
    }

    /* Set the corresponding bit in ST1/ST2 status registers */
    if (trapBit & 0xFFFFFFFF) {
        cpu->ST1 |= (uint32_t)(trapBit & 0xFFFFFFFF);
    }
    if (trapBit >> 32) {
        cpu->ST2 |= (uint32_t)(trapBit >> 32);
    }

    /* ---- DE: a non-ignorable trap taken inside a SOLO region -------------
     *
     * Manual ch.6.5.4: "When executing with the process switch disable set,
     * non-ignorable traps (such as page fault) that require process switching
     * must not occur. If they do occur, they cause a disable process switch
     * error trap condition." Ch.16.1 says the same of SOLO: "Non-ignorable and
     * fatal traps cause a disable process switch error trap."
     *
     * So DE is raised ALONGSIDE the trap that provoked it, not instead of it:
     * the status bit records that the fault happened at a point where the
     * machine could not afford to switch. NDIX enables DE and vectors it
     * (machine/locore.c:690), which is how a kernel finds out that a solo
     * region - a context switch, an interrupt entry - touched an unmapped page.
     *
     * Guarded against re-entry: DE itself is non-ignorable, so raising it from
     * here without the check would recurse. */
    if ((trapBit & TRAP_NONIGNORABLE_MASK) && !(trapBit & TRAP_DE) &&
        (cpu->ST1 & ND500_FLAG_PSD)) {
        cpu->ST1 |= (uint32_t)TRAP_DE;
        {
            static _Atomic int dbg = -1;
            if (dbg < 0) dbg = nd500_settings()->solodbg;
            if (dbg)
                fprintf(stderr, "[SOLO] DE: non-ignorable trap 0x%llX at PC=0x%08X "
                                "while process switch disabled\n",
                        (unsigned long long)trapBit, trapPC);
        }
    }

    /* Check if this is a non-ignorable/fatal trap (bits 30-31, 32+) */
    if (trapBit & TRAP_NONIGNORABLE_MASK) {
        /* Dispatch or halt - the instruction aborts. Not for DT, which is found at the end of
         * an instruction that is done, nor for DE, found before one has started. */
        if (trapBit & TRAP_INTERRUPT_MASK) abandon_instruction(cpu);
        int enabled_here = nd500_trap_is_enabled(cpu, trapBit);
        choose_cleared_status(cpu, trapBit);
        /* ---- Mother-domain trap dispatch (manual 4.2.5.3 + ch.6 Fig.18) ----
         * When a trap in the current (child) domain is NOT own-handled there but a
         * mother domain has a handler, switch to the handling mother domain so its
         * trap handler runs with its own capabilities and THA. Only engaged when a
         * real kernel DIT is present (NDIX multi-domain); single-domain SINTRAN
         * keeps its existing live-THA dispatch untouched (trap_cross_domain stays 0).
         * Search follows the pcb_md chain: own-enabled (OTE & !inside-handler) wins
         * locally; else mother-enabled (MTE) propagates up; else stop. */
        const bool somebody_handles_it = nd500_trap_maybe_cross_domain(cpu, trapBit);
        /* Non-ignorable traps (bits 32-41: PV, ISE, THM, PGF, ...) are still delivered to the
         * PROGRAM via its THA vector on the ND-500 - a program installs handlers precisely to
         * receive them (NC sets THA[36]=PV handler 0x0802D817, and handlers for 32-41). The
         * machine only halts when there is NO handler (THA==0 or slot==0 -> Trap Handler Missing)
         * or when a fault occurs while ALREADY inside a handler (a double fault - our single-level
         * saved-trap state cannot nest, and a nested non-ignorable trap is a genuine hard error).
         * Opt out with ND500X_NO_TRAP_DISPATCH=1 to restore the old always-halt behavior. */
        static _Atomic int td = -1;
        if (td < 0) td = nd500_settings()->trap_dispatch;
        /* THE LOCAL TRAP ENABLE GATE. Ported from RetroCore CpuND500.Trap.cs
         * RaiseTrap ("THE LOCAL-TRAP-ENABLE GATE"), which reads it out of the
         * control store: trap entry builds TE from the LOCAL TRAP ENABLE
         * register, forces bits 31 and 30 on (011035), forces bits 8..0 off
         * (011036), ANDs with the pending bits (011037) and branches on the
         * result (011064). Zero means the trap is REPORTED TO THE ND-100 and the
         * handler vector is never read; only a non-zero result reaches the
         * vector fetch. So a non-zero THA slot is not enough to dispatch.
         *
         * MEASURED 05-OCT-2026 on PLACE-DOMAIN CPU-STAT + RUN: SINTRAN wrote
         * OTE1/OTE2/MTE1/MTE2 = 0 for the domain process (mailbox copies to pool
         * 0x08C096/9A/A6/AA), the install loop then filled THA[38], and the next
         * instruction-side page fault (P=0x08000012, address 0x08000931) was
         * dispatched to that handler instead of being reported. The handler's
         * ENTT then faulted on its own frame at 0x08001800 and that park
         * repeated 501 times in one run. The reference reports the same class
         * of fault to SINTRAN - eight ordinary demand pages on segment 11.
         *
         * REGISTERS ONLY, as in the reference: no DIT read here.
         *
         * ONLY WHEN THERE IS A SINK. A free-running nd500x has no ND-100 to
         * report to and keeps its existing dispatch exactly (Ronny's
         * instruction, 04-OCT-2026 - see the ignorable path below). */
        int locally_enabled = 1;
        if (cpu->trap_sink != NULL) {
            uint64_t te = (((uint64_t)cpu->OTE2 << 32u) | cpu->OTE1)
                        | (((uint64_t)cpu->MTE2 << 32u) | cpu->MTE1);
            te |= 0xC0000000ULL;      /* 011035: bits 31,30 always enabled */
            te &= ~0x1FFULL;          /* 011036: bits 8..0 never local */
            /* On the way to the mother the registers are still those of the trapping domain. */
            locally_enabled = ((te & trapBit) != 0u && somebody_handles_it) ? 1 : 0;
        }
        /* A TRAP INSIDE A TRAP HANDLER IS NOT THE DOMAIN'S OWN. ND-05.009.4
         * chapter 6 (the trap handler data area): "The trap handler data area
         * is not re-entrant, due to the fixed location. As long as a trap is
         * being handled, another trap condition should not arise in the same
         * domain. The Own Trap Enable register (OTE) is therefore cleared,
         * forcing propagation to the mother domain of any trap condition
         * occurring during trap handler execution." invoke_trap_handler clears
         * OTE on entry and RETT reloads it.
         *
         * The free-running gate above (locally_enabled = 1 with no sink) does
         * not read OTE, so a protect violation inside the handler went to the
         * same handler again: a second ENTT over the one frame, and its RETT
         * then had no handler to return from (instruction sequence error,
         * "RETT ... Not in trap handler"), and so on without end. Measured
         * with LED-NEW:DOM in nd500x --monitor (sintranx PLAN item on LED):
         * a stack underflow handled, then a write to data address 0 14B inside
         * that handler, then 44B and 43B traps in turn until the fault limit.
         * Now such a trap is not dispatched locally: it goes to the sink (the
         * ND-100) or, with none, stops the program as the mother would.
         *
         * Only for a machine with no domain information table in memory. With
         * one (NDIX), nd500_trap_maybe_cross_domain walks the mother chain
         * and reads the in-trap-handler byte of each domain itself. */
        if (cpu->DITBASE == 0u && cpu->in_trap_handler &&
            ((((uint64_t)cpu->OTE2 << 32u) | cpu->OTE1) & trapBit) == 0u)
        {
            locally_enabled = 0;
        }
        if (td && locally_enabled && cpu->THA != 0 && !cpu->trap_dispatch_pending) {
            int tn = 0; for (int i = 0; i < 64; i++) { if ((trapBit >> i) & 1) { tn = i; break; } }
            /* READ THE SLOT WITHOUT FAULTING. This probe runs on EVERY non-ignorable
             * trap, and nd500_mmu_translate RAISES one when the handler vector's own
             * page is absent - a fault inside the handling of a fault.
             *
             * MEASURED 04-OCT-2026, the moment THA stopped being zero on the octobus
             * lane: the entry-point instruction fetch at 0x08000004 faulted, this
             * probe then read THA[38] as DATA, that read faulted in turn, and the
             * station reported "parked on trap 46B at P=0x8000004 fault=0x8000004
             * psn=12" - the instruction address with the DATA segment, which is the
             * nested fault wearing the outer one's address. SINTRAN paged in a
             * segment-12 page, the fetch faulted again, and the run spun 192 times
             * on its first instruction. With THA=0 the probe never ran, which is why
             * the defect only appeared once a real THA arrived.
             *
             * A missing page means no handler is reachable, which is the same
             * outcome as an empty slot: fall through to the sink. */
            uint32_t hp = nd500_mmu_peek_space(cpu, cpu->THA + tn * 4, (uint8_t)cpu->CED, 0);
            uint32_t haddr = (hp == 0xFFFFFFFFu) ? 0u : nd500_bus_read32(cpu->machine, hp);
            { static _Atomic int thd = -1;
              if (thd < 0) thd = nd500_settings()->thadbg;
              if (thd) fprintf(stderr, "[THADBG] trap %d trapPC=0x%08X data=0x%08X CED=%u CAD=%u THA=0x%08X slot@0x%08X haddr=0x%08X xdom=%d\n",
                               tn, trapPC, dataAddr, cpu->CED, cpu->CAD, cpu->THA, hp, haddr, cpu->trap_cross_domain); }
            if (haddr != 0) {
                nd500_trap_set_state(trapBit, trapPC, dataAddr, NULL);
                if (invoke_trap_handler(cpu, trapBit, trapPC) == 0) {
                    nd500_trap_clear();
                    report_missing_handler(cpu, trapBit, trapPC);
                }
                return;
            }
            /* A place in the table that is zero, for a trap the program has enabled. When the
             * trap is not enabled, or the page of the table is not in memory, it is reported
             * with its own number below. */
            if (hp != 0xFFFFFFFFu && enabled_here) {
                report_missing_handler(cpu, trapBit, trapPC);
                return;
            }
        }
        leave_handling_domain(cpu);
        /* NO LOCAL HANDLER TOOK IT. Offer it outward before halting - see the
         * trap_sink contract on Nd500Cpu. This is exactly where RetroCore's
         * ITrapSink sits: "BETWEEN 'local handler found' (the existing THA/PCB
         * InvokeTrapHandler - keep first) and the legacy throw". A machine with an
         * ND-100 beside it reports the trap and parks; a free-running one has no
         * sink and halts exactly as before. */
        if (nd500_offer_trap_to_sink(cpu, trapBit, trapPC,
                                     restart_address(cpu, trapBit, trapPC), dataAddr)) {
            return;
        }
        /* Set trap state - this WILL stop execution */
        /* Both program registers - same reason as the [STOP] line above. */
        TRACE("[TRAP] %s at PC=0x%08X data=0x%08X P1=0x%08X <- failing instruction\n",
              nd500_stop_reason_str(trap_to_stop_reason(trapBit)), trapPC, dataAddr, cpu->P1);
        nd500_stop_on_trap(cpu, trapBit, trapPC, dataAddr);
        return;
    }

    /* Ignorable trap, handled after the instruction: the bit is on, the instruction finishes its
     * stores, and check_pending_traps takes the trap when it has ended. It used to be given to
     * the handler from here, in the middle of the instruction.
     *
     * BPT, DR, STO and STU stop the instruction before it has written anything, when they are
     * enabled by EITHER the own-domain mask (OTE) or the mother-domain mask (MTE) - see
     * nd500_ignorable_trap_enabled(), which the instructions ask as well. */
    if ((trapBit & TRAP_BEFORE_IGNORABLE) && nd500_ignorable_trap_enabled(cpu, trapBit)) {
        abandon_instruction(cpu);
        deliver_ignorable_trap(cpu, trapBit, trapPC, dataAddr);
        return;
    }
    /* If the trap is not enabled, just continue (status bit is set, no stop) */
}

/**
 * Check for pending ignorable traps at end of instruction
 * Called after each instruction completes
 *
 * trappingPC is the address of the instruction that just completed
 * (the PC BEFORE it was advanced by fetch/decode), not the current
 * (already-advanced) cpu->PC. This is the address RETT must retry,
 * matching the C# reference (CpuND500.Execute.cs: CheckPendingTraps(instructionPC)).
 */
/* ---- DT: process-switch-disable timeout ---------------------------------
 *
 * Manual ND-05.009.4 ch.6.5.4: "Synchronization procedures can execute with the
 * process switch disable status bit set. If this bit is set for more than 256
 * microcycles (including the 2 spent in the SOLO instruction), a process switch
 * timeout trap condition occurs."
 *
 * Two details from ch.16.1 decide how that is counted and to whom it applies:
 *
 *   "In the 500/2 implementation, these are microcycles. In the ND-5000
 *    implementation they are macroinstruction cycles."
 * This emulates the ND-5000, so the unit is executed instructions - which the
 * CPU already counts. Counting real microcycles would mean modelling per-operand
 * timing that nothing else here needs.
 *
 *   "In privilege mode there is no limitation to the duration of a SOLO
 *    operation. Unprivileged users are not allowed to run in SOLO for more than
 *    256 cycles."
 * So the timeout is armed for unprivileged code only. That is not a convenience:
 * NDIX's kernel sits in SOLO across context switches and interrupt entry
 * (machine/locore.c:508, :737) for far longer than 256 instructions, and would
 * trap on every switch if privilege were ignored.
 *
 * The +2 the manual mentions for the SOLO instruction itself is inside the
 * 256 and is not modelled separately - at instruction granularity it rounds
 * away, and erring long cannot produce a false timeout. */
#define SOLO_MAX_CYCLES 256

void check_solo_timeout(Nd500Cpu* cpu, uint32_t trappingPC) {
    if (!cpu) return;
    if (!(cpu->ST1 & ND500_FLAG_PSD)) return;      /* not in a SOLO region */
    if (nd500_is_privileged(cpu)) return;          /* privileged: no limit */

    if (cpu->instruction_count - cpu->solo_start_icount <= SOLO_MAX_CYCLES)
        return;

    {
        static _Atomic int dbg = -1;
        if (dbg < 0) dbg = nd500_settings()->solodbg;
        if (dbg)
            fprintf(stderr, "[SOLO] DT: process switch disabled for %llu cycles "
                            "(limit %d) at PC=0x%08X\n",
                    (unsigned long long)(cpu->instruction_count - cpu->solo_start_icount),
                    SOLO_MAX_CYCLES, trappingPC);
    }

    /* PSD stays on: the entry to the trap handler clears it (ND-500 011736B, ND-5000 014134B),
     * and the saved status has it, so the region is open again after RETT. The count starts
     * again, as it does in the machine when the bit has been off. */
    cpu->solo_start_icount = cpu->instruction_count;

    raise_trap(cpu, TRAP_DT, trappingPC, 0);
}

/* Is <trapBit> enabled for the current domain?
 *
 * "Enabled" means EITHER the own-domain mask (OTE, "handle it here") or the
 * mother-domain mask (MTE, "the mother domain handles it"), with MTE also read
 * from the kernel's DIT - the live MTE registers are never loaded under NDIX,
 * so the DIT is where the real per-domain enables live. That is the same
 * combination raise_trap and check_pending_traps use; this exists so callers
 * outside cpu.c can ask the question without duplicating it, and without
 * needing the DIT accessors, which are private to this file.
 *
 * The BP instruction is the caller that needs it: manual ND-05.009.4 p.2086,
 * "BreakPoint instruction Trap condition occurs when a breakpoint instruction
 * (BP) is executed. If BPT is not enabled, a BP instruction will cause an IIC
 * trap condition." - so BP has to know before deciding which trap to raise. */
int nd500_trap_is_enabled(Nd500Cpu* cpu, uint64_t trapBit) {
    if (!cpu) return 0;
    {
        uint64_t ote = ((uint64_t)cpu->OTE2 << 32) | cpu->OTE1;
        uint64_t mte = ((uint64_t)cpu->MTE2 << 32) | cpu->MTE1;
        if (cpu->DITBASE) {
            mte |= (uint64_t)ndix_dit_r32(cpu, cpu->CED, DIT_OFF_MTE1)
                 | ((uint64_t)ndix_dit_r32(cpu, cpu->CED, DIT_OFF_MTE2) << 32);
        }
        return (trapBit & (ote | mte)) != 0;
    }
}

void check_pending_traps(Nd500Cpu* cpu, uint32_t trappingPC) {
    if (!cpu) return;

    /* Ignorable traps are suppressed inside a SOLO region.
     *
     * Manual ch.6.5.4, immediately after the timeout paragraph: "Ignorable trap
     * conditions are ignored in SOLO-TUTTI sequences regardless of enabling of
     * these traps." The status bits still accumulate - they are set by the
     * instructions themselves - they simply do not dispatch until TUTTI. That
     * is the whole point of the sequence being indivisible: a handler call is
     * exactly the process switch SOLO exists to prevent. */
    if (cpu->ST1 & ND500_FLAG_PSD) return;

    /* Combine ST1 and ST2 into 64-bit status */
    uint64_t st = ((uint64_t)cpu->ST2 << 32) | cpu->ST1;

    /* A trap is enabled if EITHER the own-domain mask (OTE) or the mother-domain
     * mask (MTE) has its bit set - OTE means "handle it here", MTE means "the
     * mother domain handles it". Consulting OTE alone made every MTE-only trap
     * invisible, and NDIX arms exactly this way: pcb_mte1 = T_CMTE1 (0xF413D800)
     * covers IVO DZ FO BO IOV SIT BPT IX STU, and PRT is armed on demand at
     * machine/machdep.c:1273 with  u.u_pcb->pcb_mte1 |= (1 << T_PRT).
     *
     * PRT (Programmed Trap, bit 29) is how NDIX delivers ALL pending signals,
     * profiling ticks and rescheduling: machine/trap.c:718-731 sets the PRT bit
     * in the SAVED context status so that returning to the user domain traps
     * immediately, and its handler (trap.c:246) falls through to psig(). With
     * PRT invisible, a page fault that should kill a process only QUEUED the
     * signal (trap.c:544-550 returns early for T_PGF, deliberately skipping
     * psig()), so the instruction retried, refaulted, and the runaway guard
     * halted the whole machine instead of the process dying. */
    /* Fast path: nothing pending in the ignorable range, so do not touch the DIT.
     * This runs after EVERY instruction and the DIT read below is guest memory. */
    uint64_t st_ign = st & TRAP_IGNORABLE_MASK;
    if (st_ign == 0) return;

    /* A trap is enabled by EITHER the own-domain mask (OTE) or the mother-domain
     * mask (MTE). The LIVE OTE/MTE registers are never loaded under NDIX -
     * measured with ND500X_PRTDBG, both read 0 for an entire boot - so nothing in
     * the ignorable range could ever fire. Only the kernel's DIT carries the real
     * per-domain enables, and raise_trap's cross-domain dispatch already sources
     * MTE from there; do the same here so both paths agree. */
    uint64_t ote = ((uint64_t)cpu->OTE2 << 32) | cpu->OTE1;
    uint64_t mte = ((uint64_t)cpu->MTE2 << 32) | cpu->MTE1;
    if (cpu->DITBASE) {
        mte |= (uint64_t)ndix_dit_r32(cpu, cpu->CED, DIT_OFF_MTE1)
             | ((uint64_t)ndix_dit_r32(cpu, cpu->CED, DIT_OFF_MTE2) << 32);
    }

    /* Find pending ignorable traps that are enabled */
    uint64_t pending = st_ign & (ote | mte);

    /* The group handled after the instruction goes first, and in it the highest number
     * (ND-500 011246B-011266B, ND-5000 013152B-013236B). The others - BPT, DR, STO, STU - are
     * taken before the next instruction starts, see take_pending_before_trap.
     *
     * Down to 9, not 11: OVERFLOW is bit 9 and is an ignorable trap
     * condition (see TRAP_IGNORABLE_MASK in cpu_protos.h for the manual
     * references). Bit 10 is undefined and is absent from the mask. */
    pending &= ~TRAP_BEFORE_IGNORABLE;
    if (pending != 0) {
        cpu->trap_saved_fault_addr = 0;     /* no address and no fault information belong to it */
        cpu->trap_saved_info = 0;
        deliver_ignorable_trap(cpu, 1ULL << (63 - __builtin_clzll(pending)), trappingPC, 0u);
    }
}

/**
 * Invoke trap handler for a specific trap
 *
 * This function implements the ND-500 trap dispatch mechanism:
 * 1. Calculate trap number from bit position
 * 2. Read handler address from THA vector
 * 3. Verify ENTT instruction at handler address
 * 4. Save state for RETT to restore
 * 5. Clear OTE to prevent recursive traps
 * 6. Jump to handler by setting PC
 *
 * The trap handler must start with ENTT and end with RETT.
 * RETT will return to the trapping instruction (trappingP) to retry it.
 */
int invoke_trap_handler(Nd500Cpu* cpu, uint64_t trapBit, uint32_t trappingP) {
    if (!cpu) return 0;

    /* Calculate trap number (bit position) */
    int trapNumber = 0;
    for (int i = 0; i < 64; i++) {
        if ((trapBit >> i) & 1) {
            trapNumber = i;
            break;
        }
    }

    /* THA points to start address vector (64 words = 256 bytes) */
    /* Handler address = THA + (trapNumber * 4) in byte-addressed memory */
    uint32_t handlerPointer = cpu->THA + (trapNumber * 4);

    /* Read handler address from DATA space (use MMU translation) */
    uint32_t paddr_tha = nd500_mmu_translate(cpu, handlerPointer, 0, 0); /* read, data */
    uint32_t handlerAddr;
    if (cpu->machine->mmu_enabled && (handlerPointer & (uint32_t)(NBPG - 1)) + 4u > (uint32_t)NBPG) {
        /* A vector that is not on a word address can have an entry in two pages;
         * the second page has its own frame. */
        handlerAddr = 0;
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t pa = nd500_mmu_translate(cpu, handlerPointer + i, 0, 0);
            handlerAddr = (handlerAddr << 8) | (uint32_t)nd500_bus_read8(cpu->machine, pa);
        }
    } else {
        handlerAddr = nd500_bus_read32(cpu->machine, paddr_tha);
    }

    if (nd500_settings()->privdbg)
        fprintf(stderr, "[PRIVDBG] dispatch trap %d -> handler=0x%08X priv=%d ST1=0x%08X CED=%u CAD=%u THA=0x%08X inH=%d\n",
                trapNumber, handlerAddr, nd500_is_privileged(cpu) ? 1 : 0, cpu->ST1,
                cpu->CED, cpu->CAD, cpu->THA, cpu->in_trap_handler);

    if (handlerAddr == 0) {
        fprintf(stderr, "[TRAP] No trap handler at THA[%d] (THA=0x%08X, ptr=0x%08X)\n",
               trapNumber, cpu->THA, handlerPointer);
        if (nd500_settings()->stodbg)
            fprintf(stderr, "[STODBG] trap %d trapPC=0x%08X B=0x%08X TOS=0x%08X LL=0x%08X HL=0x%08X ST1=0x%08X OTE1=0x%08X CED=%u inH=%d\n",
                    trapNumber, trappingP, cpu->B, cpu->TOS, cpu->LL, cpu->HL, cpu->ST1, cpu->OTE1, cpu->CED, cpu->in_trap_handler);
        return 0;     /* trap handler missing: the caller reports it */
    }

    /* Fetch the handler's first instruction (PROG space) through the normal
     * instruction-fetch walk, so that a handler page that is not in memory is an
     * ordinary instruction-fetch page fault with this page's own record.
     *
     * WHAT THE MANUAL SAYS (ND-05.009.4):
     *  - p.75, 6.5.3.3: PGF "may be caused by all instructions, and is a signal
     *    to the I/O processor that another page has to be swapped in"; "Page
     *    fault is also caused if a memory management table lookup gives zero as
     *    result". The handler start address goes through that lookup like any
     *    other program address.
     *  - p.76, 6.5.4: IR "is used by the paging system microprogram to indicate
     *    if there was a page fault on an instruction or on a data reference".
     *    The handler fetch is an instruction reference: MMW_INST in the record.
     *  - p.68: "Before the trap handler is entered, the status bit causing the
     *    trap is cleared", and p.51: OTE "is cleared by hardware at the ENTT
     *    instruction". The handler is not entered here, so the status bit and
     *    OTE stay as they are and nothing is saved for RETT.
     *  - p.76, PRT: "If the process is not in the active state, as soon as it
     *    becomes active the trap will occur." With the bit still set, the trap
     *    is taken again when the process restarts after the page-in.
     *  - p.67: the saved P equals trapping P for a trap handled before the
     *    instruction (it is re-executed), and is the next instruction for one
     *    handled after it. That is the P the process restarts at, so it is what
     *    the page fault is charged to.
     *
     * WHY. The page-fault record (trap_saved_info, trap_saved_psn,
     * trap_saved_is_write, trap_saved_fault_addr) is written only by raise_trap,
     * from what the walk latched. Until 2026-12-01 this check used a
     * non-faulting peek and stopped with nd500_stop_on_trap, so the record kept
     * the PREVIOUS fault's values. Measured on lane 2 (nd-lang BUGS.md P13): the
     * LINK-LOAD-ADA PRT handler 0x08022E22 was reported with code D and physical
     * segment 14 from an earlier data fault at 0x18000000, the page did not come
     * in, and SINTRAN ended the program with NO SUCH PAGE after 11 identical
     * faults.
     *
     * Three pieces of CPU state are set for the walk and put back after it:
     *  - cur_instr_pc = the restart P. raise_trap charges a page fault to
     *    cur_instr_pc. At trap entry no instruction is in progress; from
     *    check_pending_traps after a completed instruction cur_instr_pc still
     *    names that completed instruction, and restarting there would run it
     *    twice.
     *  - instr_aborted = 0. The handler fetch is not one of the aborted
     *    instruction's own operand accesses, which mmu_raise_page_fault records
     *    without raising. Left at 1 - by the aborted instruction on the
     *    non-ignorable path, or by the last fault before a park on the ND-100's
     *    activation path - the fault would not be raised at all. It is put back
     *    afterwards: an after-class trap raised inside an instruction lets that
     *    instruction complete (p.67), so its remaining stores must not be dropped.
     *  - trap_dispatch_pending = 1. A dispatch is in progress: raise_trap must not
     *    dispatch the page fault to a local handler from inside this one (PGF is
     *    fatal, "always reported directly to the I/O processor", p.65). A machine
     *    with no ND-100 stops on it, as it did before.
     *
     * Earlier history of this check, kept because it explains the shape: on
     * 04-OCT-2026 an absent page read as byte 0x00 and was called "No ENTT
     * instruction" (PLACE-DOMAIN CPU-STAT, 500 identical retries); the peek that
     * replaced it reported the fault without a walk, which is the defect above. */
    uint32_t restartP = (trapBit & (TRAP_AFTER_MASK | TRAP_PRT)) ? cpu->PC : trappingP;
    uint32_t paddr_handler;
    {
        uint32_t saved_cur_instr_pc = cpu->cur_instr_pc;
        uint32_t saved_instr_aborted = cpu->instr_aborted;
        uint32_t saved_dispatch_pending = cpu->trap_dispatch_pending;
        cpu->cur_instr_pc = restartP;
        cpu->instr_aborted = 0;
        cpu->trap_dispatch_pending = 1;
        paddr_handler = nd500_mmu_translate(cpu, handlerAddr, 0, 1);
        uint32_t faulted = cpu->instr_aborted;
        cpu->cur_instr_pc = saved_cur_instr_pc;
        cpu->instr_aborted = saved_instr_aborted;
        cpu->trap_dispatch_pending = saved_dispatch_pending;
        if (faulted) {
            if (nd500_settings()->traplog)
                fprintf(stderr, "[TRAP] handler 0x%08X for trap %d: its fetch faulted - "
                                "reported as a page fault, restart P 0x%08X\n",
                        handlerAddr, trapNumber, restartP);
            return -1;
        }
    }
    uint8_t byte0 = nd500_bus_read8(cpu->machine, paddr_handler);
    if (byte0 != 0xBC) {
        fprintf(stderr, "[TRAP] No ENTT instruction at trap handler 0x%08X (found 0x%02X, expected 0xBC)\n",
               handlerAddr, byte0);
        return 0;
    }

    /* Save state for RETT to restore. Trapping P (frame arg1) is always the
     * trapping instruction. The RESUME P (frame arg2, what RETT returns to)
     * depends on the trap's timing class (manual ND-05.009.4 Table 10):
     * After-class traps (O, IVO, DZ, FU, FO, BO, IOV, SIT, BT, CT, ATF, ATR,
     * ATW, AZ, DT, DE, PWF) complete the instruction first, so the handler
     * returns to the NEXT instruction - cpu->PC is already advanced past the
     * trapping instruction both when raised mid-execute and when dispatched
     * from check_pending_traps. Before/During-class traps retry the trapping
     * instruction. (LED's runtime looped forever on a CHAIN zero-link IOV
     * because the handler RETTed back into the same CHAIN.) */
    cpu->trap_saved_PC = trappingP;
    /* PRT is ASYNCHRONOUS - not caused by the instruction it interrupts. It fires
     * because the status bit was set, normally by RETT restoring a context whose
     * saved ST1 carries it (machine/trap.c:729). The instruction that just
     * completed did so successfully and must NOT be re-executed: that would
     * repeat its side effects, and in the common case it IS the RETT, which would
     * re-restore the same context and re-fire PRT forever. Treat it as
     * after-class regardless of TRAP_AFTER_MASK, which lists only
     * instruction-caused traps (manual ND-05.009.4 Table 10). */
    cpu->trap_resume_PC = restart_address(cpu, trapBit, trappingP);
    cpu->trap_saved_OTE1 = cpu->OTE1;    /* Save trap enable state */
    cpu->trap_saved_OTE2 = cpu->OTE2;
    cpu->trap_number = trapNumber;
    nd500_set_in_trap_handler(cpu, true);
    cpu->trap_dispatch_pending = 1;   /* cleared by the handler's ENTT - see cpu_protos.h */

    /* The pending CALL/ENT* sequence interlock is saved and cleared by the handler's
     * ENTT, not here: ENTT is verified above to be the handler's first instruction
     * (byte0 == 0xBC), so nothing executes in between, and ENTT is where the trap
     * frame address that keys the save is computed (THA+256). Keying it there also
     * survives a domain switch reloading THA between this dispatch and the ENTT. */

    /* Clear OTE to prevent recursive traps during handler execution */
    cpu->OTE1 = 0;
    cpu->OTE2 = 0;

    trap_trace_enter(cpu, trapNumber, trappingP, handlerAddr, cpu->trap_resume_PC);

    /* Jump to handler - set PC to handler address */
    cpu->PC = handlerAddr;

    /* Clear global trap state since we're handling it */
    nd500_trap_clear();
    return 1;
}

/* ======================================================= */
/* TRAP HELPER FUNCTIONS */
/* ======================================================= */

void trap_illegal_instruction(Nd500Cpu* cpu, uint32_t pc, uint32_t opcode) {
    raise_trap(cpu, TRAP_IIC, pc, opcode);
}

void trap_illegal_operand(Nd500Cpu* cpu, uint32_t pc) {
    /* An instruction that is stopped does nothing more, so a second illegal operand of it gives
     * no second trap (INIT with two D constants in Norsk Data's test program, TRAP-N-4). */
    if (cpu->instr_aborted) return;
    raise_trap(cpu, TRAP_IOS, pc, 0);
}

void trap_instruction_sequence_error(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_ISE, pc, 0);
}

void trap_protect_violation(Nd500Cpu* cpu, uint32_t pc, uint32_t address) {
    if (nd500_settings()->pgfdbg)
        printf("[PVDBG] protect violation CED=%u CAD=%u PC=0x%08X addr=0x%08X B=0x%08X\n",
               cpu->CED, cpu->CAD, pc, address, cpu->B);
    raise_trap(cpu, TRAP_PV, pc, address);
}

void trap_page_fault(Nd500Cpu* cpu, uint32_t pc, uint32_t address) {
    if (nd500_settings()->pgfdbg)
        printf("[PGFDBG] page fault CED=%u CAD=%u PC=0x%08X faultaddr=0x%08X B=0x%08X ret=%p\n",
               cpu->CED, cpu->CAD, pc, address, cpu->B,
               __builtin_return_address(0));
    raise_trap(cpu, TRAP_PGF, pc, address);
}

void trap_divide_by_zero(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_DZ, pc, 0);
}

/* Descriptor Range (ST2 bit 25): an index outside a descriptor's element
 * count (manual 7.2.8), including a string instruction whose index register
 * starts outside its string (chapter 14 terminating conditions). */
void trap_descriptor_range(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_DR, pc, 0);
}

/* BCD Overflow (bit 15): a decimal result too wide for its destination
 * (manual chapter 17, BCD OVERFLOW). */
void trap_bcd_overflow(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_BO, pc, 0);
}

void trap_floating_overflow(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_FO, pc, 0);
}

void trap_floating_underflow(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_FU, pc, 0);
}

/* Backing check for the ND500X_TRAPLOG macro in cpu_protos.h. Calling getenv()
 * on a per-instruction path would be absurd, so cache the answer on first use. */
int nd500x_traplog(void) {
    static _Atomic int state = -1;
    if (state < 0) state = nd500_settings()->traplog;
    return state;
}

void trap_invalid_operation(Nd500Cpu* cpu, uint32_t pc) {
    /* IVO is a data status bit (manual 6.5.1, Table 7: Z C S O IVO DZ FU FO
     * BO), set whenever the condition occurs; the trap is then offered like
     * the other ignorable conditions. Nothing set the bit before, so a
     * program testing the status after SQRT of a negative number, ALOG of
     * zero or a bad decimal digit saw no invalid operation. */
    cpu->ST1 |= ND500_FLAG_IVO;
    raise_trap(cpu, TRAP_IVO, pc, 0);
}

/* Integer overflow condition (O, bit 9) - see TRAP_O in cpu_protos.h. The
 * status flag is set by the instruction regardless; this only offers the trap,
 * which is taken solely if the guest armed bit 9. NDIX does not, which is the
 * correct outcome for ordinary signed overflow in C code. */
void trap_integer_overflow(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_O, pc, 0);
}

void trap_stack_overflow(Nd500Cpu* cpu, uint32_t pc) {
    /* ND500X_STODBG: log the full dispatch-relevant state at every STO raise
     * (heap vars at TOS, THA[27], OTE bit 27, handler nesting) - discriminating
     * experiment for the NC exit crash, see
     * docs/SINTRAN-SHELL-SPEC.md, "The NC-A06 stack-overflow trap after a compile". */
    if (nd500_settings()->stodbg) {
        uint32_t hv[3] = { 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu };
        for (int i = 0; i < 3; i++) {
            uint32_t pa = nd500_mmu_peek(cpu, cpu->TOS + (uint32_t)i * 4u);
            if (pa != 0xFFFFFFFFu) hv[i] = nd500_bus_read32(cpu->machine, pa);
        }
        uint32_t pth = nd500_mmu_peek(cpu, cpu->THA + 27u * 4u);
        uint32_t h27 = (pth != 0xFFFFFFFFu) ? nd500_bus_read32(cpu->machine, pth)
                                            : 0xDEADBEEFu;
        fprintf(stderr, "[STODBG] raise PC=0x%08X TOS=0x%08X MAXL=0x%08X "
                "STAH=0x%08X ENDH=0x%08X THA=0x%08X THA[27]=0x%08X OTE27=%d "
                "inH=%d CED=%u\n",
                pc, cpu->TOS, hv[0], hv[1], hv[2], cpu->THA, h27,
                (int)((cpu->OTE1 >> 27) & 1u), cpu->in_trap_handler ? 1 : 0,
                cpu->CED);
    }
    raise_trap(cpu, TRAP_STO, pc, 0);
}

void trap_stack_underflow(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_STU, pc, 0);
}

void trap_breakpoint(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_BPT, pc, 0);
}

/* Index scaling error, bit 32: the index exceeds 32 bits when multiplied by the size of the
 * element (6.5.3.2). */
void trap_index_scaling(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_XSE, pc, 0);
}

void trap_single_instruction(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_SIT, pc, 0);
}

void trap_branch(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_BT, pc, 0);
}

void trap_call(Nd500Cpu* cpu, uint32_t pc) {
    raise_trap(cpu, TRAP_CT, pc, 0);
}

/* ======================================================= */
/* TRAP STATE MANAGEMENT */
/* ======================================================= */

void nd500_trap_clear(void) {
    memset(trap_state(), 0, sizeof(g_trap_state));
}

int nd500_trap_occurred(void) {
    return trap_state()->trap_occurred;
}

const Nd500TrapState* nd500_trap_get_state(void) {
    return trap_state();
}

void nd500_trap_set_state(uint64_t condition, uint32_t pc, uint32_t data_addr, const char* description) {
    trap_state()->trap_occurred = 1;
    trap_state()->trap_condition = condition;
    trap_state()->trap_pc = pc;
    trap_state()->trap_data_addr = data_addr;

    /* Set trap_name based on condition for test validation */
    /* Names match C# TrapType enum values */
    const char* name = "Unknown";
    /* One name per status bit, the manual's own name for it (ND-05.009.4 section 6.5,
     * Table 9). The C# TrapType uses the same names. The old names that covered several
     * bits (IllegalOperandValue for IOV and IOS, FloatException for IVO/FU/FO,
     * AddressingError for ATF..PGF) and the old "Overflow" for BO are not used. */
    if (condition & TRAP_DZ) name = "DivisionByZero";
    else if (condition & TRAP_IOV) name = "IllegalOperandValue";
    else if (condition & TRAP_IOS) name = "IllegalOperandSpecifier";
    else if (condition & TRAP_IIC) name = "IllegalInstructionCode";
    else if (condition & TRAP_PV) name = "ProtectViolation";
    else if (condition & TRAP_STO) name = "StackOverflow";
    else if (condition & TRAP_STU) name = "StackUnderflow";
    else if (condition & TRAP_ISE) name = "InstructionSequenceError";
    else if (condition & TRAP_IVO) name = "InvalidOperation";
    else if (condition & TRAP_FU) name = "FloatingUnderflow";
    else if (condition & TRAP_FO) name = "FloatingOverflow";
    else if (condition & TRAP_BO) name = "BcdOverflow";
    else if (condition & TRAP_ATF) name = "AddressTrapFetch";
    else if (condition & TRAP_ATR) name = "AddressTrapRead";
    else if (condition & TRAP_ATW) name = "AddressTrapWrite";
    else if (condition & TRAP_AZ) name = "AddressZero";
    else if (condition & TRAP_DR) name = "DescriptorRange";
    else if (condition & TRAP_IX) name = "IllegalIndex";
    else if (condition & TRAP_PGF) name = "PageFault";
    /* The bits below have no C# TrapType counterpart either, so they used to fall
     * through to "Unknown". That is a bad trade: a test failure reporting
     * "Trap: Unknown ()" says nothing, and chasing one such report - a DT from
     * a stale instruction_count, see nd500_cpu_reset - took far longer than it
     * should have. Name them after the architecture instead. A validator
     * comparing against a C# TrapType will not match these, which is correct:
     * they are conditions that enum cannot express. */
    else if (condition & TRAP_O)   name = "IntegerOverflow";     /* bit 9  */
    else if (condition & TRAP_SIT) name = "SingleInstructionTrap"; /* bit 17 */
    else if (condition & TRAP_BT)  name = "BranchTrap";          /* bit 18 */
    else if (condition & TRAP_CT)  name = "CallTrap";            /* bit 19 */
    else if (condition & TRAP_BPT) name = "BreakpointTrap";      /* bit 20 */
    else if (condition & TRAP_PRT) name = "ProgrammedTrap";      /* bit 29 */
    else if (condition & TRAP_DT)  name = "SoloTimeout";         /* bit 30 */
    else if (condition & TRAP_DE)  name = "SoloError";           /* bit 31 */
    else if (condition & TRAP_XSE) name = "IndexScalingError";   /* bit 32 */
    else if (condition & TRAP_THM) name = "TrapHandlerMissing";  /* bit 37 */
    else if (condition & TRAP_PWF) name = "PowerFailure";        /* bit 39 */
    else if (condition & TRAP_PRF) name = "ProcessorFault";      /* bit 40 */
    else if (condition & TRAP_HF)  name = "HardwareFault";       /* bit 41 */

    strncpy(trap_state()->trap_name, name, sizeof(trap_state()->trap_name) - 1);
    trap_state()->trap_name[sizeof(trap_state()->trap_name) - 1] = '\0';

    if (description) {
        strncpy(trap_state()->trap_description, description, sizeof(trap_state()->trap_description) - 1);
        trap_state()->trap_description[sizeof(trap_state()->trap_description) - 1] = '\0';
    } else {
        trap_state()->trap_description[0] = '\0';
    }
}

/**
 * Run the CPU for specified number of steps with trap handling
 *
 * @param cpu    CPU to run
 * @param steps  Number of steps to run (-1 = infinite)
 * @return       Remaining steps
 */
int nd500_cpu_run(Nd500Cpu* cpu, int steps) {
    if (!cpu || !cpu->machine) return steps;

    /* Main execution loop */
    while (steps != 0 && cpu->machine->run_flag) {
        /* Execute one instruction - returns false if trap occurred */
        if (!nd500_cpu_step(cpu)) {
            /* Trap occurred - stop execution */
            break;
        }

        /* Decrement step counter */
        if (steps > 0)
            steps--;
    }

    return steps;
}

/* ======================================================= */
/* ND-100 I/O PROCESSOR BRIDGE IMPLEMENTATION */
/* ======================================================= */

/**
 * Read a word from ND-100 I/O processor memory space via RIOM/DMA
 *
 * @param cpu        CPU structure containing bridge configuration
 * @param nd100_addr ND-100 physical word address (24-bit, 0x000000-0xFFFFFF)
 * @return           Halfword value read from ND-100 memory
 *
 * ND-100 Physical Memory Architecture:
 *
 * ND-100 uses 24-bit word addressing (24-bit physical addresses):
 *   0x000000 - 0x00FFFF (64K words, 128KB)  : Low RAM (boot, kernel, RT programs)
 *   0x010000 - 0x03FFFF (192K words, 384KB) : Extended RAM (programs, buffers)
 *   0x040000 - 0x05FFFF (128K words, 256KB) : 5MPM (shared multiport memory)
 *   0x060000 - 0xFFFFFF (remaining space)   : Additional RAM (system dependent)
 *
 * Address Translation:
 * - ND-100 uses word addressing (address x 2 = byte offset)
 * - ND-500 uses byte addressing (32-bit)
 * - Translation: physical_addr = nd100_memory_offset + (nd100_addr x 2)
 * - Default offset: 0x40000 (maps ND-100 space into ND-500 physical RAM)
 *
 * RIOM Access Scope:
 * - RIOM can access ANY ND-100 physical memory (not limited to 5MPM)
 * - Used to read kernel structures, RT program data, and I/O buffers
 * - Access via DMA through 3022/5015 interface hardware
 * - Does NOT interrupt ND-100 program execution
 *
 * Memory Model:
 * In emulator, ND-100 memory is mapped at nd100_memory_offset:
 *   ND-100 Address    Physical Address    Region
 *   0x000000          0x40000             ND-100 RAM start
 *   0x000001          0x40002             Second word
 *   0x040000          0xC0000             5MPM region start
 *   0x05FFFF          0xFFFFE             5MPM region end
 *
 * Reference: E:\Dev\Ronny\NDInsight\SINTRAN\Emulator\ND100Bridge.md
 *            Lines 130-173 (Memory Map), 484-545 (RIOM Implementation)
 *
 * Note: Both ND-100 and ND-500 use BIG-ENDIAN byte order (no swapping needed)
 */
uint16_t nd500_read_nd100_word(Nd500Cpu* cpu, uint32_t nd100_addr) {
    if (!cpu || !cpu->machine) {
        printf("[ERROR] ND-100 Bridge: Invalid CPU/machine pointer\n");
        return 0;
    }

    /* Validate ND-100 address range (24-bit physical: 0x000000-0xFFFFFF)
     * This is 4M words = 8MB byte addressing */
    if (nd100_addr > 0xFFFFFF) {
        printf("[ERROR] ND-100 Bridge: Address 0x%08X exceeds ND-100 physical range (max 0xFFFFFF)\n",
               nd100_addr);
        return 0;
    }

    /* Translate ND-100 word address to ND-500 byte address
     * Formula: physical_addr = base_offset + (word_addr x 2)
     *
     * This maps the entire ND-100 address space into ND-500 physical RAM:
     * - ND-100 Low RAM (0x000000) -> Physical 0x40000
     * - ND-100 5MPM (0x040000) -> Physical 0xC0000
     */
    uint32_t physical_addr = nd500_cpu_map_nd100_to_physical(cpu, nd100_addr);

    /* A PHYSICAL read, not nd500_read_memory_16.
     *
     * CORRECTED 30-SEP-2026. This used to call nd500_read_memory_16, which translates
     * through the MMU when the machine has paging on - so the raw physical address
     * computed just above was fed to the MMU as if it were a virtual one. On the
     * octobus the ND-500's memory IS the multiport memory (ND-500 physical address 0 is
     * the window start), so the shared message the swapper wants is only visible
     * through the plain physical path; going through the MMU returned zeros no matter
     * what base offset was configured.
     *
     * This also matches the microcode, which reaches the ND-100 with the single field
     * RD,POF - a physical read with paging OFF (ND-05.022.1:2467, ND-05.020.01:5777).
     * Big-endian halfword assembly, as both machines store it. */
    uint16_t hi = nd500_bus_read8(cpu->machine, physical_addr);
    uint16_t lo = nd500_bus_read8(cpu->machine, physical_addr + 1u);

    return (uint16_t)((hi << 8) | lo);
}

/* Map an ND-100-side operand to a host byte address. ONE formula for both transports;
 * see the field comment in cpu_protos.h. 64-bit arithmetic so the subtraction cannot
 * wrap silently on a source that legitimately sits below the window base. */
uint32_t nd500_cpu_map_nd100_to_physical(const Nd500Cpu* cpu, uint32_t nd100_addr) {
    if (!cpu) {
        return 0;
    }
    int64_t addr = (int64_t)cpu->nd100_memory_offset
                 + ((int64_t)nd100_addr * (int64_t)cpu->nd100_bytes_per_unit)
                 - (int64_t)cpu->nd100_window_base;
    if (addr < 0) {
        return 0;
    }
    return (uint32_t)addr;
}

int nd500_cpu_set_nd100_mapping(Nd500Cpu* cpu, uint32_t base_byte,
                                uint32_t bytes_per_unit, int32_t window_base) {
    if (!cpu) {
        return -1;
    }
    /* Reject anything that is not an ND address convention. A caller that derived this
     * from something else must fail loudly rather than quietly scale by 4. */
    if (bytes_per_unit != 1u && bytes_per_unit != 2u) {
        return -1;
    }
    cpu->nd100_memory_offset = base_byte;
    cpu->nd100_bytes_per_unit = bytes_per_unit;
    cpu->nd100_window_base = window_base;
    cpu->nd100_mapping_configured = 1;
    return 0;
}

uint32_t nd500_cpu_nd100_step_per_halfword(const Nd500Cpu* cpu) {
    if (!cpu || cpu->nd100_bytes_per_unit == 0u) {
        return 1u;
    }
    /* A halfword is 2 bytes: 1 step under the word-address convention, 2 under the
     * window byte-offset convention. */
    return 2u / cpu->nd100_bytes_per_unit;
}

/**
 * Write a word to ND-100 I/O processor memory space
 *
 * @param cpu        CPU structure containing bridge configuration
 * @param nd100_addr ND-100 physical word address (24-bit, 0x000000-0xFFFFFF)
 * @param data       Halfword value to write to ND-100 memory
 *
 * Address Translation:
 * - ND-100 uses word addressing (address x 2 = byte offset)
 * - ND-500 uses byte addressing (32-bit)
 * - Translation: physical_addr = nd100_memory_offset + (nd100_addr x 2)
 * - Default offset: 0x40000 (maps ND-100 space into ND-500 physical RAM)
 *
 * Write Operation:
 * - Translates ND-100 word address to physical byte address
 * - Writes 16-bit value to physical memory
 * - Big-endian byte order (same for both ND-100 and ND-500)
 *
 * Important Notes:
 * - **NO WIOM INSTRUCTION EXISTS** in ND-500 architecture
 * - Writing from ND-500 to ND-100 is done via 5MPM shared memory only
 * - This function is for emulator internal use (e.g., test fixtures)
 * - In real hardware, ND-500 -> ND-100 communication uses 5MPM at 0x80000000
 *
 * Reference: E:\Dev\Ronny\NDInsight\SINTRAN\Emulator\ND100Bridge.md
 *            Line 570: "NO WIOM instruction documented in ND-500 Reference Manual"
 */
void nd500_write_nd100_word(Nd500Cpu* cpu, uint32_t nd100_addr, uint16_t data) {
    if (!cpu || !cpu->machine) {
        printf("[ERROR] ND-100 Bridge: Invalid CPU/machine pointer\n");
        return;
    }

    /* Validate ND-100 address range (24-bit physical: 0x000000-0xFFFFFF) */
    if (nd100_addr > 0xFFFFFF) {
        printf("[ERROR] ND-100 Bridge: Address 0x%08X exceeds ND-100 physical range (max 0xFFFFFF)\n",
               nd100_addr);
        return;
    }

    /* Translate ND-100 operand to a host byte address - same mapping as the read. */
    uint32_t physical_addr = nd500_cpu_map_nd100_to_physical(cpu, nd100_addr);

    /* The exact inverse of nd500_read_nd100_word, and physical for the same reason
     * (see the note there): an MMU-translated write would miss the MPM window on the
     * octobus. Big-endian halfword pair. */
    nd500_bus_write8(cpu->machine, physical_addr, (uint8_t)(data >> 8));
    nd500_bus_write8(cpu->machine, physical_addr + 1u, (uint8_t)(data & 0xFFu));
}



/* Public wrapper so other translation units (e.g. Ret.c's bogus-domain-return
 * diagnostic) can dump the recent-PC ring. */
void nd500_dump_pc_ring(const char* tag) { nd500_dump_stop_ring(tag); }
