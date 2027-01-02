# Working on nd500x

The tests, the source folders, how a release is made, and how to send a change. Back to [the front page](../README.md).

## Tests

The emulator includes an instruction validation suite: `test_conformance` has **119,914 cases**, and ctest has more than 100 test programs. GitHub runs all of it for every
change, built with every warning as an error.

### Running Tests

```bash
# Run all instruction validation tests
./build/bin/test_conformance

# Run with --continue to see all failures (don't stop on first)
./build/bin/test_conformance --continue

# Filter tests by instruction name
./build/bin/test_conformance --filter comp
./build/bin/test_conformance --filter scomp

# Run a subset of tests
./build/bin/test_conformance --start 100 --count 50

# Run all tests via ctest
cd build && ctest -V
```

### What is tested

| Instruction class | For example |
|-------------------|-------------|
| ARITHMETIC | add, sub, mul, div, inc, dec, neg, abs |
| MOVE | mov, swap, push, pop, assign |
| BRANCH | go, if=go, if<go, if>=go, loop |
| COMPARE | comp, comp2, test, pcomp, scomp |
| LOGICAL | and, or, xor, not |
| SHIFT | shl, shr, rol, ror |
| CALL | call, callg, ent*, ret* |
| FLOAT_MATH | fadd, fsub, fmul, fdiv, fconv |
| STRING | smove, scomp, sfill |
| BITFIELD | getb, putb, getbi, putbi |
| CONTROL | tset, clr, init, bp |
| SYSTEM | various system instructions |

### Tests that must fail

The test suite includes **7,541 negative tests** that verify the test framework correctly detects validation failures:

- **3,991 wrong flag tests** - Intentionally incorrect status flags
- **3,547 wrong register tests** - Intentionally incorrect register values
- **3 wrong memory tests** - Intentionally incorrect memory values

They show that the tests catch a real fault.

### The format of a test

Tests are defined in `test/nd500-conformance.json` with this structure:

```json
{
  "name": "ADD_W_Positive_PlusPositive",
  "assembly": "w add i1,$100",
  "bytes": [16, 197, 100, 0],
  "initial": {
    "regs": { "pc": 4096, "i1": 50 }
  },
  "final": {
    "regs": { "pc": 4100, "i1": 150, "st": 64 }
  }
}
```

For negative tests, additional fields mark expected failures:
```json
{
  "isNegativeTest": true,
  "negativeTestType": "wrong_flag",
  "expectedValidationFailure": "st:Z"
}
```

## Source folders

```
nd500x/
├── src/
│   ├── ndlib/              # Logging and utilities
│   │   ├── ndlib.c         # Core logging
│   │   ├── ndlib_aout.c    # a.out binary loader
│   │   └── ndlib_symbols.c # Symbol table support
│   ├── disasm/             # Disassembly module
│   │   ├── nd500_disasm.c  # JSON-based disassembly formatter
│   │   └── nd500_disasm.h  # Disassembly API
│   ├── mon/                # Joins the processor to ndmonlib
│   ├── ndbus/              # The bus to an ND-100
│   ├── machine/            # Machine state and debug API
│   │   ├── machine.c       # Memory, bus, run loop
│   │   ├── machine_loader.c
│   │   ├── debug_api.c     # Unified debug interface
│   │   ├── breakpoints.c   # Breakpoint management
│   │   └── io.c
│   ├── cpu/                # CPU core
│   │   ├── cpu.c           # Register state, reset, step, traps
│   │   ├── cpu_instr.c     # Instruction decoder, O(1) dispatch, addressing modes
│   │   ├── cpu_protos.h    # CPU API and operand access helpers
│   │   ├── nd500_instructions.c  # Pre-generated dispatch table (1,078 entries)
│   │   ├── nd500_instructions.h  # Dispatch table declarations
│   │   └── instructions/   # Instruction implementations (245 files in 13 categories)
│   │       ├── ARITHMETIC/ # 37 arithmetic operations (add, sub, mul, div, etc.)
│   │       ├── MOVE/       # 56 data transfer instructions
│   │       ├── SYSTEM/     # 38 system control instructions
│   │       ├── CALL/       # Call/return instructions
│   │       ├── STRING/     # String manipulation operations
│   │       ├── BRANCH/     # Conditional/unconditional branches
│   │       ├── FLOAT_MATH/ # Floating-point math operations
│   │       ├── COMPARE/    # Comparison instructions
│   │       ├── BITFIELD/   # Bit manipulation operations
│   │       ├── LOGICAL/    # Logical operations (and, or, xor, etc.)
│   │       ├── SHIFT/      # Shift and rotate instructions
│   │       ├── CONTROL/    # Control flow operations
│   │       └── IO/         # I/O instructions
│   ├── debugger/           # Interactive debugger
│   │   ├── debugger.c      # REPL implementation
│   │   └── dap_adapter.c   # Debug Adapter Protocol
│   └── frontend/
│       ├── nd500x/         # Native entry point
│       │   └── nd500x.c    # Main entry point for native builds
│       └── nd500wasm/      # WebAssembly entry point
│           ├── main.c      # WASM C interface (21 exported functions)
│           ├── tests/      # Unit tests for WASM
│           └── web/        # Web debugger interface
│               ├── index.html    # Main UI
│               ├── style.css     # Styling
│               ├── debugger.js   # Frontend logic
│               └── demo/
│                   └── kernel    # Demo ND-500 kernel binary
├── external/               # External dependencies (git submodules)
│   ├── libdap/             # Debug Adapter Protocol library (optional)
│   └── ndmonlib/           # The monitor calls of SINTRAN III
├── test/                   # Test suite (119,914 instruction validation tests)
│   ├── nd500-conformance.json    # Master test file with all test cases
│   └── test_conformance.c  # Test runner with negative test support
├── build/                  # Build output (created by CMake, not in git)
│   ├── bin/                # Executables (nd500x, nd500wasm.js/wasm)
│   └── lib/                # Compiled libraries
├── CMakeLists.txt          # Main CMake configuration
├── Makefile                # Convenience wrapper for build commands
└── README.md               # The front page
```

## Programs and files outside the repository

The ND linker, the compiler and their support files are not in this repository. [PATH_CONVENTIONS.md](PATH_CONVENTIONS.md) names the
folder that holds them `$ND500USERS`, and `make doctor` reports whether this checkout can reach it. [The first hour](get-started.md#the-sintran-compilers)
shows where to get them.

## Releases

Each release is built by
[.github/workflows/release.yml](../.github/workflows/release.yml) from the tagged
commit. To cut one, push a tag starting with `v`:

```bash
git tag -a v0.2.0 -m "Release 0.2.0"
git push origin v0.2.0
```

## The pictures on the front page

[tools/readme-gif/record.py](../tools/readme-gif/record.py) makes them: nd500x runs in a terminal that no window shows, and its output is drawn.

## Contributing

Contributions are welcome! Please follow these guidelines:

1. **Code Style**: Follow existing C11 conventions, use snake_case for functions
2. **Build**: Ensure both native and WASM builds succeed
3. **Testing**: Test debugger commands and instruction decoding
4. **Documentation**: Update the guides in `docs/` when something changes for the reader

### Development Workflow

```bash
# Make changes
vim src/cpu/cpu.c

# Build and test
make clean
make
make run

# Test WASM build
make wasm-clean
make wasm
```
