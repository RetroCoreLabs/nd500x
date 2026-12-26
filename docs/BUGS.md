# nd500x defects

Open defects of nd500x, each with what was measured and what is not known. An entry stays here until the real
cause is found and fixed.

## N1 - A protect-trap message leaves the physical address, WR, ASTS, BADAP and words 31B, 33B, 35B as they were (open, 2026-12-26)

ND-500 lane, 2026-12-26, on lane 2 (nd100x with nd500x's CPU in the same program). Code read at nd500x 33c9cea.

- For a trap that is not a page fault, `answer_trap_stop_locked` (src/ndbus/ndbus_servicer.c) writes STOPR, the two
  saved P's (message words 12B-15B), TRAPN (16B), the logical address (17B-20B), the MMS status (21B-22B) and the
  physical segment (25B). It never writes the physical address (23B-24B), the WR, ASTS and BADAP slots, or any later
  word, so they keep whatever an earlier use of the same message buffer left there.
- Measured, boot 273 (new-planc lane 2, PLANC-500 program MCALL500, PROTECT VIOLATION at P 1000000042B): a debugger
  stop in SINTRAN's TRAPDECODER (135523B, level 12, D 44B, the message at bank 50B, word 1430B) read the message from
  word 15B as 0x0022 0x0024 0 0 0x8000 0x0048 0x000D 0x8000 0 0 0 0 0x0240 0 0x0002 0 0x8825, then 0. So words
  23B-24B hold 0x000D8000, which SINTRAN prints as "Physical address....3300000B", and words 31B, 33B and 35B hold
  0x0240, 0x0002 and 0x8825.
- Boot 249 (the same row; a page fault, trap 46B, at the same message buffer) had 0x0240, 0x0002 and 0x8825 in the
  same words, so those values come from earlier traffic in the buffer, not from this trap.
- Boot 210: the 64 words SINTRAN gives back to the program's 60B 12B call after the trap are the message from word
  12B on, word for word (P 0x08000022 twice, 0x0024, 0, 0x80000048, 0x000D8000, ...). SINTRAN copies the message as
  it finds it, so the stale words reach the program and the screen.
- Not known: what a real ND-500 writes in these words for a protect trap (the physical address, WR, ASTS, BADAP and
  words 31B-35B). It needs the ND-500 manual's trap-message description or the microcode that writes the message.
  Until then the values SINTRAN prints for these fields on lane 2 are not a measurement of the machine.
- The records, in WSL ~/mlow-keep (MON lane low): the debugger readings as the debugger gave them in b210-dbg.txt,
  b249-dbg.txt and b273-dbg.txt; the screens in b210-transcript.txt, b249-transcript.txt and b273-transcript.txt.
