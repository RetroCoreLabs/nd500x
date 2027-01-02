# The SINTRAN III shell in nd500x

`nd500x --monitor` gives the `@` prompt of SINTRAN III: log in, run programs from disk by name, work
with files, log out. The first part of this page says what SINTRAN III itself does, with the manual
each rule comes from. The second part is the shell as it is in nd500x
(`src/frontend/nd500x/nd500x_shell.c`).

## Sources

- **RefMan** = `$NDINSIGHT/Reference-Manuals/ND-60.128.5 EN SINTRAN III Reference Manual.md` (the definitive per-command reference)
- **Batch Guide** = `$NDINSIGHT/Reference-Manuals/ND-60.132.03 SINTRAN III Timesharing Batch Guide.md`
- **User's Guide** = `$NDINSIGHT/Reference-Manuals/ND-60.050.06 SINTRAN III Users Guide.md` (file-system chapter 3.2/3.3, error codes D.2.1)
- **Password RE** = `$NDINSIGHT/tools/sintran-segment-carver/versions/L-VSX-500/re/PASSWORD-ALGORITHM.md` (byte-proven login fold)

## Session: login is the ESCAPE key, not a "login" command

From the Batch Guide (934): after the terminal is online you **press ESCAPE**; SINTRAN prints the time
and asks **"User Name"**; you type it + CR; it prompts for a **password**
(optional, **not echoed**, any characters + CR); if accounting is on it also asks
a **project password**; then the **`@`** prompt appears.

- `@` is the prompt the system prints when ready for a command (RefMan 158).
- **`@LOGOUT`** ends the session (RefMan 6420): prints time/date and `-- EXIT --`.
  Parameters: none.
- `@ENTER <user>,<password>,<project>,<maxtime>` is **NOT interactive login** - it
  identifies the owner of a **batch job** and must be the first line of a batch
  file (RefMan 4611). Example: `@ENTER GUEST,,,5`.
- ESCAPE also **aborts a running program** -> `USER BREAK AT <addr>` and closes
  open files (Batch Guide 1602). Line editing: CTRL+A delete char, CTRL+W delete
  word, CTRL+Q re-edit previous line, CTRL+H backspace (RefMan 210-234).

So a session is: **press ESC -> type user name -> type (hidden) password -> `@`**, and it ends with
**`@LOGOUT`**. nd500x also has `LOGIN <user>`, a short way in that SINTRAN does not have.

### Password mechanism (read from the SINTRAN III code)

Not hashed - the password is folded to a single 16-bit word and compared:
```
acc = 0
for each char until CR:
    c   = uppercase(char)          # letters only
    acc = (rotate_left_16(acc,3) + c) & 0xFFFF
compare acc against the stored 16-bit word in the user entry
```
Echo is turned off during entry (MON 3 ECHOM). Case-insensitive, unsalted (two
users with the same password get the same word).

## Running programs

- **SINTRAN top level:** `@RECOVER <name>` or just `@<name>` loads and starts a
  `:PROG` (default type `:PROG`). Search order (RefMan 7296): reentrant
  subsystems -> current user's directory -> user SYSTEM's directory -> if a user
  is named, only that directory. Bare-name only works if it does not clash with a
  command; `@RECOVER` forces the file search.
- **ND-500 Monitor:** `RECOVER-DOMAIN <domain>` places + starts a domain;
  `PLACE-DOMAIN <domain>` prepares it; `RUN` starts an already-placed domain
  (RefMan 16232/16047/16598). Domain lookup order mirrors the file rule (basic
  commands -> standard domains -> current user -> SYSTEM -> macros); else
  `NO SUCH COMMAND OR DOMAIN`.

## Filenames (User's Guide 3.2)

Grammar (User's Guide 1525-1529):
```
file-ref := [ "(" [ directory ":" ] owner ")" ] name [ ":" type ] [ ";" version ]
name/owner/directory: 1..16 chars   type: 1..4 chars   version: 1..256 (1 = newest)
"-" divides abbreviatable subparts;  "..." quotes create-if-new
```
Standard types (User's Guide 1434-1441): `:SYMB` source, `:BRF` binary
relocatable, `:PROG` runnable program, `:CORE` core image, `:BIN` binary
absolute, `:DATA` data. Default type is chosen per command context (e.g. run =
`:PROG`, create = `:DATA`); a type after `:` always overrides.

Resolution (User's Guide 1720-1724): own directory first, then SYSTEM; if a user
is named, only that directory.

## Errors and messages (NOT the linker's `(nnnn:nn)` style)

The interactive shell prints **plain text** messages, e.g. `NO SUCH FILE NAME`,
`AMBIGUOUS COMMAND`, `NO SUCH COMMAND OR DOMAIN` (Batch Guide 1204/1258, RefMan
16232). Real example (Batch Guide 1204):
```
@L1=F
NO SUCH FILE NAME
@
```
Runtime/kernel errors use `ERROR nn AT <addr>; <text>` (Batch Guide 1246). The
`*** ERROR ... (nnnn:nn)` format is the **linker's own**, not SINTRAN's.

File-system error numbers are **octal**, returned in the A register (User's Guide
D.2.1). Key ones: `056 No such file name`, `057 Ambiguous file name`, `046 No
such user name`, `060 Wrong password`, `074 No such file version`, `076 File
already exists`, `025 Not authorized`. Command-level: `AMBIGUOUS COMMAND`
(octal 341).

## Abbreviation (Batch Guide 1044-1052)

Commands abbreviate to any **unique prefix per hyphen-word**: `LIST-FILES` may be
`L-FIL` or `LI-FI`, but `LI-F` gives `AMBIGUOUS COMMAND` (clashes with
`LIST-FRIENDS`). Same for file names. On create, the name must be given in full.

## HELP (RefMan 14739 - the ND-500 Monitor entry)

`HELP <command name>` lists all commands matching the (possibly abbreviated) name
with their parameters; default lists all. Optional parameters are shown in `[]`.

## The shell in nd500x

Run it with `nd500x --monitor --config <ini>` (the `run_500.sh` path). Auto-logs in
as the configured user (default `GUEST`); the `@` prompt reads commands, resolves a
typed program name to `<user>/<NAME>.DOM` then `SYSTEM/<NAME>.DOM` and runs it. All
commands abbreviate to a unique prefix per hyphen-word (`LIST-F` -> LIST-FILES);
ambiguous -> `AMBIGUOUS COMMAND`; a leading `@` herald is tolerated.

The SINTRAN III commands (kind A) are ndmonlib's, one list for every shell (`mon_command_line.h`): the cut of
the line, the questions and the texts were measured on SINTRAN III VSX/500 L on the nd100x emulator. A short form that fits a SINTRAN III command is that
command, whether the shell has it or not; a command that is not carried out says so by name. `MODE` is
nd500x's own. `RECOVER <name>` starts an ND-100 program in SINTRAN III and is refused with a hint.

### Command table (A = authentic SINTRAN, X = nd500x convenience)

| Command | Kind | Purpose |
|---|---|---|
| `HELP [<cmd>],[<output file>]` | A | SINTRAN III's command list, then the shell's own commands |
| `LOGIN <user>` | X | log in (real SINTRAN is the ESC-driven "User Name" flow) |
| `LOGOUT` | A | end the session |
| `EXIT` | X | leave the emulator |
| `LIST-FILES [<pattern>]` | A | list files in the current user's directory |
| `SET-TERMINAL-TYPE [<term>],<type>` / `GET-TERMINAL-TYPE [<term>]` | A | terminal type, a number |
| `SHELL-TERMINAL-TYPES` | X | the types of the VTM file |
| `RECOVER-DOMAIN <name>` (or just type `<name>`) | A | load + run a `:DOM`, or an old-format `:PSEG`/`:DSEG` pair listed in `DESCRIPTION-FILE:DESC` (see below) |
| `CREATE-FILE <name>[:<type>],<pages>` | A | create a file; asks for the number of pages |
| `DELETE-FILE <name>:<type>` | A | delete a file |
| `RENAME-FILE <old>,<new>` | A | rename a file |
| `COPY-FILE <destination>,<source>` | A | copy a file (SINTRAN dest,source order) |
| `LIST-USERS [<name>],[<output file>]` / `CREATE-USER <name>` | A | the users of `USERS.JSON`; CREATE-USER by user SYSTEM only |
| `TYPE <name>:<type>` | X | copy a file's contents to the terminal (SINTRAN COPY-TERMINAL, shortened; CR->LF for display; searches current user then SYSTEM) |
| `EDIT <name>:<type>` | X | open the file in VS Code on the host (`code`; new buffer if absent) |
| `MODE <file>` | A | run a script of commands from `<file>:MODE` then `:SYMB` (SINTRAN `@MODE`) |

### Old-format domains (`:PSEG` + `:DSEG` + `DESCRIPTION-FILE:DESC`)

A domain shipped as `<NAME>:PSEG` / `<NAME>:DSEG` (the pre-:DOM format) runs by
name too, WITHOUT converting it first. The name is looked up - exact match, no
abbreviation - in the current user's `DESCRIPTION-FILE:DESC`, then in
`SYSTEM/DESCRIPTION-FILE.DESC`; the entry supplies the start address, THA, trap
enable and segment number, and the two files are loaded whole as the segment
images. The segment files are looked for at the `(directory:user)` the DESC
names, then in the DESC's own directory, then under SYSTEM.

Worked example (LED editor): the pair `LED-B03.PSEG`/`LED-B03.DSEG` sits under
`SYSTEM`; copy the LED description file (`$ND500_TESTDATA/LED/x/description-file.desc`)
to `<sintran-root>/GUEST/DESCRIPTION-FILE.DESC`, then type `LED-B03` at the `@`
prompt as GUEST. A pair with NO description file entry anywhere still gives
`NO SUCH COMMAND OR DOMAIN` - nothing on disk says where it starts. A pair whose
file sizes disagree with the entry, or a domain with more than one segment
entry, is refused with a message rather than guessed.

### MODE files (SINTRAN `@MODE`)

A MODE file is a script of shell command lines, and it may INTERLEAVE shell commands
with input consumed by programs the script starts - both read from the ONE script
stream, exactly like piping the lines to stdin. Faithful to real SINTRAN: **NO
parameters** (one literal file per task; real SINTRAN needs the separate PERFORM
subsystem for parameter substitution), `@CC <text>` comment lines, EOF ends the mode,
nesting to depth 10. Default type `:MODE` then `:SYMB`.

### C compile + link + run (worked example)

The vendor toolchain (`(SYSTEM)NC-A06.DOM`, `LINKER-B01.DOM`, C libs `USLIB3`,
`NC-LIB`, `CAT-LIB`) runs in-shell. Two literal MODE files (in `GUEST/`):

`COMPILE-HELLO:MODE`
```
@CC compile HELLO:C -> HELLO:NRF
CREATE-FILE HELLO:CAT,0
CREATE-FILE HELLO:LIST,0
CREATE-FILE HELLO:NRF,0
NC-A06
CHECK HELLO,HELLO,HELLO
GENERATE-CODE HELLO,HELLO
EXIT
```
`LINK-HELLO:MODE`
```
@CC link HELLO:NRF -> HELLO:DOM
LINKER-B01
OPEN-DOMAIN "HELLO"
LOAD HELLO
SPECIAL-LOAD USLIB3,LIBRARY
SPECIAL-LOAD NC-LIB,LIBRARY
SPECIAL-LOAD CAT-LIB,LIBRARY
CLOSE
EXIT
```
Then, at the `@` prompt:
```
@MODE compile-hello        (HELLO:C  -> HELLO:NRF, 933 bytes)
@MODE link-hello           (HELLO:NRF -> HELLO:DOM, 6.3 MB, 0 undefined)
@HELLO                     ->  Hello world
```
Notes: the intermediate `:CAT` file MUST be pre-created (NC cannot create it). The C
runtime is pulled with explicit `SPECIAL-LOAD` because CLOSE's auto-job picks the
FORTRAN job, not `-C`. Run compile and link as SEPARATE `MODE`
invocations, not one combined file.

### Diagnostic environment variables

- `ND500X_MONLOG=1..4` - MON-call tracing to stderr (4 = debug, shows every OPEN/READ/WRITE/CLOSE etc.).
- `ND500X_HEAPDBG=1` - C-runtime heap (GETB/FREEB) trace: allocations, frees, and STO/exhaustion.
- `ND500X_CARVE_BOUT=1` - dump the ND-500 frame chain at each write of an object file.

### The NC-A06 stack-overflow trap after a compile

NC-A06 once ended a successful compile with `No trap handler at THA[27]` ("stack overflow", GETB
finding an empty heap at PC 0x0801E100). The caller domain's MMU translation was lost across nested
UECOM runs; `nd500_mmu_state_save/restore` in `shell_execute_command` keeps it. It was not a missing
heap set-up in the monitor: a GETB that carves a block from STAH..ENDH when the free lists are empty
is wrong. ND-500 section 3.3 leaves that to the program's trap handler, and `test/test_stack_overflow`
test 2 checks that GETB on exhaustion sets STO and allocates nothing. Linked C programs (HELLO) have
that handler in their C library; NC-A06 installs handlers for traps 32-41 only.

### SET-TERMINAL-TYPE (ND-60.128.5)

Command (RefMan 9309-9334): `@SET-TERMINAL-TYPE <terminal number>,<terminal type>`
- `<terminal number>` = a terminal (decimal; default = user's own terminal).
- `<terminal type>` = decimal -32768..32767, default 0.
- Only user SYSTEM may set terminals other than its own. Companion:
  `@GET-TERMINAL-TYPE` (RefMan 5030). Manual example: `@SET-TERMINAL-TYPE,,53` (no space before
  the commas). Measured on SINTRAN III VSX/500 L:
  `,,53` and ` ,53` set the own terminal to 53; ` ,,53` sets 0; `,53` and `53` take 53 as the
  terminal number.

The monitor calls are **MSTTY = MON 17B** (set) and **MGTTY = MON 16B** (get).

**The terminal-type number is BIT-ENCODED, 16-bit** (RefMan 17597-17608), not a
plain model id:

| Bits | Meaning |
|---|---|
| 14 | terminal is a VDU (not hard copy) |
| 13 | handles ASCII backspace (BS) |
| 12 | ASCII form-feed (FF) clears screen / new page |
| 11 | VDU has cursor positioning |
| 10 | uses ASCII ESC within input sequences |
| 7-0 | terminal MODEL number (table below) |

Some model numbers (RefMan 17632-17689):

- **6 = DEC-VT100** (80-col).
- **53 = TANDBERG TDV-2200/9-ND NOTIS** - the base ND-standard TDV 2200/9, and the
  value the manual's own `SET-TERMINAL-TYPE` example uses (`,,53`).
- **93 = TANDBERG TDV-2200/9S-ND NOTIS** - real, but the "**S**" variant, not the
  plain 2200/9. (Also 55 = 2200/9-ND-NET, 83 = 2200/9-V2, 7 = older TDV-2000.)

The manuals give no table of escape sequences for each model: terminal behaviour is defined only by
the 5 capability bits (10-14). The sequences are in the VTM table file, see
[VTM-FILE-FORMAT.md](VTM-FILE-FORMAT.md).
