/*
 * STO (Stack Overflow) status-bit tests for the heap/stack instructions.
 *
 * Guards the ND-500 Reference Manual rule (traps section):
 *   "The STO status bit is set/reset for each ENTS, ENTSN, ENTB, INIT,
 *    ENTM and GETB instruction."
 *
 * The bug this catches: the emulator used to SET STO on heap exhaustion but
 * never RESET it on success, so the bit went stale after the first overflow.
 * It also used to "auto-initialize" the heap from STAH/ENDH on exhaustion
 * (forbidden by section 3.3), handing out overlapping blocks - the root
 * cause of the NC compiler's "no rewrite" corruption. GETB must instead
 * raise STO so the program's own trap handler extends the heap.
 *
 * GETB is tested directly (self-contained: it only needs TOS -> heap vars).
 */

#include <stdio.h>
#include <string.h>
#include "../src/cpu/cpu_protos.h"
/* nd500_read_memory_32 / nd500_write_memory_32 are declared here. GCC 11 let
 * the implicit declarations pass with a warning; GCC 14 and later reject them. */
#include "../src/cpu/instruction_helpers.h"
#include "../src/machine/machine_protos.h"

extern void nd500_instr_Getb(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi);
extern void nd500_instr_Entb(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi);
extern void nd500_instr_Ents(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi);
extern void nd500_instr_Init(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi);
extern void nd500_instr_Entm(Nd500Cpu* cpu, const Nd500FetchedInstruction* fi);

static int tests_passed = 0;
static int tests_failed = 0;
#define CHECK(cond, name) do { \
    if (cond) { printf("  PASS: %s\n", name); tests_passed++; } \
    else      { printf("  FAIL: %s\n", name); tests_failed++; } \
} while (0)

/* Heap layout (section 3.3, Figure 4), pointed to by TOS:
 *   +0            MAXL
 *   +4            STAH   (reserved for the trap handler; GETB must not touch)
 *   +8            ENDH   (reserved for the trap handler; GETB must not touch)
 *   +12 + 4*k     FLOG[k]  freelist head for 2^k-word elements (0 = empty)
 * A freelist element's first word is the link to the next element (0 = end).
 */
#define HEAP_VARS   0x1000u
#define MAXL_OFF    0
#define STAH_OFF    4
#define ENDH_OFF    8
#define FLOG(k)     (HEAP_VARS + 12u + 4u * (k))

/* Build a fetched GETB instruction: Wn := GETB <log_size constant>. */
static Nd500FetchedInstruction make_getb(uint8_t target_reg, uint8_t log_size) {
    Nd500FetchedInstruction fi;
    memset(&fi, 0, sizeof(fi));
    fi.address = 0x2000;
    fi.opcode = 0xFDA0;              /* GETB (value not used by the handler) */
    fi.operand_count = 1;
    fi.target_register = target_reg; /* 1..4 -> W1..W4 */
    fi.data_type = ND500_DTYPE_BYTE;
    fi.operands[0].mode = ND500_ADDR_CONSTANT_SHORT;  /* short constant 0..31 */
    fi.operands[0].address_code = log_size & 0x3F;
    return fi;
}

/* Build a fetched INIT/ENTM with its three operands in W1, W2, W3:
 * bottom of stack, stack demand main, total stack demand. */
static Nd500FetchedInstruction make_three_reg(uint32_t opcode) {
    Nd500FetchedInstruction fi;
    memset(&fi, 0, sizeof(fi));
    fi.address = 0x2000;
    fi.opcode = opcode;
    fi.operand_count = 3;
    for (int i = 0; i < 3; i++) {
        fi.operands[i].mode = ND500_ADDR_REGISTER;
        fi.operands[i].reg = (uint8_t)(i + 1);
    }
    return fi;
}

static void reset_cpu(Nd500Cpu* cpu) {
    cpu->ST1 = 0;
    cpu->ST2 = 0;
    nd500_trap_clear();
    cpu->instr_aborted = 0;     /* as nd500_cpu_step does before every instruction */
    cpu->TOS = HEAP_VARS;
    cpu->I[0] = cpu->I[1] = cpu->I[2] = cpu->I[3] = 0xEEEEEEEE;  /* poison */
}

int main(void) {
    printf("STO status-bit tests (heap/stack instructions)\n");

    Nd500Machine m;
    Nd500Cpu cpu;
    nd500_machine_init(&m, 0x100000);   /* 1 MB */
    nd500_cpu_init(&cpu, &m);
    nd500_cpu_reset(&cpu);

    /* ---- Test 1: successful GETB clears a pre-set STO bit ---------------- */
    printf("\nTest 1: successful GETB resets STO\n");
    reset_cpu(&cpu);
    /* MAXL=4; put one 2^2 element (address 0x8000) on FLOG[2], link=0 (end) */
    nd500_write_memory_32(&cpu, HEAP_VARS + MAXL_OFF, 4);
    nd500_write_memory_32(&cpu, FLOG(2), 0x8000);
    nd500_write_memory_32(&cpu, 0x8000, 0);           /* element.next = end */
    cpu.ST1 |= (uint32_t)TRAP_STO;                  /* stale bit from an earlier overflow */
    {
        Nd500FetchedInstruction fi = make_getb(1, 2);
        nd500_instr_Getb(&cpu, &fi);
    }
    CHECK(cpu.I[0] == 0x8000, "GETB returned the freelist element in W1");
    CHECK(nd500_read_memory_32(&cpu, FLOG(2)) == 0, "FLOG[2] unlinked (now empty)");
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) == 0, "STO reset on successful allocation");

    /* ---- Test 2: exhaustion sets STO and leaves state untouched --------- */
    printf("\nTest 2: GETB exhaustion sets STO, no allocation, STAH/ENDH untouched\n");
    reset_cpu(&cpu);
    nd500_write_memory_32(&cpu, HEAP_VARS + MAXL_OFF, 4);
    nd500_write_memory_32(&cpu, HEAP_VARS + STAH_OFF, 0x9000);  /* must NOT be consulted */
    nd500_write_memory_32(&cpu, HEAP_VARS + ENDH_OFF, 0xA000);
    for (int k = 0; k <= 4; k++) nd500_write_memory_32(&cpu, FLOG(k), 0);  /* all empty */
    {
        Nd500FetchedInstruction fi = make_getb(2, 2);
        nd500_instr_Getb(&cpu, &fi);
    }
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) != 0, "STO set on exhaustion");
    CHECK(cpu.I[1] == 0xEEEEEEEE, "W2 left unchanged on exhaustion (no phantom block)");
    CHECK(nd500_read_memory_32(&cpu, FLOG(2)) == 0,
          "freelist not re-seeded from STAH/ENDH (section 3.3)");

    /* ---- Test 3: requested size > MAXL sets STO ------------------------- */
    printf("\nTest 3: GETB with log_size > MAXL sets STO\n");
    reset_cpu(&cpu);
    nd500_write_memory_32(&cpu, HEAP_VARS + MAXL_OFF, 3);
    {
        Nd500FetchedInstruction fi = make_getb(3, 5);  /* 5 > MAXL 3 */
        nd500_instr_Getb(&cpu, &fi);
    }
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) != 0, "STO set when log_size exceeds MAXL");

    /* ---- Test 4: split a larger element, upper half returned to freelist  */
    printf("\nTest 4: GETB splits a larger element and resets STO\n");
    reset_cpu(&cpu);
    nd500_write_memory_32(&cpu, HEAP_VARS + MAXL_OFF, 4);
    /* Only a 2^3 element available at 0x8000; request 2^2 -> split once. */
    nd500_write_memory_32(&cpu, FLOG(3), 0x8000);
    nd500_write_memory_32(&cpu, 0x8000, 0);
    cpu.ST1 |= (uint32_t)TRAP_STO;
    {
        Nd500FetchedInstruction fi = make_getb(4, 2);
        nd500_instr_Getb(&cpu, &fi);
    }
    /* Lower half (0x8000) returned; upper half at 0x8000 + 2^2 words*4 = +16 */
    CHECK(cpu.I[3] == 0x8000, "GETB returned lower half of the split element");
    CHECK(nd500_read_memory_32(&cpu, FLOG(2)) == 0x8000 + (1u << 2) * 4u,
          "upper half placed on FLOG[2]");
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) == 0, "STO reset after successful split");

    /* ---- Test 5: ENTB allocates a heap frame and resets STO ------------- */
    printf("\nTest 5: ENTB builds a heap-block frame and resets STO\n");
    reset_cpu(&cpu);
    nd500_write_memory_32(&cpu, HEAP_VARS + MAXL_OFF, 4);
    nd500_write_memory_32(&cpu, FLOG(3), 0x8000);   /* one 2^3 (32-byte) block */
    nd500_write_memory_32(&cpu, 0x8000, 0);
    /* Old frame at 0x7000 with SP=0x7050 (ENTB inherits SP from it) */
    cpu.B = 0x7000;
    nd500_write_memory_32(&cpu, 0x7000 + 8, 0x7050);
    /* Pending CALL state that ENTB consumes */
    cpu.pending_call_return_address = 0x1234;
    cpu.pending_call_arg_count = 2;
    cpu.pending_call_arg_addresses[0] = 0xAAAA;
    cpu.pending_call_arg_addresses[1] = 0xBBBB;
    cpu.ST1 |= (uint32_t)TRAP_STO;
    {
        Nd500FetchedInstruction fi = make_getb(0, 3);  /* log_size=3; no target reg */
        nd500_instr_Entb(&cpu, &fi);
    }
    CHECK(cpu.B == 0x8000, "ENTB set B to the allocated block");
    CHECK(cpu.L == 0x1234, "ENTB copied return address to L");
    CHECK(nd500_read_memory_32(&cpu, 0x8000 + 0) == 0x7000, "frame PREVB = old B");
    CHECK(nd500_read_memory_32(&cpu, 0x8000 + 4) == 0x1234, "frame RETA = return addr");
    CHECK(nd500_read_memory_32(&cpu, 0x8000 + 8) == 0x7050, "frame SP inherited from old frame");
    CHECK(nd500_read_memory_32(&cpu, 0x8000 + 12) == 3, "frame AUX/LOG = log size");
    CHECK(nd500_read_memory_32(&cpu, 0x8000 + 16) == 2, "frame N = argument count");
    CHECK(nd500_read_memory_32(&cpu, 0x8000 + 20) == 0xAAAA, "frame ARG1 = first arg address");
    CHECK(cpu.pending_call_return_address == 0, "pending call state cleared");
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) == 0, "STO reset on successful ENTB");

    /* ---- Test 6: ENTB on an exhausted heap sets STO and does not enter --- */
    printf("\nTest 6: ENTB heap exhaustion sets STO, frame not entered\n");
    reset_cpu(&cpu);
    nd500_write_memory_32(&cpu, HEAP_VARS + MAXL_OFF, 4);
    for (int k = 0; k <= 4; k++) nd500_write_memory_32(&cpu, FLOG(k), 0);
    cpu.B = 0x7000;
    cpu.pending_call_return_address = 0x1234;
    cpu.pending_call_arg_count = 0;
    {
        Nd500FetchedInstruction fi = make_getb(0, 3);
        nd500_instr_Entb(&cpu, &fi);
    }
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) != 0, "STO set on ENTB heap exhaustion");
    CHECK(cpu.B == 0x7000, "B unchanged when ENTB cannot allocate");
    CHECK(cpu.pending_call_return_address == 0x1234, "pending call state left intact on failure");

    /* ---- Test 7: ENTS past TOS with STO NOT enabled builds the frame ------
     * CONT-STORE-10611 002421B-002425B: the overflow test sets the STO status bit
     * and, when TE bit 27 is zero, goes on to 002425B and builds the frame like
     * any other ENTS. The emulator used to return without a frame, leaving B the
     * caller's, so a program recursing past its stack looped for ever. */
    printf("\nTest 7: ENTS overflow, STO not enabled: frame built, STO set\n");
    reset_cpu(&cpu);
    cpu.OTE1 = cpu.OTE2 = cpu.MTE1 = cpu.MTE2 = 0;
    cpu.L = 0;
    cpu.TOS = 0x7100;
    cpu.B = 0x7000;
    nd500_write_memory_32(&cpu, 0x7000 + 8, 0x70F4);   /* old B.SP = new B */
    cpu.pending_call_return_address = 0x1234;
    cpu.pending_call_arg_count = 1;
    cpu.pending_call_arg_addresses[0] = 0xAAAA;
    {
        Nd500FetchedInstruction fi = make_getb(0, 28);  /* ENTS #34B: 0x70F4+28 >= TOS */
        nd500_instr_Ents(&cpu, &fi);
    }
    CHECK(cpu.B == 0x70F4, "ENTS set B to the new frame past TOS");
    CHECK(cpu.L == 0x1234, "ENTS loaded L with the return address");
    CHECK(nd500_read_memory_32(&cpu, 0x70F4 + 0) == 0x7000, "frame PREVB = old B");
    CHECK(nd500_read_memory_32(&cpu, 0x70F4 + 8) == 0x70F4 + 28, "frame SP = new B + demand");
    CHECK(nd500_read_memory_32(&cpu, 0x70F4 + 20) == 0xAAAA, "frame ARG1 written");
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) != 0, "STO status bit set");
    CHECK(cpu.pending_call_return_address == 0, "pending call state consumed");

    /* ---- Test 8: ENTS past TOS with STO enabled writes nothing ------------
     * 002424B jumps to the trap entry 000627B before any frame word is written. */
    printf("\nTest 8: ENTS overflow, STO enabled: no frame\n");
    reset_cpu(&cpu);
    cpu.OTE1 = (uint32_t)TRAP_STO;
    cpu.TOS = 0x7100;
    cpu.B = 0x7000;
    nd500_write_memory_32(&cpu, 0x7000 + 8, 0x70F4);
    nd500_write_memory_32(&cpu, 0x70F4, 0x5555);
    cpu.pending_call_return_address = 0x1234;
    cpu.pending_call_arg_count = 0;
    {
        Nd500FetchedInstruction fi = make_getb(0, 28);
        nd500_instr_Ents(&cpu, &fi);
    }
    CHECK(cpu.B == 0x7000, "B unchanged when STO is enabled");
    CHECK(nd500_read_memory_32(&cpu, 0x70F4) == 0x5555, "no frame word written");
    cpu.OTE1 = 0;
    nd500_trap_clear();

    /* ---- Test 9: INIT with main >= total, STO NOT enabled -----------------
     * CONT-STORE-10611 INIT body 012604B-012614B calls the check at 002362B-002365B:
     * bottom+main >= bottom+total sets the STO status bit and, when TE bit 27 is
     * zero, returns and the stack is built. The emulator used to return without
     * building anything. */
    printf("\nTest 9: INIT overflow, STO not enabled: stack built, STO set\n");
    reset_cpu(&cpu);
    cpu.OTE1 = cpu.OTE2 = cpu.MTE1 = cpu.MTE2 = 0;
    cpu.B = 0x7000;
    cpu.L = 0x9999;
    cpu.I[0] = 0x6000; cpu.I[1] = 0x200; cpu.I[2] = 0x100;   /* main > total */
    nd500_write_memory_32(&cpu, 0x6000 + 0, 0x5555);
    nd500_write_memory_32(&cpu, 0x6000 + 4, 0x5555);
    {
        Nd500FetchedInstruction fi = make_three_reg(0x00DC);
        nd500_instr_Init(&cpu, &fi);
    }
    CHECK(cpu.B == 0x6000, "INIT set B to bottom of stack");
    CHECK(cpu.TOS == 0x6100, "INIT set TOS = bottom + total");
    CHECK(cpu.L == 0, "INIT cleared L");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 0) == 0, "B.PREVB = 0");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 4) == 0, "B.RETA = 0");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 8) == 0x6200, "B.SP = bottom + main");
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) != 0, "STO status bit set");

    /* ---- Test 10: INIT with main >= total, STO enabled: nothing written ---- */
    printf("\nTest 10: INIT overflow, STO enabled: nothing written\n");
    reset_cpu(&cpu);
    cpu.OTE1 = (uint32_t)TRAP_STO;
    cpu.B = 0x7000;
    cpu.TOS = 0x7100;
    cpu.I[0] = 0x6000; cpu.I[1] = 0x100; cpu.I[2] = 0x100;   /* main == total */
    nd500_write_memory_32(&cpu, 0x6000 + 8, 0x5555);
    {
        Nd500FetchedInstruction fi = make_three_reg(0x00DC);
        nd500_instr_Init(&cpu, &fi);
    }
    CHECK(cpu.B == 0x7000, "B unchanged when STO is enabled");
    CHECK(cpu.TOS == 0x7100, "TOS unchanged when STO is enabled");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 8) == 0x5555, "no stack word written");
    cpu.OTE1 = 0;
    nd500_trap_clear();

    /* ---- Test 11: ENTM with main >= total, STO NOT enabled ----------------
     * ENTM body 002367B-002402B calls the same check (JSR at 002372B) before the
     * old-TOS save; with STO not enabled it carries on and builds the new stack. */
    printf("\nTest 11: ENTM overflow, STO not enabled: frame built, STO set\n");
    reset_cpu(&cpu);
    cpu.OTE1 = cpu.OTE2 = cpu.MTE1 = cpu.MTE2 = 0;
    cpu.TOS = 0x7100;
    cpu.B = 0x7000;
    nd500_write_memory_32(&cpu, 0x7000 + 8, 0x7050);          /* old B.SP */
    cpu.pending_call_return_address = 0x1234;
    cpu.pending_call_arg_count = 1;
    cpu.pending_call_arg_addresses[0] = 0xAAAA;
    cpu.I[0] = 0x6000; cpu.I[1] = 0x200; cpu.I[2] = 0x100;
    {
        Nd500FetchedInstruction fi = make_three_reg(0x00DF);
        nd500_instr_Entm(&cpu, &fi);
    }
    CHECK(cpu.B == 0x6000, "ENTM set B to bottom of stack");
    CHECK(cpu.TOS == 0x6100, "ENTM set TOS = bottom + total");
    CHECK(cpu.L == 0x1234, "ENTM loaded L with the return address");
    CHECK(nd500_read_memory_32(&cpu, 0x7050) == 0x7100, "old TOS saved at old B.SP");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 0) == 0x7000, "frame PREVB = old B");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 8) == 0x6200, "frame SP = bottom + main");
    CHECK(nd500_read_memory_32(&cpu, 0x6000 + 20) == 0xAAAA, "frame ARG1 written");
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) != 0, "STO status bit set");
    CHECK(cpu.pending_call_return_address == 0, "pending call state consumed");

    /* ---- Test 12: ENTM with main >= total, STO enabled: nothing written --- */
    printf("\nTest 12: ENTM overflow, STO enabled: nothing written\n");
    reset_cpu(&cpu);
    cpu.OTE1 = (uint32_t)TRAP_STO;
    cpu.TOS = 0x7100;
    cpu.B = 0x7000;
    nd500_write_memory_32(&cpu, 0x7000 + 8, 0x7050);
    nd500_write_memory_32(&cpu, 0x7050, 0x5555);
    nd500_write_memory_32(&cpu, 0x6000, 0x5555);
    cpu.pending_call_return_address = 0x1234;
    cpu.pending_call_arg_count = 0;
    cpu.I[0] = 0x6000; cpu.I[1] = 0x100; cpu.I[2] = 0x100;
    {
        Nd500FetchedInstruction fi = make_three_reg(0x00DF);
        nd500_instr_Entm(&cpu, &fi);
    }
    CHECK(cpu.B == 0x7000, "B unchanged when STO is enabled");
    CHECK(cpu.TOS == 0x7100, "TOS unchanged when STO is enabled");
    CHECK(nd500_read_memory_32(&cpu, 0x7050) == 0x5555, "old TOS not saved");
    CHECK(nd500_read_memory_32(&cpu, 0x6000) == 0x5555, "no frame word written");
    cpu.OTE1 = 0;
    nd500_trap_clear();

    /* ---- Test 13: ENTM compares the 32-bit SUMS, not the demands ----------
     * 002362B compares AM#32 = bottom+main with AL#30 = bottom+total. With
     * bottom+total wrapping past 2^32, main < total is still an overflow. */
    printf("\nTest 13: ENTM overflow from 32-bit wrap of bottom + total\n");
    reset_cpu(&cpu);
    cpu.OTE1 = cpu.OTE2 = cpu.MTE1 = cpu.MTE2 = 0;
    cpu.TOS = 0x7100;
    cpu.B = 0x7000;
    nd500_write_memory_32(&cpu, 0x7000 + 8, 0x7050);
    cpu.pending_call_return_address = 0x1234;
    cpu.pending_call_arg_count = 0;
    cpu.I[0] = 0x6000; cpu.I[1] = 0x100; cpu.I[2] = 0xFFFFB000u;  /* 0x6000+total wraps to 0x1000 */
    {
        Nd500FetchedInstruction fi = make_three_reg(0x00DF);
        nd500_instr_Entm(&cpu, &fi);
    }
    CHECK((cpu.ST1 & (uint32_t)TRAP_STO) != 0, "STO set: bottom+main >= wrapped bottom+total");
    CHECK(cpu.B == 0x6000, "frame still built with STO not enabled");

    nd500_machine_free(&m);
    printf("\nPassed: %d\nFailed: %d\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
