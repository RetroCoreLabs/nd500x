# SINTRAN conventions

How SINTRAN III and the ND-500 programs of Norsk Data behave in places where a user of today expects
something else.

## C source fed to NC must be K&R 1978 style

NC (nc-a06.dom) is a 1980s compiler. Test inputs must be old-style C:

- No ANSI prototypes; parameter types are declared between the argument
  list and the body:

      int add(a, b)
      int a, b;
      {
          return a + b;
      }

- No `void`, no `const`, no modern keywords; no `//` comments.
- ASCII only. The whole toolchain predates Unicode.

## String and filename conventions

- `0x27` (the `'` character) is end-of-string in SINTRAN, the way `0x00`
  is in Unix.
- A filename in double quotes means CREATE-IF-MISSING: writing to
  `A:SYMB` fails if the file does not exist; writing to `"A:SYMB"`
  creates it first. NC and the linker need it for a new output file.
- File type separator: SINTRAN uses `:` (e.g. `HELLO:NRF`); on the host
  side this maps to `.` transparently (`HELLO.NRF`). Names are upshifted
  to uppercase by the path layer (ndmonlib's `mon_path.c`).
- `--` in a filename is a wildcard matching anything in between
  (`UE-ERMSG--C:ERR` matches `UE-ERMSG-EN-C06:ERR`). There is NO `*`
  wildcard; "no type given" means all types. An ambiguous name is error 057.
- Command matching uses shortest-unique-prefix: `NC-A` resolves to
  `NC-A06` if unambiguous. Documented in the SINTRAN Users Guide
  (ND-60.050.06).

## Terminal types

- The valid terminal-type list comes from the VTM tables file
  (DDBTABLES-*.VTM), NEVER from a hardcoded table. Format:
  `docs/VTM-FILE-FORMAT.md`.
- SINTRAN's `SET-TERMINAL-TYPE` sets the type; a program needing VTM with
  terminal type 0 will prompt for it.

## Open/lookup semantics

- Unqualified filenames resolve own-directory first, then `(SYSTEM)`.
  Read from the SINTRAN III code (GFILI); `mon_translate_path_lookup` does it for 50B OPEN and
  256B DEABF.
- MON calls on ND-500 take 32-bit word (`W`) INTEGER parameters
  (ND-100: 16-bit halfwords). Assembly declares them `W BLOCK`.

## Why NC alone cannot produce code

- NC is only the front-end. Code generation happens in CAT-500
  (cat-cat5-b06.dom, the Vienna Development Method back-end), which NC
  invokes through MON 317B UECOM with the CAT intermediate in a scratch
  file. Linking is a third program (linker-b01.dom).
- The linker invokes `(SYSTEM)LINKER-AUTO-<lang>.JOB` at CLOSE; the C job
  LOADs `(SYSTEM)NC-LIB` and `(SYSTEM)CAT-LIB`. Missing link-time libraries surface as
  `No such file name (0000:56)`, which looks like an emulator bug and is
  not one.
- CAT-500 stamps language byte = 1 (FORTRAN) on every NRF it emits,
  including the vendor C stdlib; the LINKER-AUTO-FORT:JOB warning that
  follows is expected, not a defect.
