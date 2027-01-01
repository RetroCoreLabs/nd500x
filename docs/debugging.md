# Debugging

Stop inside an ND-500 program and look, from the terminal window or from VS Code. Back to [the front page](../README.md).

## In the terminal window

```bash
./build/bin/nd500x --debug
```

It has memory inspection, disassembly and step-through execution; breakpoints and watchpoints (at an address, on memory read, write or change, and on registers);
conditional breakpoints, instruction tracing, performance profiling and call stack tracking.

The interactive debugger supports 60+ commands for memory inspection, disassembly, execution control, breakpoints, watchpoints, MMU control, MON call debugging, and more.

**For complete command reference, see [`DEBUGGER_COMMAND_REFERENCE.md`](DEBUGGER_COMMAND_REFERENCE.md)**

### Quick reference

| Category | Commands |
|----------|----------|
| **Memory** | `m`, `mp`, `m!`, `msym` |
| **Disassembly** | `d`, `dis`, `dsym` |
| **Execution** | `step`/`s`, `run`, `stop`, `continue`/`c`, `status` |
| **Registers** | `regs`, `set` |
| **Loading** | `load`, `loaddom`, `loadmap`, `loadsrc` |
| **Symbols** | `symb`, `goto`, `segments` |
| **Breakpoints** | `bp` (set/list/del/enable/disable/cond/source) |
| **Watchpoints** | `wp` (set/list/del/enable/disable/reg) |
| **Display Options** | `show trace/memtrace/ea/hex/demangle/source/profile/trap/mmu` |
| **Profiling** | `profile show/reset` |
| **Call Stack** | `backtrace`/`bt`, `stackframe`/`sf` |
| **MMU Control** | `mmu`, `showmmu`, `phyladr`, `showcap`, `showpages`, `memmap`, `listpst`, `listpcb`, `dumppt` |
| **Domains** | `domain`, `unload`, `domverify` |
| **MON Calls** | `mon log/status/list/info/break` |
| **Utility** | `help`, `history`, `clear-traps`, `q`/`quit` |

### Tab completion and history

- **Tab completion**: Context-aware command and subcommand completion
- **Command history**: Arrow keys, persistent storage in `~/.nd500x_history`
- **History shortcuts**: `!!` (last), `!nnn` (by number), `!string` (search)

### Example session

```
$ ./build/bin/nd500x --debug
[00000000] loaddom /path/to/program.dom
PC set to start address: 0x08000004

[08000004] bp 0x08001000
Breakpoint 0 set at 0x08001000

[08000004] run
running...
Stopped: Breakpoint at 0x08001000

[08001000] regs
PC=08001000 FLAGS=00000000
I1/W1=00000000 ...

[08001000] show trace on
show trace: on

[08001000] step 5
0x08001000 C3 08 02 D4 47 00  call  $134403143,$0
...
Stepped 5 instructions

[08001006] q
```

### Numbers

Typed numbers are decimal or octal unless they say otherwise: write `0x1F` or `1FH` for hexadecimal and `15D` for decimal. `set radix hex` makes hexadecimal
the rule for what you type and what you see.

### A program that asks for the time

`--debug` has no clock for the processor, so a C program from the NC compiler stops once at the start with `GetTimeUsed (114B)`. Type `continue`.

## From VS Code or another editor

The emulator includes a Debug Adapter Protocol server, so it can be debugged
from VS Code or any other DAP client instead of (or alongside) the CLI REPL.

**Default port: 4500** (the sibling nd100x emulator uses 4711, so both can
run at the same time).

Start the server:

```bash
# Headless: load a DOM and serve DAP until the client disconnects.
# The CPU stays stopped until the client sends continue.
./build/bin/nd500x --dom program.dom --dap          # port 4500
./build/bin/nd500x --dom program.dom --dap 4600     # explicit port

# Or from the interactive REPL (DAP runs alongside the CLI):
./build/bin/nd500x --debug
nd500> dap
```

What the client gets:

* **Execution control**: continue, step, pause, stopped events with reasons
  (`breakpoint`, `data breakpoint`, `step`, `pause`, `exception` for CPU traps)
* **Instruction breakpoints** and source breakpoints (when symbol/source maps
  are loaded), sharing the same engine as the CLI `bp` command
* **Data breakpoints**: memory read/write/readWrite watchpoints on virtual
  (MMU-translated) or physical addresses, plus break-on-change register
  watches for PC, I1-I4, L, B, R
* **The full ND-500 register block as variables**, mirroring the CLI `regs`
  report: Core (PC, FLAGS, ST1/ST2, PDZSCKO flag string), Integer I1-I4,
  Float A1-A4/E1-E4 with computed D1-D4 doubles, Addressing L/B/R, Special
  TOS/LL/HL/THA, MMU/Domain CED/CAD/PS/PSTP/DITBASE, and Trap Control
  OTE/CTE/MTE/TEMM - all writable via setVariable (except computed values)
* **Memory read/write** (base64 per the DAP spec) with `phys:`, `dspace:`
  and `ispace:` address-space prefixes; debugger access never triggers
  watchpoints
* **Disassembly**, expression evaluation (registers, symbols, literals),
  symbol listing, and console I/O (send keyboard input to the running
  program, receive its output as DAP output events)

Documentation:

* [DAP_INTEGRATION.md](DAP_INTEGRATION.md) - architecture, address
  spaces, dataId contract, scopes, build notes
* [DAP_COMMAND_TEST_MATRIX.md](DAP_COMMAND_TEST_MATRIX.md) - every
  supported command with usage variants and live test results
* [DAP_BUG_REPORTS.md](DAP_BUG_REPORTS.md) - behaviour reports
  from client sessions

Unit tests for the adapter run as part of `ctest` (test name `dap_adapter`).
Building without DAP: `make without-dap`.
