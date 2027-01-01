# How nd500x works

The inside of the emulator: its parts, how an instruction is found and carried out, and the registers. Back to [the front page](../README.md).

nd500x is an emulator for the Norsk Data ND-500 architecture, written in C11, with byte-addressed memory behind a bus interface.

## The parts

```
┌─────────────────────────────────────────────────┐
│                  Frontend                        │
│  (native: nd500x.c, WASM: main.c)               │
└────────────────┬────────────────────────────────┘
                 │
                 ▼
┌─────────────────────────────────────────────────┐
│               Debugger                           │
│  (REPL, DAP adapter)                            │
└────────────────┬────────────────────────────────┘
                 │
                 ▼
┌─────────────────────────────────────────────────┐
│            Machine (Debug API)                   │
│  (memory, bus, unified debug interface)         │
└──────┬──────────────────────────┬───────────────┘
       │                          │
       ▼                          ▼
┌─────────────┐           ┌─────────────────────┐
│    CPU      │           │      I/O & Loader   │
│  (state,    │           │    (machine_loader, │
│   decode,   │◄──────────┤     debug_api)      │
│   execute)  │           └─────────────────────┘
└─────────────┘
       │
       ▼
┌──────────────────────────────────────────────┐
│            Instruction Tables                 │
│  (nd500_instructions.h / nd500_instructions.c)│
│  Pre-generated from instructions.json and     │
│  COMMITTED as source - edit the .c directly,  │
│  there is no build-time generation step.      │
└──────────────────────────────────────────────┘
```

## Instructions

**Finding the code for an instruction:**

1. **O(1) Dispatch Table**: 65,536-entry sparse array indexed by opcode (1,078 populated entries)
2. **One function for each instruction**: 241 unique instruction functions organized by class, in 245 files:
   - MOVE (56), SYSTEM (38), ARITHMETIC (37), FLOAT_MATH (26), BRANCH (20), CALL (18), STRING (18)
   - CONTROL (9), BITFIELD (7), COMPARE (5), LOGICAL (5), SHIFT (5), IO (1)
3. **Written by hand**: each instruction has a file of its own. They began as generated stubs
4. **Fast Execution**: Function pointer dispatch carries out millions of instructions per second
5. **Safe Fallback**: NULL dispatch entries trigger illegal instruction trap instead of crashes

**The table:**

1. `instructions.json` (424KB+) defines the ND-500 instruction set
2. Pre-generated dispatch table (`src/cpu/nd500_instructions.{c,h}`) committed to repository
3. 241 instruction stubs organized in `src/cpu/instructions/<CLASS>/<FunctionName>.c`
4. Each stub includes documentation, operand helpers, and implementation notes
5. CPU uses O(1) opcode-indexed lookup for instant instruction execution

**ND-500 addressing modes (14 modes):**

- Short forms: CONSTANT_SHORT, LOCAL_SHORT, RECORD_SHORT
- Extended forms: ABSOLUTE, REGISTER, LOCAL, RECORD, DESCRIPTOR, PREINDEXED
- Special: ALT prefix (0xC8), post-increment modes, indirect addressing

**Registers:**

- PC (Program Counter), FLAGS
- I[4] (Index registers), A[4] (Address registers), E[4] (Extension registers)
- L (Level), B (Base), R (Return)
- Stack: TOS, LL, HL, THA
- Table registers: OTE1/2, CTE1/2, MTE1/2, TEMM1/2
