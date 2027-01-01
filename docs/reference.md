# Options and formats

Every start option of nd500x, the trace file, the colours and the a.out format. Back to [the front page](../README.md).

## Start options

| Option | Description |
|--------|-------------|
| `--monitor` | Start the SINTRAN-flavoured shell (log in, run DOM programs by name) |
| `--telnet[=<port>] [<n>]` | Serve terminals over TCP/telnet (default port 5000): the SINTRAN shell, or with `--ndix` the first `<n>` terminals of the Unix |
| `--script <path>` | Feed shell commands from a file, then continue interactively (with `--monitor`) |
| `--config <path>` | Load settings from an ini file (else `./nd500x.ini` if present) |
| `--sintran-root <path>` | SINTRAN file-system root directory (default: current directory) |
| `--user <name>` | Current SINTRAN user (auto-logged-in by the shell) |
| `--ndix <disk-image>` | Start NDIX, the Unix, from a disk image |
| `--kernel <path>` | Another NDIX kernel than the one on the disk |
| `--extract <in> <out>` | Copy one file out of the NDIX disk image and exit |
| `--debug` | Start interactive debugger REPL |
| `--dap [port]` | Start DAP server for IDE debugging (default port 4500) |
| `-i <path>` | Load ND-500 a.out file at startup |
| `--aout <path>` | Load ND-500 a.out file at startup |
| `--dom <path>` | Load DOM file |
| `--pseg <path>`, `--dseg <path>` | Load a program part and a data part |
| `--mode <kernel\|user\|auto>` | Where those two parts go in memory |
| `--radix <decimal\|hex\|octal>` | How numbers are shown |
| `--dump <file>` | Look at the dump of an ended program with a debugger; nothing runs |
| `--dap-wait` | With `--dap`: run nothing until the debugger is ready |
| `--trap-trace <path>` | Write one line for each trap to a file |
| `--no-scratch-64` | Do not open the scratch file 64 by itself |
| `--args <string>` | Set command buffer (program arguments) |
| `--pc <addr>` | Override starting PC address |
| `--run` | Run program non-interactively (exit on MON 0B or error) |
| `--cpu <nd500\|nd5000>` | Which machine the processor is; a few instructions differ (default `nd500`, INI key `cpu`; NDIX always runs on an ND-5000) |
| `--max-steps <n>` | Maximum instructions to execute (default: unlimited) |
| `--fault-limit <n>` | Shell: end a program after n fatal traps in a row without progress (default 1000, 0: never; INI key `fault-limit`) |
| `--trace-file <path>` | Write instruction trace to file |
| `-ansi` | Force-enable ANSI color output (even when piped) |
| `-noansi` | Force-disable ANSI color output |
| `--disasm <len>` | Disassemble <len> bytes and exit |
| `--addr <addr>` | Start address for disassembly |
| `--hexdump <len>` | Hex dump <len> bytes and exit |
| `--help` | All options, with examples |

The settings file `nd500x.ini` has the same settings: see [Using nd500x](user-guide.md#the-settings-file).

## The trace file

Run a DOM program and capture instruction trace to a file:
```bash
./build/bin/nd500x --dom program.dom --run --trace-file trace.txt
./build/bin/nd500x --dom program.dom --run --max-steps 10000 --trace-file trace.txt
```

The test program does the same and can show numbers in another base:
```bash
./build/bin/test_dom_integration program.dom 10000 --trace-file trace.txt --radix hex
```

The trace file contains executed instructions with register state. MON calls (CALL to segment 31) are annotated with octal number and name:
```
0x08000004 C3 08 02 D4 47 00                   call         $0x802D447,$0x0                                 | I1[00000000] ... |
  -> L=0800000A
0x0802D447 9C                                  entd                                                         | I1[00000000] ...
0x0802D44F C3 F8 00 00 09 00                   call         $0xF8000009,$0x0                                | I1[00000000] ... | MON 11B [TIME/GetBasicTime]
0x0802D1CC C3 F8 00 00 1A 01 C4 08 01 D7 F8    call         $0xF800001A,$0x1,$0x801D7F8                     | I1[0801D89E] ... | MON 32B [MSG/OutMessage]
```

Trace format:

- **PC address** - Instruction location
- **Instruction bytes** - Up to 12 bytes on one line (includes CALL argument addresses)
- **Disassembly** - Mnemonic and operands (left-aligned, 60 chars wide)
- **Registers** - I1-I4, flags [PDZSCKO], B, L, R, TOS before execution
- **MON annotation** - For CALL $0xF8xxxxxx: `| MON nnnB [short/long]`
- **Register changes** - Line starting with `->` shows registers modified by instruction

## Colours

- By default, color output is automatically detected based on TTY and terminal type
- When output is redirected to a file or pipe, colors are automatically disabled
- Use `-ansi` to force colors on, or `-noansi` to force them off

Which colour is what:

- **Gray** - Memory addresses
- **Yellow** - Hex byte codes
- **Green** - Instructions (mov, add, sub, etc.)
- **Red** - Branch/jump instructions (go, if>=go, etc.)
- **White** - Operands and registers
- **Cyan** - Labels and symbols
- **Blue** - Comments

## The a.out format

The emulator supports loading ND-500 a.out format files with full symbol table parsing:

**File type detection:**

- Automatically distinguishes between object files (.o) and executables
- Object files: Detected by presence of relocations or placeholder entry point (0x4)
- Executables: No relocations and valid entry point
- Object files are loaded but entry point is set to 0 (cannot execute unlinked code)

**Symbol table:**

- Parses 24-byte symbol entries with proper padding
- Displays symbol types: TEXT|EXT, DATA|EXT, BSS|EXT, UNDF|EXT
- Shows symbol values, descriptors, and string table
- Use `symb` command to list all loaded symbols

**Disassembler:**

- Hex byte display for each instruction (e.g., `C2 5B 00 00 00  go $91`)
- Proper operand size detection (handles all size prefixes: bi, by, h, w, f, d)
- Correct decoding of complex instructions (branches, calls, extended addressing)
- Matches nd500-dis reference output
