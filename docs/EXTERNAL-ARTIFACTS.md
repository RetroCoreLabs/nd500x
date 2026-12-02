# External artifact index

Where the truth for this project lives when it is NOT in this repository.
Every location is given through an environment variable (see
`docs/PATH_CONVENTIONS.md` for the variable table); nothing here names a
drive or a home directory.

This file exists because these locations were previously supplied from
memory, piecemeal, one correction at a time - and once with the wrong tree.
When a location changes, change it HERE.

## Order of authority

1. The ND-500 / SINTRAN reference manuals and the carved SINTRAN code.
2. The vendor binaries themselves (bytes on disk).
3. This emulator and the RetroCore C# emulator - both are implementations
   with bugs. Neither is a reference for the other; they are ports of the
   same design and cross-diffing them cannot find shared defects.

## The SINTRAN L07 carve (MON call ground truth)

| What | Where |
|---|---|
| Full working tree - AUTHORITATIVE, ~158 MON-call folders | `$NDINSIGHT/tools/sintran-segment-carver/versions/L-VSX-500/re/mon-analysis/` |
| `MON-CALL-INDEX.md` (current, regenerated) | same tree as above |
| Delivery mirror - frozen SNAPSHOT SUBSET, may be stale | `$ND500_TESTDATA/t/` (unverified subpath; the point is: prefer the `$NDINSIGHT` tree) |

If the carve does not answer a question, do not guess: write a carve request
for the carver session and ask for more carving.

## MON call documentation

| What | Where |
|---|---|
| Per-call YAML corpus (263 calls) | `$NDINSIGHT/Developer/MON/calls/` |
| Scanned reference manuals (the FULL manuals hold the device/function tables the YAMLs defer to - check them before asking the carver) | `$NDINSIGHT/Reference-Manuals/` |
| Installation procedures (e.g. LED install, ND-211160) | `$NDINSIGHT/Installation/Installation-Description/` |

## ND-5000 / octobus lane: the material that answers questions there

Easy to miss, and each of these has settled a question that was otherwise
being argued from memory.

| What | Where |
|---|---|
| Per-program requirements, invocation and the EXACT OUTPUT that counts as a run | `$NDINSIGHT/SINTRAN/ND500-APPS/<NAME>/userguide.md` |
| Program index and the shared install/run conventions | `$NDINSIGHT/SINTRAN/ND500-APPS/README.md` |
| MON oracle write-ups - parameter and return contracts argued from the manuals, e.g. `422B GSWSP` | `$NDINSIGHT/SINTRAN/ND500/mon-oracle-for-NC/` |
| Swapper message field dossier, per `SWPFU` function, with the per-field evidence grade | `$NDINSIGHT/SINTRAN/ND500/N5SWAP-SWMSG-FIELD-DOSSIER-RELAY-2026-08-17.md` |
| SINTRAN's own source for the swapper decode (`SWPDECODER`, `LNEWSWAP`) and the trap decode (`TRAPDECODER`) | `$NDINSIGHT/SINTRAN/NPL-SOURCE/NPL/MP-P2-N500.NPL` |
| L07 symbol table - 5-character names against runtime addresses | `$NDINSIGHT/SINTRAN/NPL-SOURCE/SYMBOLS/L07/N500-SYMBOLS.SYMB.TXT` |
| ND-5000 microcode, control store and manual transcriptions | `$ND5000UC/` |

There are also installed skills that index this lane and the vendor programs -
`octobus-nd5000`, `nd5000-octobus`, `nd-500-bus-interface`, `nd500-apps`,
`ndmonlib`, `sintran-carving`. They carry the measured bring-up state and the
traps, and they are not in this repository. Load the relevant one before
measuring on this lane; `docs/INVESTIGATION-TRAPS.md` covers the method.

## Vendor programs and libraries (the real 1980s binaries)

All under `$ND500_TESTDATA`:

| Artifact | Where |
|---|---|
| NC compiler front-end + its asm listing + MON call notes | `$ND500_TESTDATA/FraTor/nc/` (`nc-a06.dom`, `nc-a06.asm`, `mon-calls-described.md`) |
| CAT-500 code generator (VDM back-end, invoked by NC via MON 317B UECOM) | `$ND500_TESTDATA/CAT5-CAT/cat-cat5-b06.dom` |
| ND Linker + help/init/auto-jobs + linker docs | `$ND500_TESTDATA/nd-linker/` (`linker-b01.dom`, `.help`, `.init`, `linker-auto*.job`) |
| C runtime libraries (:NRF) | `$ND500_TESTDATA/c-libs/` |
| LED editor (ships as PSEG+DSEG pair, not a .DOM) | `$ND500_TESTDATA/LED/` |
| ND-500 Symbolic Debugger | `$ND500_TESTDATA/ND-500 Symbolic Debugger/` |
| CONVERT-DOMAIN | `$ND500_TESTDATA/CONVERT-DOMAIN/` |
| cpu-stat | `$ND500_TESTDATA/FraTor/cpu-stat/` |

A vendor file that no filename search finds is usually INSIDE a disk image
(`.img` floppy/HD images under `$ND500_TESTDATA` and `$NDIX`); extract it,
do not substitute a different version under a renamed filename (standing
rule: ask for the missing file by exact name).

## Cross-emulator (RetroCore C#) coordination

| What | Where |
|---|---|
| RetroCore checkout (C# ND-500 CPU + test generators) | `$RETROCORE` |
| SINTRAN NPL driver analyses + the ND-500/ND-5000 interface dossiers. THE oracle for what SINTRAN itself does: `1-CORE-SPEC/ND500-ND5000-INTERFACE-COMPREHENSIVE-GUIDE.md` carries the CH5CPUPRESENT source, `1-CORE-SPEC/ND500-BUS-INTERFACE-REFERENCE.md` the CPUAVAILABLE encoding, `7-NPL-DRIVER-ANALYSES/` the driver NPL itself | `$ND_BUSI` |
| Shared rolling fix list for the C# side - C#-bound MON/CPU porting notes go HERE as numbered items, never as new docs in the RetroCore repo | `$ND500_TESTDATA/retrocore-mon-fixes.md` |
| Per-fix sync docs in this repo | `docs/SYNC-*.md`, ledger in `docs/SYNC-BACKLOG.md` |

## Working notes and handoffs

Session write-ups, investigations and handoffs live in `$NDIX/notes/`, not
in `docs/` (see `docs/PATH_CONVENTIONS.md`). Every handoff document carries
full absolute paths and states its audience on the first line ("Audience:
the C# session" / "the carver session" / "a future nd500x session").

## The SINTRAN user sandbox

`$ND500USERS` (GUEST / SCRATCH / SYSTEM + `populate-system.sh` +
`nd500x.ini`). Its own README documents the layout and the standing test
artifacts.

**`USERS.JSON` in the root** (since ndmonlib ac53292, 2026-11-30; before it, the text file
`USER-INDEXES.TXT`, which is no longer read): the directory index and user index of each
user, which MON 143B ExecutionInfo gives (PLANC-500, the linker and CAT-500 call it). Format:
ndmonlib `docs/users-json.md`. Without the file, or for a user it does not name, 143B stops the
program by name. It holds the user-file slots of nd100x's `ND5000.IMG` and GUEST in the next
slot (ndmonlib `docs/BUGS.md` M8). A private root made for one run needs a copy of it.

**Run the LINKER from `$ND500USERS`.** Its `SYSTEM/` holds everything the
linker opens at startup: `LINKER-B01.DOM/.HELP/.INIT`, the `DDBTABLES-*.VTM`
terminal tables, `UE-ERMSG-EN-C06.ERR`, and the libraries `CAT-LIB.NRF` and
`NC-LIB.NRF` under the un-revisioned names an unqualified open asks for.
`NC-LIB.NRF` is the November 1989 library (the bytes of `NC-LIB-A06-10274.NRF`);
the January 1989 one is `NC-LIB-A06.NRF`.
`populate-system.sh` builds it, uppercasing every name on the way in because
`src/libmon/mon_path.c` upshifts and the tree sits on a case-sensitive
filesystem.

`build/nc_sandbox` is the COMPILER's, built by
`test/nc_sandbox_setup.cmake` from tracked fixtures in `test/nc_fixtures/`.
Do not run the linker from it - it starts and fails in a way that reads like
a real defect.

Older documents say to run the linker from `build/link_sandbox`. That was a
hand-assembled directory under gitignored `build/`; it did not survive a
`make clean` and is not present now. `$ND500USERS` replaced it. Where an
investigation record cites `build/link_sandbox`, read it as the sandbox of
its day, not as an instruction.
