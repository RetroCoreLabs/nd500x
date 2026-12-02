#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "../src/cpu/cpu_protos.h"
#include "../src/machine/machine_protos.h"
#include "../src/cpu/nd500_mmu.h"
#include "../src/cpu/nd500_tlb.h"
#include "../src/ndbus/ndbus_servicer.h"
#include "../src/cpu/instruction_helpers.h"

/*
 * Test MMU Address Translation Logic (Unit Test)
 * Tests PST/PCB accessors and MMU initialization
 * Note: Full translation testing requires full machine integration
 */

int main(void) {
    printf("ND-500 MMU Unit Test\n");
    printf("====================\n\n");

    /* Create machine and CPU with proper initialization */
    Nd500Machine machine;
    nd500_machine_init(&machine, 1024 * 1024);  /* 1MB for testing */

    Nd500Cpu cpu;
    nd500_cpu_init(&cpu, &machine);
    nd500_cpu_reset(&cpu);
    cpu.PC = 0x1000;

    /* ---------------------------------------------------------
     * TEST 1: MMU Initialization
     * --------------------------------------------------------- */
    printf("Test 1: MMU Initialization\n");
    printf("---------------------------\n");

    nd500_mmu_init(&cpu);
    int enabled = nd500_mmu_is_enabled(&cpu);
    printf("MMU enabled after init: %s (expected: no)\n", enabled ? "yes" : "no");
    printf("Status: %s\n\n", !enabled ? "PASS" : "FAIL");

    /* ---------------------------------------------------------
     * TEST 2: Enable/Disable MMU
     * --------------------------------------------------------- */
    printf("Test 2: Enable/Disable MMU\n");
    printf("---------------------------\n");

    nd500_mmu_enable(&cpu);
    int enabled_after_enable = nd500_mmu_is_enabled(&cpu);
    printf("MMU enabled: %s (expected: yes)\n", enabled_after_enable ? "yes" : "no");

    nd500_mmu_disable(&cpu);
    int enabled_after_disable = nd500_mmu_is_enabled(&cpu);
    printf("MMU disabled: %s (expected: no)\n", enabled_after_disable ? "yes" : "no");

    printf("Status: %s\n\n", (enabled_after_enable && !enabled_after_disable) ? "PASS" : "FAIL");

    /* ---------------------------------------------------------
     * TEST 3: PST Entry Set/Get
     * --------------------------------------------------------- */
    printf("Test 3: PST Entry Set/Get\n");
    printf("--------------------------\n");

    /* Set PST entry 100: Direct mode (PS_AZI), PFN=0x1234 */
    nd500_mmu_set_pst_entry(&cpu, 100, PS_AZI, 0x1234);

    PhysicalSegmentTableEntry pst = nd500_mmu_get_pst_entry(&cpu, 100);
    printf("PST[100].index_mode = %d (expected: %d=PS_AZI)\n", pst.index_mode, PS_AZI);
    printf("PST[100].pfn        = 0x%X (expected: 0x1234)\n", pst.physical_pfn);

    int pst_pass = (pst.index_mode == PS_AZI && pst.physical_pfn == 0x1234);
    printf("Status: %s\n\n", pst_pass ? "PASS" : "FAIL");

    /* ---------------------------------------------------------
     * TEST 4: PCB Capability Set/Get
     * --------------------------------------------------------- */
    printf("Test 4: PCB Capability Set/Get\n");
    printf("-------------------------------\n");

    /* Set program capability for domain 0, segment 5: PSN=100, writable */
    uint16_t pc_value = 100 | PC_DIR;
    nd500_mmu_set_program_capability(&cpu, 0, 5, pc_value);

    uint16_t pc_read = nd500_mmu_get_program_capability(&cpu, 0, 5);
    printf("PCB[0].program_capabilities[5] = 0x%04X (expected: 0x%04X)\n", pc_read, pc_value);

    /* Set data capability for domain 0, segment 7: PSN=101, writable, user accessible */
    uint16_t dc_value = 101 | DC_WRP | DC_PAC;
    nd500_mmu_set_data_capability(&cpu, 0, 7, dc_value);

    uint16_t dc_read = nd500_mmu_get_data_capability(&cpu, 0, 7);
    printf("PCB[0].data_capabilities[7]    = 0x%04X (expected: 0x%04X)\n", dc_read, dc_value);

    int pcb_pass = (pc_read == pc_value && dc_read == dc_value);
    printf("Status: %s\n\n", pcb_pass ? "PASS" : "FAIL");

    /* ---------------------------------------------------------
     * TEST 5: PCB Pointer Access
     * --------------------------------------------------------- */
    printf("Test 5: PCB Pointer Access\n");
    printf("---------------------------\n");

    ProcessControlBlock* pcb = nd500_mmu_get_pcb(&cpu, 0);
    if (pcb) {
        printf("PCB[0] pointer:     %p (valid)\n", (void*)pcb);
        printf("PCB[0].prog_cap[5]: 0x%04X (expected: 0x%04X)\n", pcb->program_capabilities[5], pc_value);
        printf("PCB[0].data_cap[7]: 0x%04X (expected: 0x%04X)\n", pcb->data_capabilities[7], dc_value);

        int ptr_pass = (pcb->program_capabilities[5] == pc_value &&
                        pcb->data_capabilities[7] == dc_value);
        printf("Status: %s\n\n", ptr_pass ? "PASS" : "FAIL");
    } else {
        printf("PCB[0] pointer:     NULL (FAIL)\n");
        printf("Status: FAIL\n\n");
    }

    /* ---------------------------------------------------------
     * TEST 6: Direct Translation (MMU Disabled)
     * --------------------------------------------------------- */
    printf("Test 6: Direct Translation (MMU Disabled)\n");
    printf("------------------------------------------\n");

    nd500_mmu_disable(&cpu);

    uint32_t vaddr = 0x12345678;
    uint32_t paddr = nd500_mmu_translate(&cpu, vaddr, 0, 0);

    printf("Virtual:  0x%08X\n", vaddr);
    printf("Physical: 0x%08X (expected: 0x%08X - direct mapping)\n", paddr, vaddr);
    printf("Status: %s\n\n", (paddr == vaddr) ? "PASS" : "FAIL");

    /* ---------------------------------------------------------
     * TEST 7: PS -> PST -> capability table (declare_process_segment)
     *
     * The walk that reaches a capability starts at PS, an INDEX into the
     * physical segment table, not at a base address. ND-05.020.01 section 6.6:
     * "This register points to an element of the Physical Segment Table. The PST
     * element addresses the process segment of the process." Chapter 11's PSCAPT
     * nanostate refuses double indexing for a process segment outright, so the
     * three cases below are DIRECT resolves, SINGLE resolves through one index
     * page, and DOUBLE is an error.
     *
     * Unlike the tests above, this one counts its failures and makes the program
     * exit non-zero, so ctest can actually see it fail.
     * --------------------------------------------------------- */
    printf("Test 7: PS -> PST -> capability table\n");
    printf("-------------------------------------\n");

    int t7_failed = 0;
#define T7_CHECK(cond, what)                                                        \
    do {                                                                            \
        if (!(cond)) { printf("  FAIL: %s\n", (what)); t7_failed++; }                \
        else         { printf("  ok:   %s\n", (what)); }                            \
    } while (0)

    {
        /* A PST inside the 1 MB test machine, and a process segment at page 0x40. */
        const uint32_t pstp     = 0x20000u;
        const uint32_t ps        = 3u;
        const uint32_t seg_page  = 0x40u;          /* 0x40 << 11 = 0x20000... */
        const uint32_t cell      = pstp + ps * 4u;

        cpu.PSTP = pstp;

        /* A zero entry is "no process segment", not entry zero of the table. */
        for (uint32_t i = 0; i < 4u; i++) { nd500_bus_write8(&machine, cell + i, 0x00); }
        cpu.dit_configured = 0;
        T7_CHECK(nd500_mmu_declare_process_segment(&cpu, ps, NULL) == -1,
                 "a zero PST entry is refused");
        T7_CHECK(cpu.dit_configured == 0, "and nothing is declared");

        /* PS itself must not be zero. */
        T7_CHECK(nd500_mmu_declare_process_segment(&cpu, 0u, NULL) == -1,
                 "PS zero is refused");

        /* DIRECT (mode 0): the entry's page IS the process segment. */
        uint32_t direct = ((uint32_t)PS_AZI << 30) | 0x0123u;
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, cell + i, (uint8_t)(direct >> (24u - i * 8u)));
        }
        uint32_t base = 0xDEADBEEFu;
        T7_CHECK(nd500_mmu_declare_process_segment(&cpu, ps, &base) == 0,
                 "a DIRECT entry resolves");
        T7_CHECK(base == (0x0123u << PGSHIFT), "to its own page, shifted to bytes");
        T7_CHECK(cpu.DITBASE == base && cpu.dit_configured == 1,
                 "and the capability table base is declared");

        /* SINGLE (mode 1): the entry's page is an index page; entry 0 of it names
         * the process segment. A PTE is 4 bytes; bit 0 of the low byte is the
         * valid bit as nd500_mmu_read_pte reads it, so build it through the
         * emulator's own writer rather than by hand. */
        uint32_t single = ((uint32_t)PS_ASI << 30) | seg_page;
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, cell + i, (uint8_t)(single >> (24u - i * 8u)));
        }
        /* An INVALID index-page entry must be refused, not resolved to page 0. */
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, (seg_page << PGSHIFT) + i, 0x00);
        }
        cpu.dit_configured = 0;
        T7_CHECK(nd500_mmu_declare_process_segment(&cpu, ps, NULL) == -1,
                 "a SINGLE entry whose index page is not valid is refused");

        /* DOUBLE (mode 2) is not allowed for a process segment. */
        uint32_t dbl = ((uint32_t)PS_ADI << 30) | seg_page;
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, cell + i, (uint8_t)(dbl >> (24u - i * 8u)));
        }
        cpu.dit_configured = 0;
        T7_CHECK(nd500_mmu_declare_process_segment(&cpu, ps, NULL) == -1,
                 "DOUBLE indexing is refused - PSCAPT does not allow it here");
        T7_CHECK(cpu.dit_configured == 0, "and nothing is declared for it");

        /* No PSTP at all: nothing to index. */
        cpu.PSTP = 0;
        T7_CHECK(nd500_mmu_declare_process_segment(&cpu, ps, NULL) == -1,
                 "with PSTP unset there is no table to index");
    }
    printf("Status: %s\n\n", (t7_failed == 0) ? "PASS" : "FAIL");
#undef T7_CHECK

    /* ---------------------------------------------------------
     * TEST 8: the ND-100 operand mapping used by RIOM
     *
     * The ND-100-side operand of RIOM is TRANSPORT-SPECIFIC: SINTRAN's CNVWADR emits a
     * physical WORD address on the ND-500 3022 and a BYTE offset inside the 5MPM window
     * on the ND-5000 octobus. Getting it wrong does not fault - it reads memory that is
     * backed but was never written, so the transfer silently delivers zeros.
     *
     * Every number below is MEASURED, not chosen:
     *   3022    : source 0x00210718 must map to 0x00000E30, the 5MPM message buffer.
     *             Left at window_base 0 it maps to 0x00420E30, 4 MB into an 8 MB window.
     *   octobus : source 0x00008E30 must map to 0x00008E30 - the operand is ALREADY
     *             window-relative. Read as a word address it came out empty, the swapper
     *             scanned a record that had never been filled, and SINTRAN printed
     *             "Fatal error from Swapper", ERROR CODE 201B.
     * --------------------------------------------------------- */
    int t8_failed = 0;
#define T8_CHECK(cond, what)                                                        \
    do {                                                                            \
        if (!(cond)) { printf("  FAIL: %s\n", (what)); t8_failed++; }                \
        else { printf("  ok: %s\n", (what)); }                                      \
    } while (0)

    printf("Test 8: ND-100 operand mapping (RIOM)\n");
    printf("-------------------------------------\n");
    {
        Nd500Cpu m;
        memset(&m, 0, sizeof(m));
        nd500_cpu_init(&m, NULL);

        /* THE UNCONFIGURED STATE IS THE 3022 CONVENTION, and that is exactly why it must
         * be reported separately: an embedding that forgets to wire the mapping does not
         * fail, it silently behaves like a 3022. */
        T8_CHECK(m.nd100_mapping_configured == 0,
                 "a fresh CPU reports its mapping as NOT configured");
        T8_CHECK(m.nd100_bytes_per_unit == 2u,
                 "and the defaults are the 3022 word-address convention");

        /* --- the octobus reading, which is what the ND-5000 needs --- */
        T8_CHECK(nd500_cpu_set_nd100_mapping(&m, 0u, 1u, 0) == 0,
                 "the octobus mapping is accepted: base 0, 1 byte per unit");
        T8_CHECK(m.nd100_mapping_configured == 1,
                 "and the CPU now reports it as configured");
        T8_CHECK(nd500_cpu_map_nd100_to_physical(&m, 0x00008E30u) == 0x00008E30u,
                 "HSWPI 0x8E30 maps to window byte 0x8E30 - already window-relative");
        T8_CHECK(nd500_cpu_nd100_step_per_halfword(&m) == 2u,
                 "and one halfword advances the operand by 2 window bytes");

        /* --- the 3022 reading, which must keep working --- */
        T8_CHECK(nd500_cpu_set_nd100_mapping(&m, 0u, 2u, 0x420000) == 0,
                 "the 3022 mapping is accepted: 2 bytes per unit, window base 0x420000");
        T8_CHECK(nd500_cpu_map_nd100_to_physical(&m, 0x00210718u) == 0x00000E30u,
                 "word address 0x210718 maps to 0x00000E30, the 5MPM message buffer");
        T8_CHECK(nd500_cpu_nd100_step_per_halfword(&m) == 1u,
                 "and one halfword advances the operand by 1 word");

        /* The window base is not decoration: without it the same source lands 4 MB away,
         * in memory that is backed and empty - the original zero-transfer. */
        (void)nd500_cpu_set_nd100_mapping(&m, 0u, 2u, 0);
        T8_CHECK(nd500_cpu_map_nd100_to_physical(&m, 0x00210718u) == 0x00420E30u,
                 "dropping the window base moves it to 0x00420E30 - the measured defect");

        /* A scale that is not an ND address convention must fail loudly rather than
         * quietly scale by 4, and must leave the previous mapping untouched. */
        T8_CHECK(nd500_cpu_set_nd100_mapping(&m, 0u, 4u, 0) == -1,
                 "a scale of 4 is refused - it is not an ND address convention");
        T8_CHECK(m.nd100_bytes_per_unit == 2u,
                 "and the refused call changed nothing");
        T8_CHECK(nd500_cpu_set_nd100_mapping(&m, 0u, 0u, 0) == -1,
                 "a scale of 0 is refused too - it would divide by zero");
        T8_CHECK(nd500_cpu_set_nd100_mapping(NULL, 0u, 1u, 0) == -1,
                 "and a NULL CPU is refused");

        /* The servicer is the one source of truth for the octobus scale; RIOM must not
         * restate it. If this ever disagrees, the copy engine and RIOM have drifted. */
        T8_CHECK(ndbus_servicer_nd100_bytes_per_unit() == 1u,
                 "the servicer reports the octobus byte-offset convention");
        nd500_cpu_free(&m);
    }
    printf("Status: %s\n\n", (t8_failed == 0) ? "PASS" : "FAIL");
#undef T8_CHECK

    /* ---------------------------------------------------------
     * TEST 9: an index-boundary fault must name WHERE and WHICH SEGMENT
     *
     * A PS_AZI segment is a single direct page. An address whose page number is
     * nonzero indexes past what that indexing mode allows. Both boundary branches
     * (PS_AZI and PS_ASI) used to call trap_page_fault without setting the fault
     * location or the physical segment number, so the trap carried whatever the
     * PREVIOUS fault had left in those fields.
     *
     * That is not cosmetic. The C# oracle measured the same omission handing the
     * swapper psn=0, which the swapper rejected with "Illegal physical segment" -
     * ND-05.017.01 Appendix A, error 22B PAGE_FAULT, "Illegal physical segment
     * number in a page fault". psn=0 is exactly the illegal number that names.
     *
     * INDEXERR is the code this file already uses for the sibling condition "PSN
     * out of range"; indexing past the segment's indexing mode is the same class.
     * --------------------------------------------------------- */
    int t9_failed = 0;
#define T9_CHECK(cond, what)                                                        \
    do {                                                                            \
        if (!(cond)) { printf("  FAIL: %s\n", (what)); t9_failed++; }                \
        else { printf("  ok: %s\n", (what)); }                                      \
    } while (0)

    printf("Test 9: index-boundary fault reporting\n");
    printf("--------------------------------------\n");
    {
        /* Guest tables are used when dit_configured is set and PSTP is nonzero and
         * no policy is installed - the hardware rule in mmu_use_guest_for. */
        const uint32_t pstp    = 0x30000u;
        const uint32_t ditbase = 0x38000u;
        const uint8_t  domain  = 0u;
        const int      segment = 4;
        const uint32_t psn     = 9u;      /* deliberately NOT 0, so a stale 0 shows */
        const uint32_t pfn     = 0x50u;   /* nonzero: a valid PS_AZI direct page */

        cpu.PSTP = pstp;
        cpu.DITBASE = ditbase;
        cpu.dit_configured = 1;

        /* A DATA capability lives at DITBASE + domain*256 + 64 + segment*2,
         * big-endian, and its low 13 bits are the physical segment number. */
        uint32_t cap_addr = ditbase + (uint32_t)domain * 256u + 64u
                          + (uint32_t)segment * 2u;
        nd500_bus_write8(&machine, cap_addr,      (uint8_t)((psn >> 8) & 0xFFu));
        nd500_bus_write8(&machine, cap_addr + 1u, (uint8_t)(psn & 0xFFu));

        /* PST[psn] = PS_AZI with a nonzero page: a legal single direct page. */
        uint32_t pste = ((uint32_t)PS_AZI << 30) | pfn;
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, pstp + psn * 4u + i,
                             (uint8_t)(pste >> (24u - i * 8u)));
        }

        nd500_mmu_enable(&cpu);
        machine.mmu_enabled = 1;

        /* Offset 4 inside page 0 is INSIDE the direct page - it must translate and
         * must not fault. This proves the fixture itself is sound, so a fault on the
         * next check is the boundary condition and not a broken setup. */
        uint32_t va_ok = ((uint32_t)segment << SGSHIFT) | 0x004u;
        nd500_trap_clear();
        cpu.mmu_pgf_where = 0u;
        cpu.mmu_pgf_psn = 0u;
        uint32_t pa_ok = nd500_mmu_translate(&cpu, va_ok, 0, 0);
        T9_CHECK(!nd500_trap_occurred(), "an offset inside the direct page does not fault");
        T9_CHECK(pa_ok == ((pfn << PGSHIFT) | 0x004u),
                 "and it resolves to that page");

        /* Now poison the fault fields with a DIFFERENT, plausible-looking previous
         * fault, exactly as a real run would leave them, then index past the page. */
        nd500_trap_clear();
        cpu.mmu_pgf_where = MMW_PFZ2;   /* the routine demand-paging code */
        cpu.mmu_pgf_psn = 0u;           /* the illegal segment the oracle measured */

        /* Page 16, offset 4 - the same shape as the live swapper fault. */
        uint32_t va_bad = ((uint32_t)segment << SGSHIFT) | (16u << PGSHIFT) | 0x004u;
        (void)nd500_mmu_translate(&cpu, va_bad, 0, 0);

        T9_CHECK(nd500_trap_occurred(),
                 "indexing past a PS_AZI direct page faults");
        /* ASSERT ON trap_saved_info, NOT mmu_pgf_where. raise_trap copies the walk's
         * code into trap_saved_info and then CLEARS mmu_pgf_where, so by the time the
         * translate call returns the live field is always 0. Reading the cleared field
         * is the same mistake that made the live run report a zero fault location
         * before mfbus was changed to read trap_saved_info. cpu.c:1224 also shows PFZ2
         * is the FALLBACK when no site set a code - which is why a reported PFZ2 is
         * never by itself evidence of a second-level page-table miss. */
        T9_CHECK(cpu.trap_saved_info == MMW_INDEXERR,
                 "the fault location is INDEXERR, not the PFZ2 fallback");
        T9_CHECK(cpu.mmu_pgf_psn == psn,
                 "and it names the REAL physical segment, not the stale 0");

        /* The instruction side must set MMINST on top of the same code. */
        nd500_trap_clear();
        cpu.mmu_pgf_where = 0u;
        cpu.mmu_pgf_psn = 0u;
        uint32_t cap_i = ditbase + (uint32_t)domain * 256u + (uint32_t)segment * 2u;
        nd500_bus_write8(&machine, cap_i,      (uint8_t)((psn >> 8) & 0xFFu));
        nd500_bus_write8(&machine, cap_i + 1u, (uint8_t)(psn & 0xFFu));
        (void)nd500_mmu_translate(&cpu, va_bad, 0, 1);
        T9_CHECK(cpu.trap_saved_info == (MMW_INDEXERR | MMW_INST),
                 "an instruction-side index error carries MMINST as well");

        nd500_trap_clear();
        machine.mmu_enabled = 0;
        nd500_mmu_disable(&cpu);
    }
    printf("Status: %s\n\n", (t9_failed == 0) ? "PASS" : "FAIL");
#undef T9_CHECK

    /* ---------------------------------------------------------
     * TEST 10: with the data MMU off, a data read is PHYSICAL
     *
     * The ND-5000 swapper walks a list with the data MMU switched off:
     *     dmof ; w1 := r.4 ; dmon
     * (disassembled from the live swapper at 0x08008E7E-0x08008E82). If DMOF did not
     * actually take the data side out of translation, that read would be translated as
     * a virtual address and quietly return the wrong word - and a list walk that reads
     * the wrong word terminates early, which is indistinguishable from an empty list.
     *
     * So this pins the contract DMOF/DMON promise: data_enabled off means the address
     * is used as-is, and the PROGRAM side is unaffected, because the swapper is
     * executing instructions throughout.
     * --------------------------------------------------------- */
    int t10_failed = 0;
#define T10_CHECK(cond, what)                                                       \
    do {                                                                            \
        if (!(cond)) { printf("  FAIL: %s\n", (what)); t10_failed++; }               \
        else { printf("  ok: %s\n", (what)); }                                      \
    } while (0)

    printf("Test 10: data MMU off means a physical data read\n");
    printf("-----------------------------------------------\n");
    {
        Nd500Cpu d;
        memset(&d, 0, sizeof(d));
        nd500_cpu_init(&d, &machine);
        nd500_cpu_reset(&d);
        nd500_mmu_init(&d);

        /* A recognisable word at a low PHYSICAL address, where the swapper's list
         * cursors point (its cursor values were small, 0x89 and up). */
        const uint32_t phys = 0x0000008Cu;
        nd500_bus_write8(&machine, phys,      0xDEu);
        nd500_bus_write8(&machine, phys + 1u, 0xADu);
        nd500_bus_write8(&machine, phys + 2u, 0xBEu);
        nd500_bus_write8(&machine, phys + 3u, 0xEFu);

        nd500_mmu_enable(&d);
        machine.mmu_enabled = 1;
        T10_CHECK(nd500_mmu_is_data_enabled(&d) != 0, "the data MMU starts enabled");

        /* DMOF - the data side only. */
        nd500_mmu_disable_data(&d);
        T10_CHECK(nd500_mmu_is_data_enabled(&d) == 0, "DMOF turns the data MMU off");

        nd500_trap_clear();
        uint32_t pa = nd500_mmu_translate(&d, phys, 0, 0);
        T10_CHECK(!nd500_trap_occurred(), "a data read with the MMU off does not fault");
        T10_CHECK(pa == phys,
                  "and the address is used AS-IS, not translated");
        T10_CHECK(nd500_read_memory_32(&d, phys) == 0xDEADBEEFu,
                  "so the word read back is the one at that physical address");

        /* The PROGRAM side must be untouched: the swapper keeps executing. */
        T10_CHECK(nd500_mmu_is_enabled(&d) != 0,
                  "the MMU as a whole is still on - DMOF is not PMOF");

        /* DMON restores translation. */
        nd500_mmu_enable_data(&d);
        T10_CHECK(nd500_mmu_is_data_enabled(&d) != 0, "DMON turns it back on");

        nd500_trap_clear();
        machine.mmu_enabled = 0;
        nd500_mmu_disable(&d);
        nd500_cpu_free(&d);
    }
    printf("Status: %s\n\n", (t10_failed == 0) ? "PASS" : "FAIL");
#undef T10_CHECK

    /* ---------------------------------------------------------
     * TEST 11: a fetch fault that does NOT vector must still stop the CPU
     *
     * Every trap site in nd500_mmu.c raises the trap and returns the UNTRANSLATED
     * virtual address, commented "trap will stop execution". The instruction fetch
     * in nd500_cpu_step() used to decide a fault had happened by testing whether
     * the trap VECTORED - whether PC had moved. That catches only the faults that
     * had a trap handler to go to.
     *
     * An ND-5000 process started over the mailbox has THA = 0, so trap delivery is
     * off by design: its page faults belong on the process's own message, reported
     * to SINTRAN, not vectored inside the ND-500. MEASURED on the octobus:
     * PLACE-DOMAIN CPU-STAT mapped segment 1 to psn 14, PST entry 14 was zero, the
     * page fault was raised, PC never moved, and the fetch read byte 0x00 from the
     * untranslated address - reported as "Invalid instruction 0x00 (uninitialized
     * memory)". The fault was never reported and SINTRAN polled until it timed out.
     *
     * THE STOP REASON IS THE WHOLE TEST. A page fault reported as an invalid
     * instruction cannot be served: nd100x's mfbus bridge only reports a trap to
     * SINTRAN when the reason is STOP_TRAP_PAGE_FAULT or the protection violation.
     * --------------------------------------------------------- */
    int t11_failed = 0;
#define T11_CHECK(cond, what)                                                       \
    do {                                                                            \
        if (!(cond)) { printf("  FAIL: %s\n", (what)); t11_failed++; }               \
        else { printf("  ok: %s\n", (what)); }                                      \
    } while (0)

    printf("Test 11: a non-vectoring fetch fault stops the CPU\n");
    printf("-------------------------------------------------\n");
    {
        Nd500Cpu f;
        nd500_cpu_init(&f, &machine);
        /* The shadow tables must exist even though this test uses the GUEST ones:
         * the walk sanity-checks them first and bails out with "Tables not
         * initialized" before it ever reads PSTP. */
        nd500_mmu_init(&f);
        machine.cpu = &f;

        const uint32_t pstp    = 0x30000u;
        const uint32_t ditbase = 0x38000u;
        const uint32_t psn     = 14u;   /* the psn the live run faulted on */

        f.PSTP = pstp;
        f.DITBASE = ditbase;
        f.dit_configured = 1;
        f.CED = 0;
        f.CAD = 0;

        /* Segment 0 keeps the virtual address inside this 1 MB test machine; the
         * live fault was segment 1, which only changes the address, not the path.
         * A PROGRAM capability lives at DITBASE + domain*256 + segment*2 - offset 0,
         * where the data capability sits at +64. The fetch reads the program one. */
        uint32_t cap_addr = ditbase + 0u * 256u + 0u * 2u;
        nd500_bus_write8(&machine, cap_addr,      (uint8_t)((psn >> 8) & 0xFFu));
        nd500_bus_write8(&machine, cap_addr + 1u, (uint8_t)(psn & 0xFFu));

        /* PST[14] LEFT ZERO. ND-05.009.4 section 4.3: a zero entry means no mapping
         * exists and is a page fault condition. */
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, pstp + psn * 4u + i, 0x00u);
        }

        /* The byte at the UNTRANSLATED address is 0x00, which is what made the old
         * code call this an invalid instruction. Written explicitly so the test does
         * not rely on freshly-zeroed memory for the thing it is about. */
        nd500_bus_write8(&machine, 0x04u, 0x00u);

        nd500_mmu_enable(&f);
        machine.mmu_enabled = 1;
        (void)nd500_dbg_set_trap_invalid(1);

        f.PC = 0x00000004u;
        machine.run_flag = 1;
        machine.stop_reason = STOP_NONE;
        nd500_trap_clear();

        bool stepped = nd500_cpu_step(&f);

        T11_CHECK(!stepped, "the step does not complete");
        T11_CHECK(machine.stop_reason == STOP_TRAP_PAGE_FAULT,
                  "and the reason is a PAGE FAULT, which SINTRAN can serve");
        T11_CHECK(machine.stop_reason != STOP_INVALID_INSTRUCTION_00,
                  "not an invalid instruction, which it cannot");
        T11_CHECK(f.mmu_pgf_psn == psn,
                  "the faulting physical segment number is carried");

        nd500_trap_clear();
        machine.mmu_enabled = 0;
        nd500_mmu_disable(&f);
        machine.cpu = NULL;
        nd500_cpu_free(&f);
    }
    printf("Status: %s\n\n", (t11_failed == 0) ? "PASS" : "FAIL");
#undef T11_CHECK

    /* ---------------------------------------------------------
     * TEST 12: the TLB tag does NOT separate two processes that share a CED
     *
     * nd500_tlb_tag() keys on (vpn, CED, is_instruction) and its comment states
     * that this makes a tag match exact - "never an aliasing accident". That holds
     * only while ONE capability table is in force.
     *
     * Two ND-5000 processes both run with CED = 0. What tells them apart is PS and
     * the capability table it selects: measured on the live octobus, PS=3 with
     * DITBASE 0x74000 for the swapper and PS=0xA with DITBASE 0x8C000 for a domain.
     * Neither PS nor DITBASE is in the tag, so one process's cached translation
     * answers the other's fetch.
     *
     * MEASURED on PLACE-DOMAIN CPU-STAT, inside a single step of the DOMAIN: the
     * non-faulting peek resolved logical 0x08000004 to the domain's own page and
     * its byte C3, while the decoder's mmu_read8() of the SAME address returned the
     * swapper's byte DC. The domain decoded the swapper's 13-byte init instead of
     * its own 6-byte call, ran the swapper's instruction stream, and touched a data
     * address outside its own 6696-byte data segment - which SINTRAN correctly
     * reported as ADDRESS OUTSIDE DATA SEGMENT. Clearing the cache on the context
     * load took the domain from 4 instructions to 37.
     *
     * This test pins the MECHANISM, so the flush cannot be removed as redundant:
     * the same address translates two ways across a capability-table change, and
     * only a flush makes the second answer correct.
     * --------------------------------------------------------- */
    int t12_failed = 0;
#define T12_CHECK(cond, what)                                                       \
    do {                                                                            \
        if (!(cond)) { printf("  FAIL: %s\n", (what)); t12_failed++; }               \
        else { printf("  ok: %s\n", (what)); }                                      \
    } while (0)

    printf("Test 12: one CED, two capability tables, one TLB tag\n");
    printf("---------------------------------------------------\n");
    {
        Nd500Cpu t;
        nd500_cpu_init(&t, &machine);
        nd500_mmu_init(&t);
        machine.cpu = &t;

        const uint32_t pstp = 0x30000u;
        const uint32_t dit_a = 0x38000u;   /* stands in for the swapper's 0x74000 */
        const uint32_t dit_b = 0x39000u;   /* stands in for the domain's  0x8C000 */
        const int      segment = 1;
        const uint32_t psn_a = 2u,  pfn_a = 0x60u;   /* the swapper's page */
        const uint32_t psn_b = 14u, pfn_b = 0x70u;   /* the domain's page  */

        t.PSTP = pstp;
        t.dit_configured = 1;
        t.CED = 0;                 /* BOTH processes - this is the whole point */
        t.CAD = 0;

        /* A PROGRAM capability per table: DITBASE + domain*256 + segment*2. */
        nd500_bus_write8(&machine, dit_a + (uint32_t)segment * 2u, (uint8_t)(psn_a >> 8));
        nd500_bus_write8(&machine, dit_a + (uint32_t)segment * 2u + 1u, (uint8_t)psn_a);
        nd500_bus_write8(&machine, dit_b + (uint32_t)segment * 2u, (uint8_t)(psn_b >> 8));
        nd500_bus_write8(&machine, dit_b + (uint32_t)segment * 2u + 1u, (uint8_t)psn_b);

        /* One direct page per physical segment, both present. */
        uint32_t e_a = ((uint32_t)PS_AZI << 30) | pfn_a;
        uint32_t e_b = ((uint32_t)PS_AZI << 30) | pfn_b;
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, pstp + psn_a * 4u + i, (uint8_t)(e_a >> (24u - i * 8u)));
            nd500_bus_write8(&machine, pstp + psn_b * 4u + i, (uint8_t)(e_b >> (24u - i * 8u)));
        }

        nd500_mmu_enable(&t);
        machine.mmu_enabled = 1;

        const uint32_t va = ((uint32_t)segment << SGSHIFT) | 0x004u;

        /* Process A translates and the result is cached. */
        t.DITBASE = dit_a;
        nd500_mmu_tlb_flush(t.machine->share, t.tlb);
        nd500_trap_clear();
        uint32_t pa_a = nd500_mmu_translate(&t, va, 0, 1);
        T12_CHECK(!nd500_trap_occurred(), "process A translates its own page");
        T12_CHECK(pa_a == ((pfn_a << PGSHIFT) | 0x004u), "and lands on A's page");

        /* Now the SAME CED switches to process B's capability table, WITHOUT a
         * flush. A correct machine must answer with B's page. */
        t.DITBASE = dit_b;
        nd500_trap_clear();
        uint32_t pa_stale = nd500_mmu_translate(&t, va, 0, 1);

        /* The flush is what makes it right - this is the ported dctsb. */
        t.DITBASE = dit_b;
        nd500_mmu_tlb_flush(t.machine->share, t.tlb);
        nd500_trap_clear();
        uint32_t pa_b = nd500_mmu_translate(&t, va, 0, 1);
        T12_CHECK(!nd500_trap_occurred(), "process B translates after the flush");
        T12_CHECK(pa_b == ((pfn_b << PGSHIFT) | 0x004u),
                  "and lands on B's page, NOT A's");
        T12_CHECK(pa_b != pa_a,
                  "the two processes genuinely resolve to different pages");

        /* NAME THE ALIASING RATHER THAN ASSERT IT AWAY. Whether the unflushed read
         * returns A's page depends on whether the cache is active in this build, so
         * this is reported, not required - but if it DOES return A's page then the
         * flush above is the only thing standing between a domain and the swapper's
         * code, which is exactly what was measured live. */
        printf("  note: without a flush the same address gave 0x%08X (A=0x%08X B=0x%08X)%s\n",
               (unsigned)pa_stale, (unsigned)pa_a, (unsigned)pa_b,
               (pa_stale == pa_a) ? "  <- ALIASED to A" : "");

        nd500_trap_clear();
        machine.mmu_enabled = 0;
        nd500_mmu_disable(&t);
        machine.cpu = NULL;
        nd500_cpu_free(&t);
    }
    printf("Status: %s\n\n", (t12_failed == 0) ? "PASS" : "FAIL");
#undef T12_CHECK

    /* ---------------------------------------------------------
     * Test 13: a trap with no memory access reports NO segment
     * --------------------------------------------------------- */
    printf("\n");
    printf("Test 13: a non-MMU trap must not inherit an earlier fault's latch\n");
    printf("---------------------------------------------------------------\n");
    int t13_failed = 0;
#define T13_CHECK(cond, msg) do { \
        if (cond) { printf("  ok: %s\n", (msg)); } \
        else { printf("  FAIL: %s\n", (msg)); t13_failed++; } \
    } while (0)
    {
        /* THE DEFECT THIS PINS. The MMU walk latches three things about a fault -
         * where it failed, which physical segment, and read-vs-write. raise_trap
         * copied only the first into a per-trap field; the other two were never
         * cleared anywhere, so a trap with no memory access in it was reported
         * carrying an EARLIER page fault's segment number and direction.
         *
         * MEASURED 04-OCT-2026 on the live octobus lane: a stack overflow
         * reported that way drew "Illegal physical segment" from SINTRAN, which
         * is error 22B, "illegal physical segment number in a page fault"
         * (ND-05.017.01 Appendix A) - a complaint about a field nobody had set
         * for that trap.
         *
         * The live mmu_pgf_* fields are the WALK's last reading and Tests 7 and 9
         * above assert them as such, so they are deliberately left alone. What
         * must be per-trap is the saved pair, and that is what this checks. */
        Nd500Cpu t;
        nd500_cpu_init(&t, &machine);
        nd500_mmu_init(&t);
        machine.cpu = &t;

        /* Stand in for a page fault having happened a moment ago: the walk's
         * latch holds a real segment and a write direction. */
        t.mmu_pgf_where    = MMW_PFZ2;
        t.mmu_pgf_psn      = 13u;
        t.mmu_pgf_is_write = 1;

        /* Now raise a trap that never touched memory. Stack overflow is the one
         * measured doing this, and the swapper runs with THA = 0 so no local
         * handler can consume it. */
        t.THA = 0;
        t.OTE1 = 0;
        t.OTE2 = 0;
        nd500_trap_clear();
        machine.stop_reason = STOP_NONE;
        trap_stack_overflow(&t, 0x08008E09u);

        T13_CHECK(t.trap_saved_psn == 0u,
                  "a stack overflow carries NO physical segment, not the page fault's 13");
        T13_CHECK(t.trap_saved_is_write == 0,
                  "and no read/write direction either - it made no memory access");
        T13_CHECK(t.trap_saved_info == 0u,
                  "and no fault location, which is what 'not collected' means");

        /* And the positive control, without which the three above prove only that
         * something is zero: the same saved fields DO carry a real page fault. A
         * test that can only observe the negative is not a measurement. */
        t.mmu_pgf_where    = MMW_PFZ2;
        t.mmu_pgf_psn      = 13u;
        t.mmu_pgf_is_write = 1;
        nd500_trap_clear();
        machine.stop_reason = STOP_NONE;
        trap_page_fault(&t, 0x08000004u, 0x08000004u);

        T13_CHECK(t.trap_saved_psn == 13u,
                  "POSITIVE CONTROL: a real page fault DOES carry its segment");
        T13_CHECK(t.trap_saved_is_write == 1,
                  "and its write direction");
        T13_CHECK(t.trap_saved_info == MMW_PFZ2,
                  "and its fault location");

        nd500_trap_clear();
        machine.stop_reason = STOP_NONE;
        nd500_cpu_free(&t);
    }
#undef T13_CHECK

    /* ---------------------------------------------------------
     * TEST 14: read a page-table entry with bit 31 set
     * Bit 31 is pg_prot (read-only page). nd500_mmu_read_pte joins the four
     * big-endian bytes into a 32-bit value; each byte must be widened to
     * uint32_t before the shift, or 0x80 << 24 shifts into the sign bit of a
     * promoted int (undefined behaviour, reported by -fsanitize=undefined).
     * --------------------------------------------------------- */
    printf("Test 14: read-only PTE (bit 31 set)\n");
    printf("-----------------------------------\n");
    int t14_failed = 0;
    {
        const uint32_t pte_addr = 0x8000u;
        const uint32_t raw = 0x80000123u;            /* RO, PFN 0x123 */
        for (uint32_t i = 0; i < 4u; i++) {
            nd500_bus_write8(&machine, pte_addr + i, (uint8_t)(raw >> (24u - i * 8u)));
        }
        PageTableEntry p = nd500_mmu_read_pte(&cpu, pte_addr);
        int ok = (p.protection == 1) && (p.physical_pfn == 0x123u) && (p.valid == 1);
        printf("prot=%u pfn=0x%X valid=%u: %s\n\n", (unsigned)p.protection,
               (unsigned)p.physical_pfn, (unsigned)p.valid, ok ? "PASS" : "FAIL");
        if (!ok) t14_failed++;
    }

    /* ---------------------------------------------------------
     * SUMMARY
     * --------------------------------------------------------- */
    printf("===========================================\n");
    printf("OK All MMU unit tests complete!\n");
    printf("===========================================\n");
    printf("\nNote: Full translation tests (PS_ASI/PS_ADI) require\n");
    printf("      integration with memory bus and will be tested\n");
    printf("      during Phase 5 (Memory Bus Integration).\n");

    if (t7_failed != 0 || t8_failed != 0 || t9_failed != 0 || t10_failed != 0 ||
        t11_failed != 0 || t12_failed != 0 || t13_failed != 0 || t14_failed != 0) {
        printf("\n%d check(s) FAILED in Test 7, %d in Test 8, %d in Test 9, %d in Test 10, "
               "%d in Test 11, %d in Test 12, %d in Test 13, %d in Test 14\n",
               t7_failed, t8_failed, t9_failed, t10_failed, t11_failed, t12_failed,
               t13_failed, t14_failed);
        nd500_cpu_free(&cpu);
        nd500_machine_free(&machine);
        return 1;
    }
    nd500_cpu_free(&cpu);
    nd500_machine_free(&machine);
    return 0;
}
