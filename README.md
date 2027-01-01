<!-- front -->
# nd500x

[![Build and test](https://github.com/RetroCoreLabs/nd500x/actions/workflows/build-test.yml/badge.svg)](https://github.com/RetroCoreLabs/nd500x/actions/workflows/build-test.yml)
[![Latest release](https://img.shields.io/github/v/release/RetroCoreLabs/nd500x?sort=semver)](https://github.com/RetroCoreLabs/nd500x/releases/latest)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20Windows%20%7C%20macOS-blue)
[![License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**Run Norsk Data's 32-bit ND-500 and ND-5000 on your own PC, with the Unix and the programs made for them.**

<a href="https://github.com/RetroCoreLabs/nd500x/releases/latest"><img src="docs/images/readme/button-download.svg" alt="Download" height="42"></a> <a href="#get-started"><img src="docs/images/readme/button-get-started.svg" alt="Get started" height="42"></a> <a href="#guides"><img src="docs/images/readme/button-guides.svg" alt="Guides" height="42"></a>
<!-- /front -->

NDIX, Norsk Data's own Unix, at work in nd500x: a C program is typed in `vi`, compiled and started, and it draws the Mandelbrot set.

![nd500x runs NDIX: the list of Unix commands, a C program typed in vi, the ND-500 instructions the compiler makes of it, and the Mandelbrot picture it prints.](docs/images/readme/unix.gif)

## Why

The ND-500 was Norsk Data's large computer: a 32-bit processor beside a 16-bit ND-100. To use one today you
would need the machine, its disks and the ND-100 that starts it. nd500x needs none of them. It runs the programs of the time
unchanged, and lets you stop inside them and look.

## What you can do

### Start a Unix from 1988

NDIX is 4.3BSD for the ND-5000. One disk image of 2.3 MB holds all of it: `vi`, the C compiler, `make`, `lex`, `yacc`, `troff` and the
debugger `adb`. It is at its `login:` line within seconds, and with [the network connected](docs/NDIX-NETWORKING.md) you can log in to it from another computer.

### Run the SINTRAN compilers and tools

No SINTRAN III is started. You get its `@` prompt, type the name of a program, and nd500x answers what the program asks the system for. Here Norsk
Data's C compiler and linker, both from January 1989, build a program that draws a wave:

![nd500x with the SINTRAN prompt: the NC compiler checks WAVE and makes its code, the ND Linker joins it with the libraries, and the finished program draws a wave of stars.](docs/images/readme/sintran.gif)

### Look inside a running program

Stop anywhere, go one instruction at a time, and read registers, memory and stack frames. This is the same program in the debugger:

![The nd500x debugger lists the ND-500 instructions of the program, stops at a breakpoint, takes three steps and shows a stack frame.](docs/images/readme/debugger.gif)

You can do the same [from VS Code](docs/debugging.md#from-vs-code-or-another-editor).

### Debug C in a web page

The same emulator also builds as a web page. It shows the C source beside the registers, and runs, stops and steps there. Here it stands in a small
kernel that comes with it:

![The web debugger: the C source of the example kernel with the current line marked in yellow, and the registers of the processor on the right.](docs/images/readme/web-debugger.png)

[Build the page and open it](docs/web-debugger.md).

### And more

- **Several users:** let others log in [over telnet](docs/user-guide.md#telnet).
- **Your own programs:** load [a.out](docs/reference.md#the-aout-format), `:DOM` or `:PSEG`/`:DSEG` files.
- **Every step on paper:** write [each instruction with its registers](docs/reference.md#the-trace-file) to a file.
- **The instruction set:** [every opcode on one page](docs/instructions/OPCODE-MATRIX.md), with filters, and [a page for each instruction](docs/instructions/ALL-INSTRUCTIONS.md).

## Get started

1. **Download nd500x** for your system from the [Releases page](https://github.com/RetroCoreLabs/nd500x/releases/latest) and unpack it.
2. **Get the Unix disk:** [NDIX.IMG.bz2](https://github.com/RetroCoreLabs/nd100x/raw/main/images/NDIX.IMG.bz2), 2.3 MB. Unpack it (to 71 MB) and put
   `NDIX.IMG` beside the program.
3. **Start it:**

   ```
   nd500x --ndix NDIX.IMG
   ```

4. **Log in** as `root`. There is no password. Try `ls /usr/bin`, or `cat /etc/motd`.
5. **Stop it:** press F12 and then 2. Files you made are still there next time.

[The first hour with nd500x](docs/get-started.md) goes on from here: write a C program, then set up the SINTRAN compilers.

<details>
<summary>Build it from the source code on Linux</summary>

```bash
sudo apt install -y build-essential cmake git pkg-config libreadline-dev
git clone --recursive https://github.com/RetroCoreLabs/nd500x.git
cd nd500x
make release
build_release/bin/nd500x --help
```

</details>

## How it works

![Unix, SINTRAN programs and programs of your own run on the emulated ND-500 processor, and that runs on your computer.](docs/images/readme/how-it-works.svg)

nd500x is written in C11. It carries out ND-500 machine code one instruction at a time, with the traps and the memory management of the real processor.
A SINTRAN program asks its operating system for help through monitor calls; the library [ndmonlib](https://github.com/RetroCoreLabs/ndmonlib) answers them.
[How nd500x works](docs/how-it-works.md) has the details.

## Status

Version 1.0.8. The source code is ahead of it.

- **Instructions:** 1,078 instruction variants, tested with 119,733 cases in every build on GitHub.
- **NDIX:** starts, compiles and runs C programs, and has a network on Linux.
- **SINTRAN programs:** the C compiler, the PLANC compiler and the linker work in a build of today's source code. In version 1.0.8 the C
  compiler works and **the linker does not**.
- **SINTRAN III itself does not run here:** it runs on an ND-100. For the two together, use [nd100x](https://github.com/RetroCoreLabs/nd100x).

## Guides

| You want to | Read |
|---|---|
| Write your first program, in Unix or with the SINTRAN compilers | [The first hour](docs/get-started.md) |
| Use the SINTRAN prompt, telnet and the settings file | [Using nd500x](docs/user-guide.md) |
| See every start option, and the trace format | [Options and formats](docs/reference.md) |
| Put NDIX on a network | [NDIX networking](docs/NDIX-NETWORKING.md) |
| Debug a program, also from VS Code | [Debugging](docs/debugging.md) |
| Learn the instruction set | [Overview](docs/INSTRUCTION-SET-OVERVIEW.md), [the ND-5000 additions of 1987](docs/ND5000-87-EXTENSION-INSTRUCTIONS.md) |
| Understand the inside | [How it works](docs/how-it-works.md) |
| Build it on your system | [Building](docs/building.md) |
| Work on the source code | [Working on nd500x](docs/development.md) |

The same pages stand on [the documentation site](https://retrocorelabs.github.io/nd500x/), with a search box.

## About the ND-500

The ND-500 is a 32-bit computer from **Norsk Data** in Norway, and the ND-5000 is the series that followed it. Each program has an address area of 4 gigabytes for its instructions and another 4 gigabytes
for its data, at a time when the ND-100 beside it gave a program 128 kilobytes of each at most. The ND-100 ran the operating system SINTRAN III and looked after disks and
terminals, and the ND-500 did the heavy computing. NDIX was Norsk Data's Unix for it.

## Related projects

| Project | What it is |
|---|---|
| [nd100x](https://github.com/RetroCoreLabs/nd100x) | The ND-100, with SINTRAN III, and an ND-5000 beside it if you want |
| [sintranx](https://github.com/RetroCoreLabs/sintranx) | Runs ND-100 and ND-500 programs with no emulated hardware around them |
| [ndmonlib](https://github.com/RetroCoreLabs/ndmonlib) | The monitor calls of SINTRAN III, as a library |
| [NDInsight](https://github.com/RetroCoreLabs/NDInsight) | Manuals, and the ND-500 programs used above |

## Contributing and licence

Contributions are welcome: see [Working on nd500x](docs/development.md#contributing). Faults and wishes go to
[GitHub Issues](https://github.com/RetroCoreLabs/nd500x/issues), questions to [GitHub Discussions](https://github.com/RetroCoreLabs/nd500x/discussions).

Most of the code up to spring 2026 was written by hand. Since then AI tools have helped with code, tests and
documentation, and for the last two years with reading scanned manuals, ROMs and chips. [How it is made](https://retrocorelabs.github.io/about/#how-it-is-made).

MIT, see [LICENSE](LICENSE). Every source file carries an `SPDX-License-Identifier: MIT` line. Exceptions, each stated in the file itself:
`src/frontend/nd500x/telnetserver.[ch]` and `net_compat.[ch]` came from the nd100x project and keep their original
GPL-2.0-or-later notice; `include/nd500_desc.h` is a verbatim copy from the pcc-nd500 tree; everything under `external/` and
`tools/ndix/userland/` has its own licence. `tools/mkptypes/` (copied from nd100x) is public domain, written by Eric R. Smith.

Thanks to the Norsk Data ND-500 architecture documentation, the Emscripten project for WebAssembly tooling, and the cJSON library by DaveGamble.

### Rights to Norsk Data's material

- **The MIT licence covers the emulator only.** The Norsk Data manuals in `docs/`, NDIX and the SINTRAN programs are other people's work and are
  not relicensed by this repository.
- **Norsk Data no longer operates, and I do not know who holds the rights to its manuals and software today.** They are kept so that the machines can be
  understood and used. If you hold rights and want something removed, open an issue in this repository and it will be taken down.
