# C# (RetroCore) sync backlog

The single ledger of nd500x changes not yet mirrored to the RetroCore C#
emulator. The per-fix detail docs are `docs/SYNC-*.md` in this repo (or a section at the end of
this file) and the
numbered items in the shared rolling file
`$ND500_TESTDATA/retrocore-mon-fixes.md` (C#-bound MON/CPU notes go THERE,
never as new docs inside the RetroCore repo).

Rules:
- APPEND one line here at the time of every nd500x commit that changes
  CPU, MMU, trap, or MON behavior. Status starts as `open`.
- Mark `done` (with the RetroCore commit) when the C# side has the fix;
  do not delete lines.
- This file is the answer to "how far behind is C#" - if it cannot answer
  that, it has not been maintained.

Format: `| date | nd500x commit | what changed | detail doc / shared-file item | status |`

## Ledger

| Date | nd500x commit | Change | Detail | Status |
|---|---|---|---|---|
| (pre-2026-08-08) | various | Float arithmetic fixes | this file, "Float rows 23 and 24: what the detail notes held" | **done in C#, checked 2026-08-17** - the rebased codec (`ReadOperandAsIeeeFloat`/`WriteOperandFromIeeeFloat`) is used by 13 ND-500 files and every ARITHMETIC file is committed; no longer a name-level guess |
| (pre-2026-08-08) | various | Float native bias-256 rebase | this file, "Float rows 23 and 24: what the detail notes held" | **done in C#, checked 2026-08-17** - same codec, same files; the doc's "not yet committed pending regen" note is stale |
| (pre-2026-08-08) | various | MON 257B FOPEN present in SINTRAN L | this file, "Row 25: MON 257B FOPEN in SINTRAN L" | **done in C#, checked 2026-08-17** - `MON_257_FOPEN.cs` really searches file numbers 64..127 and writes FileNo/AccessCode/DevNo. Both emulators have since replaced the status-based MOINF with the SAME carved L07 MCTAB table, so the doc's step 1 (flip a status flag so MOINF reports 257B present) is superseded on BOTH sides |
| (pre-2026-08-08) | various | STRING wrong-instruction fixes | docs/SYNC-STRING-WRONG-INSTRUCTION-FIXES.md | **done in C#, checked 2026-08-17** - Sscan/Sspan/Smatch/Scopt committed in `a72d1f33f` and Scpuno in `1defdb121`; that later commit also shares one descriptor-address helper, which settles the doc's OPEN VERIFICATION ITEM (effective_address vs ReadOperandValue). The doc's "DONE (subagent), uncommitted" note is stale |
| 2026-08-08 | ndmonlib `97a2a22` + pointer bump | MON 113B CLOCK returned `tm_year % 100`; now writes the full year. **INFERRED, not proven** | shared-file item 13 | **done** - `MON_113_CLOCK.cs:100` writes `now.Year` and carries the same "INFERRED, not proven" note |
| 2026-08-06 | `8a46aaf`, `712ba00` | SOLO/TUTTI: the 256-cycle DT timeout, DE on a non-ignorable trap inside PSD, and ignorable traps suppressed inside PSD | this file, SOLO/TUTTI section below | **done in C#** - RetroCore `13e9c0ef7`: all four rules ported (repeat-SOLO no longer traps immediately and does not restart the clock; the 256-cycle DT timeout now exists at all - `ProcessSwitchTimeoutCounter` was written in two places and read in none; DE alongside a non-ignorable trap; ignorable traps suppressed while PSD). Timeout check runs BEFORE the ignorable check, mirroring cpu.c:768. Builds clean, full ND500 suite 2090 passed / 15 failed, all 15 pre-existing Windows-absolute-path lookups (`E:\`, `D:\`) that cannot resolve from WSL |
| 2026-08-09 | `ea4ed54` | **nd500x bugs found by using the ND-5000 microcode as the oracle:** a repeated SOLO restarted the timeout; TUTTI wrongly required privilege while SOLO did not; two blocks of invented prose in `Solo.c`. All fixed, `test_solo_traps` 12 -> 19 cases | `docs/SPEC-CORPUS-SOLO-TUTTI-DT-DE.md` | **done (nd500x)** |
| 2026-08-11 | ndmonlib 300B/301B | MON 300B EUSEL and 301B DUSEL implemented against ND-860228-2 p.442/p.490, and moved off the same `NOT_IMPLEMENTED` hard stop. The body pages settle an architecture split the overview tables get backwards: 300B/301B are the ND-100 form, 405B USTBRK the ND-500 form of one facility, over one per-terminal state | shared-file item 18 | **done in C#** - RetroCore `33359efb8`: both implemented against the same per-terminal state 405B uses, registered with parameter lists and status InProgress (the async ESCAPE->transfer is still undelivered on both sides). 405B's own status corrected Validated -> InProgress in the same commit. Builds clean |
| 2026-08-11 | ndmonlib `34f034d` + registry status | MON 405B USTRK implemented, and its registry entry moved off `MON_STATUS_NOT_IMPLEMENTED`, which `mon_dispatch.c:173` enforces BEFORE the handler runs - the working handler was unreachable and 405B hard-stopped. Verified with `ND500X_MONLOG=1`: SUCCESS, and `Nll:` commands complete | shared-file item 17 | **done** - C# handler already matched; `SintranEmulation.Definitions.cs:313` corrected `Validated` -> `InProgress`. Open question in item 17: C# gates only on `Handler == null` and never consults the status flag, so the two dispatchers enforce different rules |
| 2026-08-17 | ndmonlib `2cddec3` + nd500x `ccaff3c` | MON 50B/43B: a sequential-write (access 0) open resets this session's max byte pointer and CLOSE truncates the host file to it, carved from the SINTRAN L file system segment (`SOFT@066123B` sets it to -1 for access 0 alone; `FCL2@070132B` stores it into object entry word 62B). Open still does NOT truncate - mode is `"r+b"`, never `"wb"`. Also: three write handlers (2B, 24B, 504B) did not maintain the length, and the exit close-all path applied no length at all | shared-file item 19 | **done and VERIFIED in C#** - RetroCore `80d107f12` on `ethernet-ii-controller-fixes`: builds with 0 errors, ND500 Sintran tests 152 passed / 0 failed. C# DID have the data-loss bug: `OpenFileTable.GetFileOpenParams` mapped access 0 to `FileMode.Create`. Now `OpenOrCreate/ReadWrite` plus a `SeqWriteLength` flag applied by the close-time `SetLength` that already served SMAX; `WriteByte` (which 2B/24B/504B all funnel through) and 120B WFILE both call the new `OpenFileTable.NoteWrite`. `CloseAllForExit` already routed through `entry.Close()`, so C# needed no separate exit-path fix. Two WSL traps found on the way, worth knowing for any future C# sync from this side: `dotnet test` cannot restore in WSL because the repo's NuGet configuration lists a Windows-only fallback folder (`C:\Program Files (x86)\Microsoft Visual Studio\Shared\NuGetPackages`), so run `dotnet vstest` against the built assembly instead; and an Access-denied writing into `obj/` is transient locking by a Windows-side build, not a permission problem - a retry cleared it |
| 2026-08-17 | ndmonlib `7cdaff1` + nd500x `5c0d1ec` | **Regression tests** for the three bugs found today: MON 50B reporting 076B (not 056B) for a quoted create over an existing file; 2B OUTBT writes surviving the close-time truncation (a write path that forgets `mon_file_note_write` cuts its output to zero); and `mon_console_take_pushback` handing back the byte the ESCAPE poll peeked. Each proven to FAIL without its fix | this file | **both sides now** - nd500x tests run green (ctest 39/39); the C# equivalents are RetroCore `44b74908f` + `22890c6ca` and they COMPILE AND PASS from WSL - 43/43, and the truncation case was checked by putting the bug back. C# coverage: all four SOLO/TUTTI rules, the access-0 open/close truncation semantics including the segment-mapped exemption, and MON 300B/301B with the stored-address-survives-OFF assertion |
| 2026-08-09 | n/a - corpus defect | `tutti_Default` expects IIC. TUTTI is not privileged; the expectation comes from a SYSTEM-class catch-all at `ComprehensiveSystemGenerator.cs:805` and contradicts RetroCore's own `Tutti.cs` and `TrapConditionSpec.cs:621`. Quarantined in `test_conformance.c` | `docs/SPEC-CORPUS-SOLO-TUTTI-DT-DE.md` | **fixed in C#, COMPILES** (RetroCore `e5d0bd3b5`, verified in `365959a74`): the SYSTEM catch-all now consults an explicit unprivileged set (TUTTI only - instructions.json has no privilege flag, so anything else would be a guess). **CLOSED 2026-08-17**: corpus regenerated from WSL and installed (nd500x `e7a684e`), and the set was completed to all four affected instructions - `dcc`, `pcc` and `ddirt` had the same catch-all expectation, with manual/control-store evidence that nd500x's quarantine already carried (RetroCore `672b89e0a`). `conformance_quarantine[]` is now EMPTY; test_conformance reports 40,082 passed / 0 failed / 0 quarantined |
| 2026-09-15 | (this change, uncommitted at writing) | Monitor shell runs OLD-FORMAT domains (`:PSEG`+`:DSEG` via `DESCRIPTION-FILE:DESC`) directly: `ndlib_load_old_domain` stages them as a :DOM image; values reproduce CONVERT-DOM-A03 output byte for byte on two conversions; ENABLEINT->OTE is `<<9` / `>>23` from ONE non-zero witness | this file, "Row 35: old-format domains (:PSEG + :DSEG + DESC)" | open - C# reads :DOM only |
| 2026-09-18 | `22e855d` | Data status bits an instruction does not name are now reset (manual 6.5.1): the Z/S helpers clear C and O; "/", ABS, IXI, MUL4, DIV4, PWCONV, WPCONV, TSET, STZ, CLEBI, SETBI, PCOMP given the missing reset; SHR keeps K; float TEST clears C. Found by the corpus flag-preset twins (RetroCore `7c0170554`) | shared-file item 22 | ported |
| 2026-09-18 | `654d6d7` `a23301c` `486b367` `053ef24` | Microcode sweep findings, ruled on the manual and the B30 listing: DIV4 BY/H remainder zero-filled; F/D divide rounds by 7.2.7; float -0 store Z from the bit pattern, TEST -0 is Z only; SFILLN/SMOVN typed elements and Z=1 on m done, SFILL/SFILLN F/D fill from A/E:A, DR trap (new) on a start outside the string; string descriptors keep all 32 count bits. Corpus from RetroCore `d21cd2bef` | shared-file item 23 | ported |
| 2026-09-18 | `cb233b5` `c594c1b` | Decimal instructions (chapter 17) rewritten from the manual: descriptor SGN 26-24 / SC 23-16 signed / FW 15-0 (was SC 23-18, FW 17-13), exact 31-digit arithmetic, scaling, rounding, BO keeping signed low digits, IVO on bad digits/signs and the scaling-difference restriction, DR on FW=0; 374 manual-derived vectors (RetroCore `0bad65b87`) | shared-file item 24 | ported |
| 2026-09-18 | `63ea9b4` | FREEB takes the element's address (LADDR), not the word at it; register/constant element is IOS | shared-file item 25 | ported |
| 2026-09-18 | `4fa9f67` `5192061` `233c4cb` `ad812c8` `29f4cf4` | Found by the new manual-derived cases: CLR resets C/S/O; F INT/INTR read A (were reading I) and compute exactly; AXI 0**-n is IOV with the largest number (was IVO, 0); PSUM C is the adder carry (was set for every negative result); SMVWH Z=1 on source empty / dest full; SLOCA resets C/O | shared-file item 26 | ported |
| 2026-09-18 | `ed40151` | Special register stores/loads (CED CAD PS TOS THA OTE MTE CTE TEMM P =:, A1..A4 :=/=:) reset C and O; P=: stores the address of the P=: instruction | shared-file item 27 | ported |
| 2026-09-19 | `14a9000` | F/D ADD SUB MUL DIV MULAD (all operand forms) exact with manual 7.2.7 rounding (were host IEEE); FO stores the largest value, FU a signed zero; exponent-0 divisor is DZ; MULAD two rounded steps; F COMP and F/D COMP2 are float compares (COMPF/COMP2F/COMP2D): Z/S from the exact difference, C=0, FU/FO cleared | shared-file item 28 | ported |
| 2026-09-19 | `2128f1f` | F SIN COS TAN ASIN ACOS ATAN ATAN2 EXP ALOG ALOG2 ALOG10 computed as the B30 microcode does (was host maths); SQRT exactly rounded; IVO exits per microcode; trap_invalid_operation sets the IVO status bit | shared-file item 29 | ported |
| 2026-09-19 | `74160d6` | W WDUS is 0xFEE0..3 (was the H opcodes); PHYLADR ST,SAVA (Z,S; C,O reset) and IOS on a register operand; RWIP/RPGU reset S,C,O; RetroCore assembler encoded every RDUS as BI and WDUS H/W as BY | shared-file item 30 | ported |
| 2026-09-19 | `391fda5` | SREGBL/LREGBL/SCNTXT/LCNTXT mask bits: bit 16 = STS (ST1+ST2), 17-23 = PS TOS LL HL THA CED CAD, 24 MIC, 25-28 OTE CTE MTE TEMM (were one bit too high from PS up); SREGBL does not reduce the mask | shared-file item 31 | ported |
| 2026-09-19 | `e55ad84` | LCNTXT: a nonzero address is the context block itself; only address 0 means (process+1)*400B + OS base (was always added) | shared-file item 31 | ported |
| 2026-09-19 | `7ef4249` | SVERS stores the B30 version 0x00002E9A with ST,SAVA (was 0x00010000, C/O kept) | shared-file item 31 | ported |
| 2026-09-19 | `a7bc95d` | PS := privileged, keeps PS high 16 bits, takes operand low 16, no status (was: all 32 bits, Z/S, any mode) | shared-file item 31 | ported |
| 2026-09-19 | `34c14b7` | RPHS/WPHS status ST,SAVA on I1 (Z, S; C, O reset; was Z only) | shared-file item 31 | ported |
| 2026-09-19 | `9a1d2b4` | D SIN COS TAN ASIN ACOS ATAN ATAN2 EXP ALOG ALOG2 ALOG10 computed as the B30 microcode does (was host maths): two-part argument reduction XREDU_D, POLLYD/RAPPD polynomials, exact DIV_64; one implementation for F and D; D SQRT confirmed correctly rounded | shared-file item 32 | ported |
| 2026-09-20 | `f258df5` | CPU reset clears the trap handler bookkeeping (in_trap_handler and the saved trap fields); a RETT after a reset was accepted as a handler return | shared-file item 34 | ported |
| 2026-09-20 | `db5f731` | Integer divide by zero as B30 DIV_INT leaves it, for / DIV2 DIV3 DIV4 UDIV: quotient = greatest value with the dividend's sign, 0 for 0/0 (was greatest positive), stored by all five (DIV2 DIV3 DIV4 UDIV stored nothing); Z S C O reset, then DZ with S or Z; DIV4 and UDIV remainder 0 | shared-file item 34 | ported |
| 2026-10-03 | `86c77be` | The five ACCP commands that return data answered with the measured bytes: RASTS, RSSYSPAR, PRGMVERS, RECO, READSELFT | this file | open - RetroCore already has these; nd500x was the side missing them |
| 2026-10-03 | `9a46727` | ALIVE (037B) answered from the microprogram flip-flop in the dispatcher, not from the guard table, because the real card naks 7 from a hardware alive signal | this file | open - ported FROM RetroCore `AccpCommandGuards.cs:75` |
| 2026-10-03 | `a9406bc` | BMOVE must not abort on the host's run_flag. Only a trap or an aborted instruction stops the copy; testing run_flag made BMOVE a no-op whenever the embedding had not set it, and the swapper's copy wrote nothing | this file | open - RetroCore tests the trap state, so this closes a gap on the nd500x side only |
| 2026-10-03 | `ba28998` | Read ONE physical segment table, not two. Both MMU walks now agree on `cpu->PSTP != 0` as the published-table test, so the PSN-rooted walk no longer fell back to the shadow table while the other walk used the guest's | this file | open |
| 2026-10-03 | `8f0328c` | Diagnostic only, no behaviour change: NDBUS_POOL_WWATCH_BYTE names every non-CPU writer of an MPM-5 pool cell. Reads the environment directly, which the settings_no_getenv gate forbids in src/cpu and src/machine but does not cover in src/ndbus | this file | open - belongs in Nd500Settings if it stays |
| 2026-10-03 | `7b38055` | `ndbus_micfu_is_continue()` / `ndbus_micfu_is_start_class()`: 3MONCO and 3TRACO resume the loaded process, 3START and MSG_STARTP0 never do. A monitor stop leaves through CALL_MON -> SET_IDLE, so the IDLE loop at 0o24724-25 skips CNTXTSAVE and CNTXTLOAD reads the block SINTRAN just filled | this file | open - the RULE comes FROM RetroCore `Nd5000CpuProcessBridge.cs`, where it is env-gated as RETROCORE_ND5000_START_NOPROC; nd500x states it unconditionally |
| 2026-12-31 | (this commit) | Operand values an instruction can not use: GETBI, PUTBI, SETBI, CLEBI with a bit number outside the operand leave the status the microprogram leaves (GETBI also 0 in the register); SHL, SHA, SHR with a count of the operand size or more set Z and S from the unchanged operand; IF -ST GO:B and :H with a bit number outside 0 to 29 jump and set IOV; CHAIN tests the address within the segment, ends on a zero without IOV, loads the start address for a negative count; F and D PSUM and DECR are computed exactly, no host double. Words in the sources; `test_operand_values`, `test_exact_double_steps` | RetroCore `cced9ba5` and `aeef0511` (SHL, SHA, SHR status, CHAIN with a negative count, and the segment part of the CHAIN test were still open there on this day) | partly in C# |
| 2026-12-31 | (this commit) | An instruction replaces the data status bits it has (manual 6.4, 6.5, "Data status bits" of each section): the bits it does not set are off afterwards, not left from the instruction before. One table, `src/cpu/nd500_replaced_status.c`, handler to bits, applied before the handler runs; a trap that stops the instruction puts them back. ST1:= loads Z S C O K and the trap bits of the operand; OTE1:=, OTE2:=, SETE, CLTE share one rule for a bit the MTE or TEMM does not allow. `test_status_replaced` runs every corpus case with the status off and on | RetroCore `CpuND500.ReplacedStatus.cs`; there IF ST GO 16 resets IOV before it tests it, and SCOPT, SSPAR, SLOCA leave DR alone | in C#, those two open |
| 2026-12-31 | (this commit) | Results at the ends of the range: LOOP and LOOPI set Z and S of the index, a step of zero is IOV in F and D too, F and D loops calculate in the numbers of the machine with the constants of Table 13; GETBF and PUTBF set Z and S of the field at every width, take a field of 32 bits, and set IOV outside; BY and H +, -, NEG, ABS take only their own bits of a register; conversions to BY, H and W store the low part and set Z, S and O, W HCONV too; W FCONR rounds once; INVC carry and overflow; CIND keeps the overflow of every step. `test_instruction_results` | RetroCore `ce1815e2`, partly: there W HCONV without O and GETBF status are held for the ND-5000, F and D HCONV and D WCONV store nothing on overflow, F WCONV has no overflow, CIND looks at the last result only | partly in C# |
| 2026-12-31 | (this commit) | Endings of string instructions and returns: SCOPA, SCOPT and SSPAR set DR when a pointer is outside its string; SSPAR and SCHPAR look at the mode after that and an illegal one is IOV; SLOCA outside has Z off; SMVTR takes care of overlap. RET, RETK, IF K RET, RETB, RETBK and RETD share one end: PREVB or RETA zero is the calling domain or STU, and with STU not enabled the return is done; RETB and RETBK set K first and release the block before the test; IF K RET resets STU. ENTT sets L to 0. `test_string_endings`, `test_subroutine_returns` | RetroCore: strings there already; the returns and L after ENTT are open there (RET with a zero PREVB goes on after the RET, `Entt.cs` sets L to B.SP) | strings yes, returns no |
| 2026-12-31 | `9d92724` | BMOVE clears K; SMOVN K 0 when both strings end together; RETB, RETBK, FREEB release without testing B, the address, TOS or the log size; test cases by class of input | commit message | **done in C#** - RetroCore `0a95adaa` (cases `de9ac1ea`, `0a95adaa`) |
| 2027-01-01 | `f9a5c60` | Descriptor addressing: element, count of the index register, K, bit 25 and its trap; operands addressed at their own type; illegal prefixes give 34 | commit message | **done in C#** - RetroCore `3c361986` |
| 2027-01-01 | `12d5a3b` | Traps after the manual and the microprogram: which instruction a trap names, the end of an instruction, AZ, 37 for a missing handler, ENTT, the return instructions | commit message | **done in C#** - RetroCore `3c361986` |
| 2027-01-01 | the commit of this row | ALT operands; an operand the addressing does not permit gives 34; LREGBL without privilege; SETE and CLTE of a bit that does not change; MOVE has its status before the store; 119,640 test cases | commit message | **done in C#** - RetroCore `3c361986` |
| 2027-01-01 | `37f7455` | A fault in the entry instruction of a call restarts the process at the CALL; a run flag left at 0 does not stop the processor in front of a trap handler | commit message | **done in C#** - RetroCore `3c361986`, `55e5f03b` |
| 2027-01-01 | `677aa07` | RETT takes only some status bits from the frame; a trap report carries the trapping address and the restart address; the walk to the mother domain asks her CTE and her own in-handler flag and loads her THA; RETT clears the in-handler flag in the domain of the handler; 119,643 test cases. nd500x acts as an ND-5000 here: the other RETT mask and the second SOLO of the ND-500 are only in the C# processor | commit message; `test_rett_status`, `test_mother_domain` | **done in C#** - RetroCore `55e5f03b` |
| 2027-01-01 | the commit of this row | Calls into another domain: a trap before ENTM is done belongs to the domain of the caller and names the CALL; the save area is written at the end of ENTM, and a domain that is already called, a routine number past the vector and a first instruction other than ENTM give 35; PREVB, RETA and L are 0; TOS, LL and HL go to the table of the domain that is left and come from that of the domain entered; CALL looks up the segment in the same table as every other access | commit message; `test_domain_call` | **not in C#** - the C# processor has no calls into another domain |

## Backlog state as of 2026-08-09 - AUDITED

**The old "C# is far behind on CPU/MON fixes" claim is WRONG and has been
withdrawn.** It was recorded in 2026-07 and was never re-checked. RetroCore
has been tracking nd500x closely and has its own explicit porting commits,
for example "MON port: add the 27 handlers nd500x has and C# did not, plus
the 46-vs-24 sweep" and "ND-500 SINTRAN: port the monitor calls nd500x
implements, and CHAIN's IOV" (both 2026-07-30/08-03).

### What the audit did

Took the 203 nd500x commits since 2026-07-01 touching `src/cpu/instructions`,
`nd500_mmu.c`, `cpu.c`, `cpu_instr.c`, `nd500_domain.c`, `src/libmon` or
`external/ndmonlib`. Dropped the ones with no distinctive identifier and the
NDIX/Windows/tty/debug-only ones, leaving 142. For each, checked whether its
distinctive tokens (instruction mnemonics, MON numbers) appear anywhere in the
RetroCore log since 2026-06-25. **124 of 142 matched.** The 18 that did not
were then grepped against the RetroCore ND-500 source directly.

### SOLO/TUTTI - read line by line against the manual, and it goes BOTH ways

An earlier version of this section claimed C# "only resets a counter" and had
no PSD at all. **That was wrong** - it came from grepping for
`ProcessSwitchTimeoutCounter` and missing `regs.ST.PSD = true`. Corrected
2026-08-09 by reading `Solo.cs`, `Tutti.cs`, every `.PSD` and every `DT`/`DE`
write in the solution, and checking each rule against
`docs/ND-05.009.4 EN ND-500 Reference Manual.md` ch.16.1-16.2 and ch.6.5.4
rather than against either emulator.

Both sides set PSD in SOLO and clear it in TUTTI. The differences:

| Manual rule (ch.16.1 / 6.5.4) | nd500x | C# |
|---|---|---|
| ">256 cycles with PSD set -> DT", privileged unlimited | yes, `check_solo_timeout()` `cpu.c:1397`, counts macroinstruction cycles per ch.16.1's ND-5000 wording | **no** - `ProcessSwitchTimeoutCounter` is set to 0 in `Solo.cs:66` / `Tutti.cs:54` and read nowhere; nothing increments it |
| "Non-ignorable and fatal traps cause a disable process switch error trap" (DE) | yes, `cpu.c:1266`, raised alongside the provoking trap | **no** - the only `TrapCondition.DE` in the solution is a test setting the flag |
| "Ignorable trap conditions are ignored in SOLO-TUTTI sequences regardless of enabling" | yes, `check_pending_traps()` returns early on PSD, `cpu.c:1462` | **no** - PSD is never read on the trap path |
| "Disable process switch timeout occurs if unprivileged users attempt to repeat SOLO's" | fixed `ea4ed54` - the timer is no longer restarted, so the repeat trips the original deadline | **wrong** - `Solo.cs:53-58` raises DT *immediately* on a nested SOLO |
| TUTTI is not privileged | fixed `ea4ed54` - the guard is gone | correct - `Tutti.cs` never enforced it |

**Settled by the ND-5000 control store, 2026-08-09**, after this section first
got the repeat-SOLO rule wrong in both directions. `SOLO_0` (004524) arms the
region by OR-ing a modus-register bit (004531/004532) and `TUTTI_0` clears it
unconditionally (004536). An OR is a level set and there is NO counter reset
anywhere in the SOLO path, so the timer runs from the FIRST SOLO of a region -
ch.16.1's repeat sentence is that consequence, not a separate check. So:

- **C# is wrong to trap immediately** on the nested SOLO: that fires two cycles
  into a region the manual allows to run 256. Replace it with "do not restart
  the timer", which needs the timeout from row 1 to exist first.
- **nd500x was wrong the other way** and re-stamped its start marker on every
  SOLO, so unprivileged code could hold the process switch disabled forever.
  Fixed.
- Neither instruction is privileged (manual marks privileged ones with an
  explicit "Privileged instruction" line; 16.1 and 16.2 have none, and TUTTI_0
  has no PIA test). nd500x wrongly guarded TUTTI while leaving SOLO open -
  fixed. C#'s code is right here; only its `Tutti.cs` comment is wrong.

Full derivation, the microwords, and the corpus cases:
`docs/SPEC-CORPUS-SOLO-TUTTI-DT-DE.md`.

### Spot-checked and genuinely mirrored

Of the other 17 no-token-match commits, these were read in the C# source and
are present, several citing the C fix by date:
`IFKGO` (`Instructions/BRANCH/Ifkgo.cs` branches from `fi.StartAddress` and
its comment names the 2026-07-09 C fix), `ENTB`
(`Instructionset.BuddySystem.cs`), MON 71B/72B `DESCF`/`EESCF`, MON 144B
`MAGTP`, MON 263B `GDEVT`, MON 321B `UEADM`, and MON 113B (above).

### Limits of this audit - read before trusting a row

- **A name match proves the subject was touched, not that the behavior
  agrees.** That was the state of this audit on 2026-08-09: rows read
  "present in C# (name-level)", meaning the identifier existed in RetroCore
  and nothing more.
  **Superseded 2026-08-17 - there are no name-level rows left.** The four
  that carried that marker were opened and checked: the float rows against
  the actual codec calls and their commits, MON 257B against the handler
  body (and both MOINF implementations, which have since converged on the
  same carved L07 MCTAB), and the STRING row against five committed files
  plus the later refactor that settled its open verification item. Two of
  those docs still say the C# side is "uncommitted" or "pending regen";
  both notes are stale, and the ledger rows now say so rather than the docs.
- **Grepping for one identifier is not reading the code.** The first version
  of the SOLO/TUTTI finding was wrong in both directions - it claimed C# had
  no PSD (it does) and missed that C# implements a rule nd500x lacks. The
  error came from searching for `ProcessSwitchTimeoutCounter` and treating
  three hits as the whole story. Open the file.
- Not covered, because C# has no equivalent subsystem and should not: the
  NDIX MON 600 front-end (`fecall`, `FE_READ`, `RETK`), nd500x debug knobs
  (`ND500X_NO_INVALID00`, `UDATADBG`) and nd500x-only performance work
  (the `TSB` translation cache, decoder indexing).
- Three MMU/CPU items were neither token-matched nor read, and are genuinely
  unknown: `94a603c` demand-grow in PS_ADI mode, `41cc67f` scntxt/lcntxt
  accessing the context block physically, and `43104be` the translation cache
  (which RetroCore has only noted as a "TLB aliasing hazard").
- RetroCore was audited at `ed00a037c` on branch `ethernet-ii-controller-fixes`.

## 2026-09-25 - three flag defects found by the ND-5000 microword engine

The ND-5000 status-register unification (shared ledger item 82, in the rolling
file named at the top of this document) made ST,LOAD the real macro-status
write. Three flag rules in nd500x are wrong against both the decoded B30
control store and our own hand-written manual notes. All three are flag-only;
no instruction's VALUE changes.

- `GETBF` must set Z = (extracted field == 0) and S = the field's LEFTMOST bit
  (bit fieldSize-1), and must CLEAR C and O. Today nd500x leaves the flags
  alone. `docs/instructions/asm/getbf.md` already states the rule.
- `PUTBF` S is the leftmost bit of the STORED FIELD, not the positioned
  field's bit 31. `docs/instructions/asm/putbf.md` already states the rule.
- `st1 :=` (load ST1) must load the condition flags out of the loaded word -
  Z bit 5, C bit 6, S bit 7, O bit 9 - because ST1 IS the status register. The
  store form `st1 =:` correctly leaves them alone (manual 16.8).

Also unported, and confirmed by audit on 2026-09-24 to need NO nd500x change:
ledger items 39-81 are microword-engine internals (microword field decode, AAP
delivery, EXUC sneak cycles, control-store addressing) with no counterpart in
this repo's functional C.

## Inline user buffer for the output monitor calls (2026-10-04)

Ported FROM the C# side, not to it - the reference already had this and this
emulator did not, which is the whole of the string-corruption symptom. Nothing
is owed to the C# side for the port itself.

One thing IS owed. The reference's `perform_block_copy` equivalent computes
`high_half` from the DESTINATION parity and then uses it to pick the SOURCE
half, in the odd-trailing-byte tail. That is a real one-byte defect and it is
shared by both emulators. It is not the string corruption - that was the
missing inline copy - but it is still wrong and still unfixed on both sides.

## DDIRT at the manual's opcode 0xFFFA (2026-10-30)

nd500x now also runs DDIRT at 0xFFFA (ND-500 Reference Manual ND-05.009.4, section 16.11),
with the same handler as 0xFE1E (the opcode in the NDIX-C assembler tables). Rows added in
`src/cpu/nd500_instructions.c`; the handler is unchanged (a no-op without a cache). The
ND-5000 microcode maps both opcodes to the routine DCDUMP; which one the hardware uses is an
open question for the CPU designer. The C# emulator is owed the same second opcode, if it
does not have it (not checked).

## PLCCN and ENTIER, settled parts only (2026-10-30)

nd500x now runs PLCCN (0xFFFD) and ENTIER (0xFDC7 F, 0xFDC8 D) from the manual's opcodes
(ND-05.009.4 sections 15.15 and 10.37). Rows and dispatch entries in
`src/cpu/nd500_instructions.c`, handlers in `src/cpu/instructions/SYSTEM/Plccn.c` and
`src/cpu/instructions/FLOAT_MATH/Entier.c`, and the decoder in `src/cpu/cpu_instr.c`
(`operand_data_type`) addresses the ENTIER destination as a word. PLCCN: N = u-l+1 (0 when
negative), A = a + 4*l, Z from N, S from N, O and C reset. ENTIER: floor, O when outside 32
bits (result clamped, no trap). Unsettled and marked in the handlers: PLCCN descriptor byte
offsets and S, ENTIER value on overflow. The C# emulator is owed the same, if it does not have
it (not checked). Test: `test/test_plccn_entier.c`.

## allowedModes of instructions.json (2026-11-01)

`docs/instructions/instructions.json`: the `allowedModes` lists of 927 entries (1493 lists) went
from 6 modes to the 10 modes of the manual's Figure 29 (ND-05.009.4 8.2.1), by adding
LOCAL_POST_INDEXED, LOCAL_INDIRECT, LOCAL_INDIRECT_PI and ABSOLUTE_PI. The lists now equal the
output of `nd500-opcodes`. RIOM, RPHS and WPHS were left as they were (see items 9 and 10 in
`docs/ND5000-87-EXTENSION-PLAN.md`). Nothing else in the file changed. If the C# side reads
`allowedModes`, it is owed the same four modes on those operands (not checked).

## C# emulator and the '87 extension, checked 2026-11-02

Searched the RetroCore checkout (Emulated.HW/ND/CPU/ND500/Instructions and the ND5000 and ND500UC
packages). The functional CpuND500 has Clinit.cs, Clread.cs, Rext.cs, Wext.cs, Ddirt.cs, Rphs.cs
and Wphs.cs, and has NO PLCCN and NO ENTIER (no source file, no dispatch entry). Emulated.Tests.ND500
Instructions/TestND500_GenerateComprehensiveTests.cs lists both in Extension1987Mnemonics, so the
generators skip them and the shared corpus never had a case for them. Also found there: the comment
in Instructions/SYSTEM/Pcc.cs gives PCC as hex 0xFFFD; the manual's PCC is 0xFF14 and 0xFFFD is
PLCCN (not changed, not checked further). The C# side was owed PLCCN, ENTIER and DDIRT at 0xFFFA; all three are now added there (2026-11-02).

`tools/gen_87_cases.py` adds 35 cases named `Ext87_*` to `test/nd500-conformance.json` (PLCCN,
F and D ENTIER, DDIRT at 0xFFFA, CLINIT, CLREAD, and the privilege trap of REXT and WEXT), the same
way `tools/gen_float_const_cases.py` adds `FConst_*`. A corpus regenerated from the C# generators
dropped them until RetroCore d6f87e4c8 (2026-12-12), which ports both scripts to C# (ScriptCaseGenerators.cs); a full export now holds them and the file is a fresh export. test_corpus_coverage baselines: instructions
241 -> 247, opcodes 495 -> 509.

Why the negative-test sample of the file changed at 4b4cf49 (7,517 -> 7,522, different from the
713th negative case on). RetroCore's NegativeTestGenerator (ComprehensiveTestFramework.cs) draws one
number from a static Random(42) for every positive case that expects no trap, in the order the cases
are made, and keeps the case when the number is below 0.05. A case that turns into a trap case
therefore takes one draw out, and every sample after it moves. Checked on the two files: the first
712 negatives are equal; the old 713th is Mul_ABSOLUTE_PI_Disp4096_Idx0, the new one
Mul_ABSOLUTE_PI_Disp4096_Idx1 (one draw later); between the last equal one (Mul_MulPair_13_3_FE, file
place 4477) and Idx0 (4501) the only trap case is Mul_MulOverflow_BY_V0_1000 (4486, IOS). That case
became a trap case in RetroCore 070472781 (2026-11-23, Table 13 constant traps, "corpus keeps
trapping cases as trap cases"), and nd500x 097f181 took it over by hand (the BY1 * 4096 cases, four
Mul_MulOverflow_1000_FlagsPreset negatives deleted) without drawing the sample again; every file
from 097f181 to 0cffec9 has the same 7,517 negatives. Not done: an export made at 070472781 and at
the commit before it, which would show the shift on its own.

## Float rows 23 and 24: what the detail notes held (moved 2026-12-12)

The two detail notes (float arithmetic fixes, 2026-07-19, and the native rebase) were
deleted; both sides are done. What they held that the code does not say by itself:

- The F/D forms of ADD3, SUB2, SUB3, MUL2, MUL3, MULAD, DIV2, DIV3 were silent no-ops
  (marked `[DEFERRED]`); SET1 F/D wrote the integer 1 instead of 1.0; F/D TEST ran the
  integer Z/S helper. Microcode places (ND-5000 MICRO-5800-A30): ADD3F 002177, ADD3D 002221,
  SUB2F 002234, SUB3F 002241, MUL2F 002360, MULADF 002633, MULADD 002635, SET1F 000326,
  SET1D 000330, F TEST 000252, D TEST 000253. Float status is written by `ST,SAVF`: Z, S,
  FU/FO as they happen; C and O cleared (the manual's rule for bits an instruction does
  not name).
- ND-500 floats are the NATIVE bias-256 format (manual 2.5.1.4 and 2.5.3.6), not IEEE:
  sign, 9-bit exponent biased 256, mantissa in [0.5, 1) (F 22 bits + hidden 1, D 54
  bits); exponent field 0 = exactly zero; range about 8.6e-78 to 5.8e76. FU = the
  exponent field would be below 1 (store zero, keep the sign, Z set); FO = above 511
  (store the largest magnitude, keep the sign). The first fix read raw IEEE bits; it was
  rebased to native in the shared helpers, and the old narrow IEEE converters, which also
  disagreed between C and C# on denormals, now go through the full-range codec
  (`nd500_native_single_to_double` and the others in `src/cpu/instruction_helpers.c`;
  C# `ND500Float.NativeToDouble`/`FromDoubleNative`). FU/FO come from the codec's
  exponent range, not from host `isinf` or 1e-38.
- On FU the stored result is native zero, so Z is set together with FU (under the IEEE
  reading it was a non-zero denormal). Only reached on the FU trap path.
- ST bits: Z 0x20, C 0x40, S 0x80, O 0x200, DZ 0x1000, FU 0x2000, FO 0x4000, the same in
  both emulators.
- Trap cases that the generator now uses, with operands that can be loaded in native
  form: ADD3 5e76 + 5e76 -> FO; SUB2/SUB3 5e76 - (-5e76) -> FO; MUL 1e40*1e40 -> FO,
  1e-40*1e-40 -> FU; DIV 1e40/1e-40 -> FO, 1e-40/1e40 -> FU, x/0 -> DZ; MULAD with
  1e40/1e-40 and y=0. ADD/SUB have no FU case (only fragile near-cancellation reaches it).

## Row 25: MON 257B FOPEN in SINTRAN L (moved 2026-12-12)

- The ND Linker's OPEN-DOMAIN, right after it makes the .DOM file, asks 312B MOINF
  whether 257B exists. Present: it calls 257B FOPEN to get the file number of its
  already-open message file (UE-ERMSG-EN-C:ERR) before reading a message block.
  Absent: it opens the file again with 50B OPEN.
- 257B IS present in SINTRAN L: the monitor-call table MCTAB (`9MCTA` at 005620B in
  segment `044-S3IDPIT` of the L-VSX-500 carve; byte offset of entry N = 1824 + 2N)
  has 0x928A = 0111212B at 257B (MCTAB[312B] reads 032600B = MOINF, which checks the
  offset rule). K has 0x7278, M 0x2499; only K, L, M were checked.
- Handler contract as the linker calls it (5 arguments): FileName and FileType string
  descriptors in; FileNo (64..127), AccessCode (0 read, 1 write, 2 read and write) and
  DevNo (logical device for a peripheral file, else 0) out. Found: K set, values written.
  Not open: error 056B (NO SUCH FILE NAME), K clear, so the linker opens it itself. Access
  mode map: 0 and 5 -> 1; 1, 3, 7 -> 0; others -> 2. (That was the contract of 2026-07.
  The handler today, ndmonlib `src/handlers/mon_257B_OpenFileInfo.c`, also has a path
  measured on real SINTRAN that gives 255B FILE NOT OPEN for a file that exists but is
  not open; read the handler, not this line, for the current answer.)
- In the sandbox of 2026-07 FOPEN answered "not open" because start-up closed the message
  file that real SINTRAN keeps open; the linker opened it again and printed the same.

## Row 35: old-format domains (:PSEG + :DSEG + DESC) (moved 2026-12-12)

The nd500x shell runs a domain kept in the old form (`NAME:PSEG`, `NAME:DSEG`, `NAME:LINK`
and an entry in the owner's `DESCRIPTION-FILE:DESC`) by staging it as a :DOM image
(`ndlib_load_old_domain()`, `src/ndlib/ndlib_dom.c`; looked up from `stage_domain()` in
`src/frontend/nd500x/nd500x_shell.c`, the current user's DESC first, then SYSTEM's; exact
name only, no abbreviation). The DESC layout is `include/nd500_desc.h` (copy of
pcc-nd500's `src/include/nd500/desc.h`). The image equals what CONVERT-DOM-A03 writes,
checked byte for byte on two conversions:

| Field | DESC (LINKAGE-LOAD-H02) | Converted .DOM |
|---|---|---|
| start address | STADR 0xB0000DD1 | 0xD8: 0xB0000DD1 |
| THA | 0xB0215310 | 0xE0: 0xB0215310 |
| segment | PSEG/DSEG use 0x00400000 (bit 22) | segment table slot 22 |
| PROG | `.pseg` 123989 bytes (PLB 0 + PSIZE 123988 + 1) | seg 22 PROG 123989, FLA 0, ATT 0x10002000 |
| DATA | `.dseg` 2184977 bytes (DLB 75834 + DSIZE 2109142 + 1) | seg 22 DATA 2184977, FLA 0, ATT 0xE1002000 |
| trap enable | ENABLEINT 0x0FFE00AC | OTE1 (0xF0) 0xFC015800, OTE2 (0xEC) 0x0000001F |
| TEMM | - | TEMM1 (0x100) 0xFFFFFA00, TEMM2 (0xFC) 0x0000001F |

LED-B03 (start 0x08000004, THA 0x0806011C, bit 1 -> slot 1, ENABLEINT 0 -> OTE 0, same
TEMM) gave the same rules. What follows from it, and nothing more:

- The whole `.pseg` is the program image from offset 0, the whole `.dseg` the data image
  from offset 0 (DLB is not an offset). Segment number = the one set bit of the use maps.
- ENABLEINT -> OTE: every set bit moves 9 places up in the 64-bit OTE, so
  `OTE1 = ENABLEINT << 9`, `OTE2 = ENABLEINT >> 23`. Byte check on LINKAGE-LOAD-H02:
  bits 2, 3, 5, 7 -> OTE1 11, 12, 14, 16; 17-22 -> OTE1 26-31; 23-27 -> OTE2 0-4. ONE
  non-zero witness only; a second domain with a non-zero ENABLEINT would confirm or refute
  it.
- TEMM is copied as the constant seen in both; its meaning was not worked out. Header
  bytes 4-7 = 97, 3, 0xF8, 0.
- Refused, not guessed: a DESC with more than one segment entry per domain (the entry's
  segment-number field is not decoded; all 13 known DESC files have one); a segment file
  whose size is not PLB+PSIZE+1 / DLB+DSIZE+1; a missing segment file. Segment files are
  looked for in `<root>/<user>/`, then the DESC's own folder, then `<root>/SYSTEM/`.
- Checked 2026-09-15: LED-B03 from a DESC ran the same 507595 instructions and screen as
  the converted LED-NEW.DOM; LINKAGE-LOAD-H02 gave its `Nll:` prompt.
- For the C# side: read the DESC entry with the offsets in `include/nd500_desc.h`, load
  both files whole at offset 0 into the bitmap's segment slot, copy STADR/THA, OTE as
  above, refuse the same cases.


## ND-500 or ND-5000: the processor has a machine setting (2027-01-01)

Owner decision 2027-01-01: nd500x gets the same setting as RetroCore's processor
(`CpuND500.Generation`). Taken from RetroCore 25c1b6b6 and the commits before it.

`Nd500Generation` in `src/cpu/nd500_settings.h`, field `generation` in `Nd500Cpu`, set by
`nd500_cpu_init` from `nd500_settings()->generation`, kept by a reset. Default: ND-500.
`nd500x --cpu nd500|nd5000`, ini key `cpu`. The NDIX boot sets ND-5000 itself
(`nd500_ndix_boot.c`), and so does nd100x for the processor behind the octobus. The recorded
cases (`test/nd500-conformance.json`) are the ND-500's and run with the default.

Where the two machines differ in nd500x now, each with a check per machine in
`test/test_generation.c` unless another file is named:

| What | ND-500 | ND-5000 | Source |
|---|---|---|---|
| BI TEST, C | on | off | as RetroCore `Test.cs` |
| F BICONV, S; F to a bit in memory, Z | S off, Z from the whole byte | S = the bit | 002725B, 005217B |
| D FCONV | adds 1 to the last bit when the upper half of the cut part is not 0, then cuts | cuts | 002756B |
| LOOP with step 0 | Z and S of the index | Z and S off | ND-5000 003676B, 003703B |
| SOLO inside an open region | trap 31 | nothing | as RetroCore `Solo.cs` |
| PWCONV of -2147483648 | the word, with O and K | the word | 007253B, 007307B, 005220B |
| A number exactly halfway made whole (INTR, WCONR, HCONR, BYCONR) | away from zero | to the even one | ND-500 binder with drawings, pages 121, 137 to 141; owner decision 2027-01-01 |
| CHAIN, test for zero | lower 27 bits | whole word | 005335B; ND-5000 010413B |
| SMATCH, a match that runs past the end | I2 on its first byte | I2 = the length of the string | 004603B-004615B |
| MULAD, PSUM with a product that is too small | the sum decides Z | as before; what the ND-5000 really does is open | 002133B, 002153B; the ND-500 side is in the case file (`FloatExact_MULAD_*`), no ND-5000 check |
| ENTT | HL := LL | HL kept | 012540B-012543B; `test_rett_status.c` |
| RETT, status bits taken from the frame | 3FEFFFE0 | 3FFBFFE0 | 011770B; ND-5000 014425B; `test_rett_status.c` (bit 20) |
| Fetch trap (21) | only the first byte of the instruction is compared | every byte (what the real one does has not been read) | ND-05.009.4, 6.5.3; DESMODUR, ERBE-ENTT |
| WEXT to device 0 | K only | written | `test_wext_clock.c` (ND-5000 only) |
| TEMM from the domain table, in-trap flag and kept trap status in the table | not in the table | in the table | `test_mother_domain.c` (ND-5000 only) |

Both machines, changed in the same round:

- A byte instruction with a two-byte constant is trap 34 (Table 13 of ND-05.009.4, page 119;
  ND-5000: "Illegal constant" in ND-05.020.01 and B30 000060B-000062B). PLANC-500 G writes
  `BY := 128` as `06 CE 00 80`, which is a fault of that compiler; nd-lang has been told.
  `test/test_table13_integer.c`.
- The area of LL and HL is above LL up to and with HL (ND-05.009.4, 6.5.3; Norsk Data's test
  program DESMODUR, part TRAP-1, agrees). It was LL in and HL out. `test/test_generation.c`,
  and the three address cases of `test/test_trap_addresses.c` have the new edges.
- GETBF and PUTBF: a field of 32 bits is legal, S is the leftmost bit of the field and Z tells
  a field of zeros, C and O off (ND-5000 003431B-003436B, 003444B-003446B, 003545B-003547B).

Not in nd500x, because it has no place there: on the ND-500 the process block holds PS, HL,
THA and the trap words at a context save (`CpuND500.ProcessControl.cs`,
`CpuND500.ProcessTrapWords.cs`). nd500x has no ND-500 context save or load; its process
switches come only from nd100x's octobus lane, which is the ND-5000's.

Open in nd500x: the memory tables of the ND-500 have two-byte entries (RetroCore:
`Nd500HalfwordTables`, tested in `Nd500GenerationContractTests`). `src/cpu/nd500_mmu.c` reads
four-byte entries only, which is the ND-5000. An ND-500 with memory management on is therefore
not right in nd500x yet; nothing runs one today (NDIX and SINTRAN under nd100x are ND-5000).

The case file: 119,643 -> 119,653. Ten new: `IllegalOperand_BY_WideH`,
`IllegalOperand_BY_WideH128`, their `_OldStatus` twins and six `RegisterNumber_6_` and `RegisterNumber_7_` copies
of them. 317 changed: 306 `Convert_F/D_BYCONR/HCONR/WCONR_*` of a number exactly halfway (51
numbers, six forms each), 8 `Pwconv_MinInt32_Reg1..4` with their `_FlagsPreset` twins, and
`Solo_Default`, `Solo_Default_FlagsPreset`, `Solo_Default_NegativeTest_WrongZFlag` (the start
status had bit 4 on, which made it a SOLO inside an open region; it is 12345668 now). None
gone.

## Floating REM out of range, and a refused OTE1:= or OTE2:= (2027-01-01)

Taken from RetroCore (`CPU/RetroCore.CPU.ND500`, commit de15aea8).

REM, F and D (`src/cpu/instructions/ARITHMETIC/Rem.c`). A divisor of zero: the quotient operand
gets the largest value with the sign of the dividend, or 0 for zero by zero (ND-05.009.4 6.5.1,
DZ), the register gets 0, and the status is Z and DZ. Before, nothing was stored and Z stayed
off. The ND-500 microprogram stores too (002071B, 002072B for F, 002110B to 002112B for D,
005221B); for zero by zero it stores the largest value, and the manual is followed there. A
quotient that is too large no longer ends the instruction early: the values are stored and FO
is set from all three steps (divide, multiply, subtract).

OTE1:= and OTE2:= that the mask refuses (`src/cpu/instruction_helpers.c`,
`instructions/MOVE/Ote1Set.c`, `Ote2Set.c`): the data status bits stay as they were. 6.5.3.1:
"If the IOV trap condition is ignored the instruction will be terminated (act as a NOOP
instruction)"; 15.10, NOOP: "Data status bits: Unaffected". Before, Z and S were those of the
register that stayed and C and O were reset, which is what both microprograms do (ND-500
012507B, ND-5000 012137B). `test/test_status_replaced.c` knows the rule.

Floating COMP and COMP2 out of range, ND-500 setting only (`src/cpu/instruction_helpers.c`,
`nd500_float_compare_status`): a difference that is too large sets FO and raises the floating
overflow trap; one that is too small sets FU with the sign, leaves Z off and raises the
underflow trap. Before, neither was reported and a too large difference set O. Sources:
ND-05.009.4 10.9 and 10.10 give FO and FU as trap conditions; Norsk Data's test program
N500-VERIFY, module FLOAT-COMP, has one table of expected status for the ND-500/I (DSEG 29C4
for F, 2B5C for D) and another for the ND-500/II and the ND-5000 (29F8, 2B90): 004A1B60
against 004A1B90 gives 2080 and 0080, 7FEE8AFF against FFEE8AFF gives 4000 and 0000. The
ND-5000 setting is unchanged.

The case file: 119,653 -> 119,733. Of the cases that are not sampled wrong-answer cases:
64 new, 8 changed, none gone. Changed: `FloatExact_COMP_F/D_28`, `_29` and
`FloatExact_COMP2_F/D_28`, `_29` (the new compare status). New: 8 `OldTrapBits_38/3C/2F/40_`
twins of those, and the 56 below. The sampled `_NegativeTest_` cases (5 % of the list) are
drawn again when the list changes: 6,646 before, 6,661 now.
The 56:
32 `Rem_F/D_R1..4_DivisorZero`, `_DivisorZeroNegative`, `_ZeroByZero`, `_QuotientTooLarge`;
16 `OldTrapBits_FE58..FE5F_Rem_F/D_R1..4_DivisorZero` and `_QuotientTooLarge`, which the generator
makes from those by starting with the other trap bits on; 8 `Register_Load_ote1/ote2_80000000/00000000_NotInMask` with their
`_OldStatus` twins. The build before this change fails the REM cases (6 per form) and 6 of the
8 load cases. `test/test_corpus_coverage.c`: the two floating operand counts go from 22 to 23,
because REM now has very large and very small operands.

## Floating compare out of range on the ND-5000 setting; CES=: and CAS=: (2027-01-01)

Both are in RetroCore first: commit 19b2934a (compare) and commit a198a938 (CES=: and CAS=:).

Floating COMP and COMP2 out of range, ND-5000 setting (`src/cpu/instruction_helpers.c`,
`nd500_float_compare_status`): neither O nor a trap bit is set, and Z stays off for a
difference that is too small, so the status is S alone there and nothing for a difference
that is too large. Before, the ND-5000 setting set O for too large and Z for too small.
Sources: Norsk Data's test program N500-VERIFY, module FLOAT-COMP, table for the ND-500/II and
the ND-5000 (DSEG 29F8 for F, 2B90 for D: 0080 and 0000 where the ND-500/I table has 2080 and
4000); the ND-5000 microprogram MICRO-5800-A30, 002143B to 002153B, saves the floating status
and clears FU and FO with the mask 060000B, and no word of the routine sets O. The ND-500
setting is unchanged. `test/test_generation.c` has five rows for each setting.

CES=: (FE56) and CAS=: (FE57), ND-500 setting only (`src/cpu/instructions/MOVE/CesGet.c`,
`CasGet.c`): the operand gets bits 27 to 31 of P, the number of the segment the program runs
in, as a word, and Z and S are saved from it. The two are not in ND-05.009.4 (16.8 ends at
CAD=: FE55). Source: the ND-500 microprogram 10611; 000511B and 000512B are the same word
(P into a work register, go to 012560B), 012560B shifts with the short argument 177745B
(minus 27: to the right), 012561B stores the word and saves the status. On the ND-5000 setting
the two codes stay illegal instruction codes (`nd500_instr_in_machine` in
`src/cpu/cpu_instr.c`): its microprogram has other routines for them (STORCES 001146B,
STORCAS 001150B) which have not been read to the end. `test/test_generation.c` has four rows
for each setting; a shift by 26 makes the segment 1 row fail.

The case file: 119,733 -> 119,737. Of the cases that are not sampled wrong-answer cases: four
new, none changed, none gone: `StoreSpecial_CES_Segment0`, `StoreSpecial_CAS_Segment0` and
their `OldTrapBits_FE56_` and `OldTrapBits_FE57_` twins. The sampled `_NegativeTest_` cases
were drawn again. `test/test_corpus_coverage.c`: instructions with a case go from 247 to 249,
codes with a case from 1,054 to 1,056. Not done: `src/cpu/instructions.json` and
`docs/instructions/instructions.json` come from the `nd500-opcodes` tool of the pcc-nd500
repository and do not have the two; the assembler and disassembler there do not know them.

## The own trap enables inside a trap handler (2027-01-01)

Taken from RetroCore `88c7c060` (`CpuND500.OwnTrapEnables1` and `OwnTrapEnables2`).

`OTE1 =:`, `OTE2 =:`, `OTE1 :=`, `OTE2 :=`, `SETE` and `CLTE` inside a trap handler now read
and change the own trap enables that are kept for the return (`trap_saved_OTE1`,
`trap_saved_OTE2`), through `nd500_own_trap_enable_word` in `src/cpu/instruction_helpers.c`.
Before, they read and changed the register that trap entry had cleared: a handler read 0, and
a value it loaded was thrown away by `RETT`.

Sources. Norsk Data's test program N500-VERIFY, module ERBE-ENTT: each round loads one enable
bit with `OTE1 :=`, causes the trap, stores `OTE1 =:` in the handler (program 228C) and
compares the stored word with the bit it loaded (block word 30, loop at 236C). The ND-500
microprogram 10611: the own enables are a word of the process; `OTE1 =:` reads it with no test
of the mark "inside a trap handler" (000500B, 012461B, 012465B, 012466B), `OTE1 :=` writes it
(012506B, 012516B), `RETT` only takes the mark off (011756B, 011757B). The manual
(ND-05.009.4, 6.2) says the register "is cleared" during trap handling; what it describes,
that every trap in a handler goes to the mother, is unchanged: the register the trap test
uses still holds no own bits while the handler runs. The ND-5000 microprogram was not read
for this; both settings do the same.

`test/test_rett_status.c` has the checks (44 pass; with the read put back 5 fail). The case
file is unchanged: a fresh export from RetroCore has the same 119,737 cases, and none of the
cases that are not sampled wrong-answer cases differs.
