# NDIX working scripts

Scripts for working on NDIX under nd500x: start it, drive its console, build guest disk images and
programs, and measure how often a fault comes. Each was written for one job; read a script before
running it.

## Environment

No script contains a machine-specific path. Set these before use:

| Variable | What it points at |
|---|---|
| `NDIX` | NDIX-C checkout - disk images and `kernel/MASTER/` |
| `NDIX_B` | NDIX-B checkout - the authentic 1988 headers and sources |
| `PCC_ND500` | pcc-nd500 checkout - the cross toolchain, its `bin/` |
| `ND5000UC` | ND-5000 microcode tree (referenced by the docs only) |
| `RETROCORE` | RetroCore checkout (referenced by the docs only) |

The nd500x repo root is derived from each script's own location, never
configured.

## The ones worth knowing about

| Script | What it does |
|---|---|
| `exp4.py` | Two terminals log in and out again and again over telnet. Takes a telnet port. |
| `exp3.py`, `churn.py` | Earlier, simpler churn drivers. |
| `verify.sh`, `verify_auto.sh` | Boot-and-check gates: run a boot and assert on what the log contains. |
| `hitrate.sh`, `tnrate.sh`, `zrep.sh` | Repeat a boot N times and report how often a fault reproduces. |
| `mkimage.sh`, `stage.sh`, `stage.py`, `stage2.py` | Build a populated guest root filesystem image from the NDIX-B/NDIX-C trees. |
| `mkar.py` | Build an ND-500 `a.out` archive with a ranlib TOC, matching the 1988 `ar`/`ranlib` layout. |
| `mkobj.sh`, `mkprog.sh`, `build1.sh` | Compile/assemble/link single guest objects and programs through the cross toolchain. |
| `ptyboot*.py`, `ptyrun.py`, `ptyndix.py` | Boot nd500x under a pty so a scripted driver can type at the guest console. |
| `telcli.py`, `tclient.py` | Minimal telnet clients for the guest terminal server. |
| `fscheck.py`, `fswalk.py`, `sbdump.py` | Inspect a guest FFS image - superblock, inodes, directory walk. |
| `devcheck.py`, `genproto.py`, `knr_yacc.sh`, `linkclose*.sh` | One-off investigation helpers, kept for reference. |

## Caveat

Several of these write files, and the image builders create images of several megabytes.
