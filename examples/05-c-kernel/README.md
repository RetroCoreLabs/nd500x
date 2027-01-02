# Example 05: a small Unix kernel in C

A kernel in the style of NDIX, Norsk Data's Unix of 1988, small enough to read in one sitting. It starts, sets up its tables and runs a
scheduler that counts a clock. It is the example the [web debugger](../../docs/web-debugger.md) opens by itself.

The built files are in this folder, so you can run and debug it without a compiler.

## Run it

In the web debugger: [four steps with a breakpoint](../../docs/web-debugger.md#build-and-start-it).

In the debugger of nd500x, from this folder:

```
nd500x --debug
load kernel            loads the kernel and carries out kernel.init
dis 4 20               the first instructions
bp 269                 a breakpoint in the scheduler
continue
step 1
```

Numbers are hexadecimal: `kernel.init` sets that.

## Files

| File | What it is |
|---|---|
| `kernel.c` | the kernel |
| `locore.c`, `locore.s` | the first instructions: they set up the stack and call the kernel |
| `kernel.s` | the assembly code the compiler made of `kernel.c` |
| `kernel` | the finished program, in the a.out format with magic number 0411 |
| `kernel.map` | which address belongs to which source line |
| `kernel.init` | debugger commands that set up memory; carried out when `kernel` is loaded |
| `kernel.pseg`, `kernel.dseg` | the same program split into instructions and data |
| `kernel.zip` | all that the web debugger needs, in one file |

## The first instruction must be INIT

A C function for the ND-500 begins with an `ENTS` instruction, which takes a stack frame. The ND-500 Reference Manual says that an entry
point instruction (except `ENTT`) "not resulting from a subroutine call will cause an instruction sequence error trap condition". So a
kernel cannot begin with a C function.

`locore` begins with `INIT` instead:

```
start:
	init	_Kstack, $20, $UPAGES*NBPG
	dctsb
	pctsb
	call	_kernel_main, $0
halt_loop:
	go	halt_loop
```

`INIT` takes the bottom of the stack, the size of the first frame and the size of the whole stack. It sets B to the bottom and TOS to the
end, and clears the old frame pointer and the return address. `dctsb` and `pctsb` clear the data and the program cache. After that,
`CALL` and `ENTS` work.

The kernel of NDIX does the same, in a file with the same name. Its stack is at 0xE8000F00, and it also clears the part of the U-area below the stack
before it calls `main`.

Inline assembly in a C function does not help: the compiler puts `ENTS` in front of it.

## Memory

| Virtual address | In this example |
|---|---|
| 0x00000004 | the code begins; the data follows it |
| 0xE8001000 | the kernel stack, 16 KB, mapped by `kernel.init` to free memory at 0x80000 |

NDIX itself uses more of the address space:

| Address | Name | Use |
|---|---|---|
| 0x08000000 | `_Textbase` | kernel code |
| 0x10000000 | `_Physbase` | physical memory |
| 0x18000000 | `_Sysbase` | system tables |
| 0x20000000 | `_usrpt` | page tables of the user processes |
| 0x30000000 | `_sharebase` | memory shared with the ND-100 |
| 0xD8000000 | `_Pst` | physical segment table |
| 0xE0000000 | `_pcbtab` | process control blocks |
| 0xE8000000 | `_u` | the U-area of the process that runs |
| 0xF0000000 | `_Udata` | user data |
| 0xF8000000 | `_Ustack` | user stack |

## How it was built

This needs a C compiler for the ND-500 that runs on a PC. It is not public. The `Makefile` shows each step:

| Step | Command | Result |
|---|---|---|
| 1. Compile | `nd500-cc -g -S kernel.c -o kernel.s` | assembly code, with the C line numbers |
| 2. Assemble | `nd500-as -am kernel.s -o kernel.o`, and the same for `locore.s` | object files, and a map of lines to addresses |
| 3. Link | `nd500-ld -i -e start -m -x -o kernel locore.o kernel.o` | the program and its map; `locore.o` comes first |
| 4. Split | `nd500-splitseg kernel` | `kernel.pseg` and `kernel.dseg`, each filled up to whole pages of 2 KB |
| 5. Pack | `zip` | `kernel.zip` |

- `-e start` makes the label `start` in `locore` the entry point.
- `-m` writes the map file. Use the map for names and lines: the linker cuts the names in the symbol table of the program.
- The data part of a split file ends with the zeros of the uninitialised data, as a hole that takes no room on the disk.

The code is written in the C of its time, with the types of the parameters after the parameter list.
