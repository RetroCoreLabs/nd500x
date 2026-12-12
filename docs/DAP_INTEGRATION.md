# DAP (Debug Adapter Protocol) integration in nd500x

**Full path of this document:** `docs/DAP_INTEGRATION.md`

nd500x has a working DAP server so the emulator can be driven from VS Code or
any DAP client (including the dap-debugger MCP server). The integration
mirrors the sibling nd100x emulator.

**Default port: 4500** (nd100x uses 4711; the ND-500 emulator uses 4500 so
both can run side by side).

## Starting the server

```
# Headless: load a DOM and serve DAP until the client disconnects
./build/bin/nd500x --dom program.dom --dap          # port 4500
./build/bin/nd500x --dom program.dom --dap 4600     # explicit port

# From the interactive REPL
./build/bin/nd500x --debug
nd500> dap          # port 4500
nd500> dap 4600     # explicit port
```

With `--dap` the CPU does not start running until the client sends
`continue` (or `launch` without `stopAtEntry`).

## One of several programs

A process with several programs makes each known by a number. The client chooses with the attach argument
`programContext` (a number). Without it: the program attached to now, or the only one; with several the attach is
refused and an output event lists them. nd500x itself has one, number 1.

## A dump of an ended program

`nd500x --dump FILE [--dap PORT]` reads an ND-500 dump into a fresh machine and serves it (port 4500 when none is given).
After attach the `stopped` event has the reason `exception` and the stop text. Stack, scopes, variables, evaluate, memory
reads and disassembly work; memory that is not in the dump cannot be read. Launch, continue, the steps, pause, restart,
setVariable, writeMemory and consoleWrite are refused with a sentence, breakpoints are answered `verified: false`
with it, and the capabilities do not offer them. Test: `test/dump_dap.py`, `test/test_dap_dump.c`.

## Architecture

| Piece | Full path |
|---|---|
| DAP adapter (all command callbacks) | `src/debugger/dap_adapter.c` |
| Protocol library (vendored submodule) | `external/libdap/` |
| Breakpoint/watchpoint engine (shared with CLI) | `src/machine/breakpoints.c` |
| Register-name table (shared with CLI `set`) | `src/machine/debug_api.c` |
| Unit tests | `test/test_dap_adapter.c` |

- libdap owns the TCP transport, JSON parsing and response serialization.
  The adapter only implements `static int cmd_xxx(DAPServer*)` callbacks that
  read parsed arguments from `server->current_command.context.<cmd>` and
  write results back into the same struct.
- The DAP server runs on its own pthread pumping `dap_server_run()` every
  10 ms. Callbacks never execute the CPU; continue/step ask the machine
  run-thread to run (`nd500_dbg_run`) or perform one synchronous step.
- Stop reporting: the CPU sets `m->run_flag = 0` and `m->stop_reason` when a
  breakpoint, watchpoint or trap hits (`src/cpu/cpu.c`, `src/machine/io.c`).
  The `DAP_CHECK_CPU_EVENTS` hook polls this every server loop iteration and
  sends the DAP `stopped` event (reasons: `breakpoint`, `data breakpoint`,
  `step`, `pause`, `exception`).
- Breakpoints and watchpoints go into the same `BreakpointManager`
  (`m->bp_mgr`) that the CLI `bp`/`wp` commands use. The adapter tracks which
  entries it created so DAP replace-all semantics never remove CLI-created
  breakpoints.
- Debugger memory access uses `nd500_dbg_mem_read_raw`/`write_raw`, which
  bypass the bus layer so DAP reads and writes never trigger watchpoints.
- When no DAP server has been started there is no additional per-instruction
  cost: no thread exists and the only hot-path checks (breakpoint manager
  consults) predate the DAP work.

## Address spaces

Memory references accept the nd100x prefixes:

- `phys:` / `P:` - raw physical address
- `dspace:` / `D:` (and no prefix) - virtual address, translated through the
  data page tables when the MMU is enabled
- `ispace:` / `I:` - virtual address, translated through the program page
  tables

Translation happens page by page (2 KB ND-500 pages) via
`nd500_mmu_translate`. Translations from the DAP thread never leave a CPU
trap pending (any trap raised by a debugger-initiated translation is
cleared immediately).

## Data breakpoints (watchpoints)

`dataBreakpointInfo` resolves a symbol or address expression and returns a
`dataId` of the form:

```
V:0xADDRESS:LENGTH    virtual address (translated via MMU at set time)
P:0xADDRESS:LENGTH    physical address (used as-is)
```

`setDataBreakpoints` parses the dataId and calls `wp_add()` with
`WP_TYPE_READ` and/or `WP_TYPE_WRITE` (accessType `readWrite` creates both).
The watchpoint engine observes physical bus addresses, so virtual watch
addresses are translated when the watchpoint is set.

## Registers as variables

Eight scopes mirror the CLI `regs` command's sections (the canonical ND-500
register report):

- **Core** (1001): PC, FLAGS, ST1, ST2, plus the Flags ASCII summary
  (PDZSCKO, uppercase=set) with the individual flags nested under it
- **Integer Registers** (1002): I1-I4 (W/H/BY/BI aliases in the description)
- **Float Registers** (1003): A1-A4, E1-E4, plus computed read-only D1-D4
  (64-bit E:A converted to IEEE754)
- **Addressing** (1004): L, B, R
- **Special** (1005): TOS, LL, HL, THA
- **MMU / Domain** (1200): CED, CAD, PS, PSTP, DITBASE
- **Trap Control** (1006): OTE1/2, CTE1/2, MTE1/2, TEMM1/2
- **Status Flags** (1100): P, D, Z, S, C, K, O decoded from ST1

Register watchpoints (break on change) are available for PC, I1-I4, L, B, R
via `dataBreakpointInfo`/`setDataBreakpoints` with a register name (dataId
`R:<NAME>`) - the same engine the CLI `wp reg <name>` uses, now checked in
the CPU step loop.

`setVariable` writes registers by name; `evaluate` accepts a register name,
a symbol, or a numeric literal. The name-to-storage mapping lives in one
table in `src/machine/debug_api.c`
(`nd500_dbg_reg_set_by_name` etc.), shared with the CLI `set` command.

## Console I/O (custom commands, nd100x convention)

- `consoleEnable` switches the SINTRAN MON console to the captured queue
  implementation; program output is then streamed to the client as DAP
  `output` events (category `stdout`).
- `consoleWrite` queues keyboard input. Backslash escapes `\r`, `\n`, `\t`,
  `\\` are translated; `hex:` input mode sends raw bytes.

## Building and testing

```
make                    # DAP built automatically when external/libdap exists
make without-dap        # SKIP_LIBDAP=ON, adapter compiled out
cd build && ctest       # includes the dap_adapter unit test
./build/bin/test_dap_adapter    # run the adapter unit tests directly
```

The unit tests (`test/test_dap_adapter.c`) drive the registered callbacks
through a transport-less `DAPServer` via `nd500_dap_bind()` and verify
machine-side effects (BreakpointManager contents, memory, registers).

End-to-end testing was done with the dap-debugger MCP client against
`nc-a06.dom`: instruction breakpoints, stopped events, stepping, pause,
register/memory inspection, virtual/physical reads, data breakpoints,
register watchpoints and console I/O, including catching the known NC
compiler crash at PC=0x08023EA4 (protection violation, wild pointer in a
heap linked list) as a live `stopped` event with reason `exception`.

The complete per-command test matrix (usage variants and results) is in
`docs/DAP_COMMAND_TEST_MATRIX.md`. Behaviour bug
reports from client-side sessions go to
`docs/DAP_BUG_REPORTS.md`.

## DAP on a domain started from the shell (`--monitor --dap`)

Moved here 2026-12-12 from the hand-over note of 2026-08-11 (deleted).

A domain typed at the `@` prompt is stepped by the shell's own run loop (today in
`src/mon/nd500_run.c`), not by `nd500_dbg_run()`'s background `run_thread`. Three things
make the DAP server work with it:

- **The CPU lock** (`src/machine/machine.c`): `nd500_cpu_lock()`/`unlock()` is a
  recursive mutex held by whoever advances the CPU and taken by the DAP adapter around
  every callback that touches registers, MMU state or memory (`DAP_CMD_LOCKED` in
  `src/debugger/dap_adapter.c`). `nd500_cpu_lock_suspend()`/`resume(n)` drop and restore
  EVERY level this thread holds - needed because a 317B UECOM run loop sits inside the
  outer one; releasing one level would leave a DAP read waiting for as long as the guest
  waits at a prompt. `nd500_cpu_lock_yield()` = suspend, `sched_yield()`, resume: run
  loops call it every 4K instructions (dropping the lock alone is not enough, the same
  thread takes it back before the waiter runs). They suspend the lock around any wait for
  console input. All of these are no-ops under `__EMSCRIPTEN__`.
- **The external-driver flag**: while a shell run loop owns the CPU,
  `nd500_cpu_set_external_driver()` is set, and `nd500_dbg_run()` only raises `run_flag`
  instead of starting `run_thread` - otherwise a DAP continue would start a second thread
  stepping the same CPU.
- **Parking at a stop**: a breakpoint clears `run_flag`, which a run loop would read as
  "program ended". On a breakpoint or watchpoint stop the shell parks
  (`shell_park_for_debugger()` in `src/frontend/nd500x/nd500x_shell.c`): it releases the
  lock and polls `run_flag` every 10 ms until a DAP continue. ESCAPE still gets out. With
  no DAP client attached the run ends as before, so a stray breakpoint cannot hang the
  `@` prompt.

`--monitor --dap` used to start no shell at all (the headless wait loop came first); the
wait loop is now `if (!debug && !monitor_mode)`.

Checked 2026-08-11 with `LINKAGE-LOAD-H02` under user `FLOPPY-USER`:
`./build/bin/nd500x --monitor --user FLOPPY-USER --sintran-root <root> --dap 4717`, input
from a file kept open with `tail -f` (a closed stdin ends the guest's input wait). PC
parked at the `Nll:` prompt 0xB001CAF3; `ispace:0xB0000DD1` reads instruction bytes
while the plain (data space) read of the same address gives zeros - separate I and D
space, correct; a breakpoint at 0xB0000649 stops and the domain stays alive.

Limits: a DAP step while a shell loop is parked steps the CPU from the DAP thread (safe
under the lock, but two mechanisms drive the CPU); the park polls rather than waits on a
condition variable; any new path that steps the CPU itself must set the external-driver
flag too.
