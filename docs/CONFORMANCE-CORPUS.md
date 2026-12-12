# The ND500 Conformance Corpus (`test/nd500-conformance.json`)

What the test file is, what a case can say, and the rules for adding cases. How to make
the file again from RetroCore is in `CLAUDE.md`, "Regenerating Tests". Moved here
2026-12-12 from the corpus hand-over of 2026-08-08 (deleted); counts below are from that
day unless dated otherwise.

## What it is

One JSON file of single-instruction cases: set the machine to this state, run this one
instruction, expect this state and/or this trap condition. RetroCore's generators make
it; nd500x runs it (`test/test_conformance.c`, ctest `conformance`; the C# runner is
`TestComprehensiveExportAndRun.RunConformanceCorpus`). The expected values are worked
out by the generators (`FlagCalculator` and others), not by running either CPU - so a
generator bug gives a confidently wrong expectation, and an emulator can be "fixed" to
match it. That has happened.

Run: `./build/bin/test_conformance --continue` (does not stop at the first failure),
`--filter mul` (by instruction name). Always read the count, not only the colour: a case
that stops existing also leaves a green suite (that is how GETB had no case at all).

Old names (before 2026-08-08): `nd500_tests.json`, `test_instruction_validation.c`, ctest
`instruction_validation`, `Execute_Tests_From_Master_JSON`. Older notes in `docs/` keep
the old names on purpose.

## What a case can assert

```jsonc
{
  "name": "...",
  "assembly": "W1 GETB $2",
  "bytes": [ ... ],                 // assembled; a case that does not assemble is DROPPED
  "initial": { "regs": { ... }, "ram": [[addr, value], ...] },
  "final":   { "regs": { ... }, "ram": [ ... ] },
  "expectedTrap": "StackOverflow",  // token, LOSSY - see below
  "expectedTrapBits": 134217728,    // exact ND-500 trap condition mask, 64 bits
  "maxInstructions": 1,
  "requiresCallContext": true       // ENT* need a CALL before them or they raise ISE
}
```

A register not set in the case is absent from the JSON and is not compared, so a case can
assert only a trap condition - right when the manual names the condition but not what
the registers hold afterwards. Register keys: `i1-i4, a1-a4, e1-e4, pc, p, l, b, r, st,
st2, tos, ll`. `st2` carries XSE(32), IIC(33), IOS(34), ISE(35), PV(36) and the fault bits.

**RAM entries: byte or 32-bit is chosen by the VALUE.** In `test_conformance.c` a value
up to 255 is written as one byte, anything larger as a 32-bit big-endian word. A small
32-bit value therefore needs four byte entries: writing `MAXL = 4` as the number 4 puts
it in the top byte and gives 0x04000000.

## Trap condition bits (`src/cpu/cpu_protos.h`)

```
O    9   Integer Overflow          ATF  21  Address Trap Fetch
IVO 11   Invalid Operation         ATR  22  Address Trap Read
DZ  12   Divide by Zero            ATW  23  Address Trap Write
FU  13   Floating Underflow        AZ   24  Address Zero Access
FO  14   Floating Overflow         DR   25  Descriptor Range
BO  15   BCD Overflow              IX   26  Illegal Index
IOV 16   Illegal Operand Value     STO  27  Stack Overflow
SIT 17   Single Instruction Trap   STU  28  Stack Underflow
BT  18   Branch Trap               PRT  29  Programmed Trap
CT  19   Call Trap                 DT   30  Disable proc. switch Timeout
BPT 20   Breakpoint Trap           DE   31  Disable proc. switch Error

XSE 32  IIC 33  IOS 34  ISE 35  PV 36  THM 37  PGF 38  PWF 39  PRF 40  HF 41
```

ST1 = bits 0-31, ST2 = bits 32-41; ST1 flags and trap bits are the same bits
(`ND500_FLAG_O == TRAP_O == 1<<9`). NDIX arms `T_CMTE1 = 0xF413D800` (bits 11, 12, 14,
15, 16, 17, 20, 26, 28-31, not 9): reporting integer overflow as IVO(11) instead of O(9)
gives a guest a trap it expects to ignore. That was a real bug in about 15 places.

### The `expectedTrap` tokens are lossy

`DivisionByZero` DZ, `IllegalInstruction` IIC, `InstructionSequenceError` ISE,
`StackOverflow`/`StackUnderflow` STO/STU, `ProtectionViolation` PV, `IntegerOverflow` O
(added 2026-08-08), `Overflow` BO are one bit each. `FloatException` (IVO, FU or FO) and
`IllegalOperandValue` (IOV or IOS) are not. `ComprehensiveTestExporter.DeriveTrapBits`
gives 0 for those two on purpose: they are exactly where the emulators disagreed, and a
derived bit would bake in whichever CPU is wrong. A case that wants them pinned sets
`expectedTrapBits` itself, from the manual (IFSTGO's section says illegal operand value,
IOV 16; JUMPG's says illegal operand specifier, IOS 34).

Settled from the microcode (RetroCore, 2026-08-08): `FloatException` overflow rows are FO
(14), underflow rows FU (13); `IllegalOperandValue` rows are IOV (16) (the guard paths OR
the bit into MIC,STS); except TSET with a register operand, whose token is wrong - the
real trap is IOS (34), illegal operand specifier.

### Two channels

The trap channel (`expectedTrap` + `expectedTrapBits`) and the status channel (the
expected `st`). A condition that is ignorable and not enabled in OTE raises no trap and
only sets its ST1 bit - `neg` of the greatest negative integer pins O(9) through `st`
alone. The C runner's ignorable-trap scan is table-driven over O, IVO, DZ, FU, FO, BO,
IOV, STO, STU (it had no O(9) branch before 2026-08-08).

## The coverage gate

RetroCore `TrapConditionSpec.cs` holds the manual's own "Trap conditions:" line for each
of the 144 instructions that have one (from the manual text in
`docs/instructions/yaml/*.yaml`, ND's sentence kept word for word).
`TestND500_TrapCoverage.cs` scores the corpus against it with a ratchet
(`CoveredPairsBaseline`) and names every hole. 2026-08-08: 194 documented
(instruction, condition) pairs, 47 covered (30 by trap, 17 by ST only), 147 holes; the
ADDRESSING family (ATF/ATR/ATW + PRT + PGF) needs MMU state and is reported, not gated.
The `if*go` mnemonics other than `ifstgo`/`if-stgo` cannot express IOV: the manual's rule
is about the status-bit form, which in this assembler is the separate `ifstgo` mnemonic.

## How a trap case is justified

Every documented-trap case quotes the manual sentence next to it in the generator, e.g.
`/` overflow (11.4: "Integer overflow occurs if and only if the largest possible negative
integer is divided by -1"); INIT stack overflow (13.9: "greater than or equal to" - both
the equal and the greater case are generated, because `>` for `>=` fails only the equal
one); IFSTGO bit numbers 30 and 31 (range 0 to 29). Where the manual names the condition
but not the result, the case asserts the condition and nothing else. ENTM borrows INIT's
rule (same three operands, no rule of its own in the manual) - marked as reasoning in the
code; settle it before "fixing" either emulator if they disagree.

## Rulings (owner, 2026-08-08)

- Fix the data (`instructions.json`), not the framework or one generator.
- Fix DIV2/DIV3 signed division properly and check all scenarios.
- Settle the ambiguous IVO/IOV cases from the oracle, after checking the oracle result is
  understood and right.
- Name: ND500 Conformance Corpus.

## Defects seen 2026-08-08 in the generators (not checked since)

- `variantNumber` was used as the data type (0=BY .. 4=D) for 45 mnemonics whose variants
  are not data types (GETB, ADDC/SUBC, INVC, CHAIN, PWCONV, PHYLADR, UDIV/UMUL, RIOM, the
  transcendentals, the CONR and CONV groups, AND/INV/OR/XOR/RDUS). Most of the ~1708
  dropped scenarios per run come from it. `variantNumber` is NOT free to renumber: the
  assembler (`OpcodeTable.cs`) sizes the LOOP displacement from it (`:B` forms are
  variants 0-4, `:H` 5-9). The safe fix is a separate per-variant `dataType` field.
- `CreateDiv2Scenario`/`CreateDiv3Scenario` computed the quotient unsigned; `int.MinValue
  / -1` throws in C#, so the signed path needs a special case.
- The `i < 5` caps in `GenerateAdd2Scenarios` and the others stop before the extremes, so
  ADD2/MUL2/DIV2/DIV3 had no O(9) case.
- The old `Getb_LogSize*` scenarios never set TOS and expect "returns 0, Z set": not from
  the manual.
- DIV4 settled from the microcode: quotient to the third operand, remainder to Rn with C
  truncation (-24/10 = -2 rem -4), a BY1 register write stores the low byte only.

## Gotchas

- RetroCore C# sources are LF; writing CRLF once made a 5,824-line false diff.
- Read the code, not the file header: `Abs.c`'s header quotes "S=0 always", and a
  microcode ruling twenty lines below proves that wrong.
- The 1988 NDIX guest tty has a small input buffer (a ~250-character line hangs it until
  Ctrl-C), and its `ping` has no `-c` (`ping -c 3 host` pings a host named "3").
