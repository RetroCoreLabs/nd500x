# ND500X documentation

What each document is for, so there is an obvious place to look and an obvious
place to put something new.

Every document gives its evidence: byte offsets, file and line, a manual page, or an address in
SINTRAN III. Plans and working notes are not kept here.

---

## Using the emulator

| Document | Covers |
|---|---|
| [get-started.md](get-started.md) | The first hour: NDIX, and the SINTRAN compilers. |
| [user-guide.md](user-guide.md) | NDIX, the SINTRAN prompt, telnet, the settings file. |
| [reference.md](reference.md) | Start options, the trace file, the a.out format. |
| [debugging.md](debugging.md) | The debugger in short, and VS Code. |
| [web-debugger.md](web-debugger.md) | The debugger in a web page. |
| [building.md](building.md), [development.md](development.md) | Building it, and working on it. |
| [how-it-works.md](how-it-works.md) | The parts of the emulator. |
| [DEBUGGER_COMMAND_REFERENCE.md](DEBUGGER_COMMAND_REFERENCE.md) | Every interactive debugger command, the `.map` source-map format, debugging recipes, and manual verification procedures. The main reference. |
| [DAP_INTEGRATION.md](DAP_INTEGRATION.md) | Running the DAP server on port 4500 and attaching VS Code or another DAP client. |
| [DAP_COMMAND_TEST_MATRIX.md](DAP_COMMAND_TEST_MATRIX.md) | Every DAP command the adapter supports, with its test result. |
| [INIT_SCRIPT_FORMAT.md](INIT_SCRIPT_FORMAT.md) | The debugger-command script format used to set up state before a run. |
| [SINTRAN-SHELL-SPEC.md](SINTRAN-SHELL-SPEC.md) | The SINTRAN shell (`--monitor`): what SINTRAN III does, the command set, and the C compile+link+run workflow. |
| [PATH_CONVENTIONS.md](PATH_CONVENTIONS.md) | Why no tracked file names a path on a particular machine, and the two forms that are allowed. |

## The CPU

| Document | Covers |
|---|---|
| [instruction-reference/](instruction-reference/) | Per-category functional reference (13 files), built by tracing the ND-5000 microcode and cross-checking the printed manual. Disagreements between the two are called out per instruction. **The highest-confidence instruction documentation here.** |
| [instructions/](instructions/) | Per-instruction reference, 241 of each. The `yaml/*.yaml` are generated from `instructions.json` by `generate_yaml_instructions.py` and can be regenerated freely. The `asm/*.md` are **written by hand from the manual** - there is no generator for them, and there must not be one. The scaffolder that produced the original empty skeletons was deleted for overwriting them. |
| [ND-500-TRAPS.md](ND-500-TRAPS.md) | The 64 status bits and the 40 defined trap conditions, by category. |
| [ND500_PACKED_BCD.md](ND500_PACKED_BCD.md) | Packed BCD format and the decimal instructions (manual chapter 17). |
| [CONFORMANCE-CORPUS.md](CONFORMANCE-CORPUS.md) | The ND500 Conformance Corpus `test/nd500-conformance.json`: what a case can assert, the trap bit map, the coverage gate, how trap cases are justified. |

## Vendor manuals

The primary sources. Everything else defers to these.

| Document | Covers |
|---|---|
| ND-05.009.4 EN ND-500 Reference Manual.md | The ND-500 CPU. Cited by every file in `instruction-reference/`. |
| ND-60.113.02 EN Assembler Reference Manual.md | The assembler, including the data-type specifiers. |
| ND-860289-2-EN ND Linker User Guide and Reference Manual.md | The ND Linker and the NRF object format. |

## SINTRAN, MON calls and the vendor toolchain

| Document | Covers |
|---|---|
| [NC_INTERACTIVE_COMMANDS.md](NC_INTERACTIVE_COMMANDS.md) | How the C compiler NC (A06) talks to the terminal, and its commands. |
| [CONVERT_DOMAIN_FORMAT_AND_USAGE.md](CONVERT_DOMAIN_FORMAT_AND_USAGE.md) | Old vs new domain format, and converting PSEG/DSEG to `:DOM`. |
| [VTM-FILE-FORMAT.md](VTM-FILE-FORMAT.md) | Byte-level format of the SINTRAN VTM terminal-table file. |

An open of a file name with no user in it tries the own directory first and then `(SYSTEM)`. SINTRAN's
own name resolver does this (GFILI); ndmonlib's `mon_translate_path_lookup` does the same.

## NDIX (BSD on the ND-5000)

| Document | Covers |
|---|---|
| [NDIX_FECALL_MON600_SPEC.md](NDIX_FECALL_MON600_SPEC.md) | The front-end call interface implemented as MON 600, which backs the kernel's disk, console and init I/O. |
