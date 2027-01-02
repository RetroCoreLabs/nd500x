# NC (Norsk Data C, A06): its prompt and its commands

The C compiler NC-A06 (`nc-a06.dom`, version A06, 1989-01-10) as it behaves on the terminal. A whole
compile, link and run is shown in [SINTRAN-SHELL-SPEC.md](SINTRAN-SHELL-SPEC.md#c-compile-link-run-worked-example).

## 1. Interaction model (how NC talks to the terminal)

1. On start NC prints its banner via MON 504B DVOUTS to device 1:
   `Norsk Data C - Version: A06 - 1989-01-10`
2. It then reads via MON 503B DVINST, ONE character at a time
   (MaxNo=1), initially from DEVICE 0 (the SINTRAN command buffer /
   initial argument line).
3. There is NO `NC:` prompt until the first CR. When DVINST receives a
   CR (0x0D) on device 0, NC emits `0D 0A 4E 43 3A 20` = `\r\nNC: ` and
   SWITCHES its input to DEVICE 1 (the interactive terminal). From then
   on every command is read char-by-char from device 1.
4. Two ways to drive it:
   - One-liner via device 0 (the command buffer): queue
     `COMPILE name,name,name\r` BEFORE the banner - NC consumes it as the
     initial command line (this is what the ctest dom_nc_compile_* tests
     do).
   - Interactive: queue `\r` first (yields the `NC: ` prompt), then the
     command text, e.g. `\rcompile B,B,BOUT\r`.

## 2. Full command reference (from the built-in `help`)

Typing `help` then Enter (empty sub-argument) dumps the whole table.
`<x: >` = a value NC will prompt for; `[...]` = optional; `...` = repeatable.

| Command | Arguments / prompts |
|---------|--------------------|
| `cc` | (no args; silent, returns to NC:) |
| `help` | `<command: >` - help on one command (blank = list all) |
| `exit` | (none) - leave NC |
| `preprocess` | `<source file: >,[<list file: >],[<output file: >]` |
| `check` | `<source file: >,[<list file: >],[<CAT file: >]` |
| `generate-code` | `<CAT file: >,<object file: >` |
| `compile` | `<source file: >,<list file: >,<object file: >` |
| `link` | `<source file: >,<program: >` |
| `cross` | `<source file: >,<cross reference file: >,<lines per page: >` |
| `format` | `<source file: >,<new source file: >` |
| `value` | `<definitions / options / libraries: >` |
| `define` | `[<macro identifier [(identifier,...)]: >],[<value: >]` |
| `undef` | `[<macro identifier: >]` |
| `directory` | `[<include directory/user: >]` |
| `options` | `<option: >...` (repeatable) |
| `page-length` | `[<lines: >]` |
| `library` | `<library file: >...` (repeatable) |
| `initialize-compile-parameters` | `[<initialization file: >]` |
| `save-compile-parameters` | `[<initialization file: >]` |
| `clear` | (none) - reset compile parameters |
| `@<SINTRAN-command>` | pass a command to SINTRAN |

## 3. The parameter and state commands

They return to the `NC:` prompt.

- **cc** - silent, returns to NC:.
- **clear** - silent, resets compile parameters, returns to NC:.
- **options** - prompts `option: ` repeatedly (repeatable list).
- **define** - prompts `macro identifier : ` then `value : `.
- **undef** - prompts `macro identifier : `.
- **directory** - prompts `include directory/user : `.
- **library** - prompts `library file: `.
- **value** - prompts `definitions / options / libraries: `; an empty/bad
  value prints `illegal parameter`.
- **page-length** - takes `[<lines: >]` (optional).
- **initialize-compile-parameters** - tries to READ NC-A:INIT; with no such
  file prints `can't read from NC-A:INIT`.
- **save-compile-parameters** - WRITES the current parameters to
  `NC-A:INIT` (see section 4).
- **exit** - leaves NC.

## 4. NC-A:INIT - the compile-parameter file

`save-compile-parameters` writes `NC-A:INIT` (host: GUEST/NC-A.INIT,
77 bytes). Its content is the default option string:

    options m2  a4  f-  r4  l+  d+  n+  s-  p-  i-  o-  pr- ic+ lm+ t-  a-  lo+

Each token is `<flag><+|-|digit>`.
