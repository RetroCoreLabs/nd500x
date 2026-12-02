# Running one program as a library call, and the MON handler with a context

Asked by the sintranx session (sintranx `src/docs/emulator-run-program-request.md`, 2026-12-01).
The same change is made in nd100x (its `docs/RUN-PROGRAM-LIBRARY.md`).

## What changes

1. **The CPU takes a MON handler with a context.** `Nd500Cpu` gets `mon_handler` and
   `mon_context`, set with

       typedef struct Nd500MonCall {
           uint32_t        mon_number;       /* the CALLG offset in segment 31 */
           uint32_t        instruction_addr; /* P of the CALLG */
           uint32_t        arg_count;
           const uint32_t* arg_addresses;    /* the arguments' effective addresses */
       } Nd500MonCall;
       typedef int (*Nd500MonHandler)(void* context, Nd500Cpu* cpu,
                                      const Nd500MonCall* call, uint32_t* out_resolved);
       void nd500_cpu_set_mon_handler(Nd500Cpu* cpu, Nd500MonHandler h, void* context);

   The handler returns an `IndirectCallResult` (HANDLED, WAIT, ERROR, BREAK), as the seam
   did. It runs on the thread that steps the CPU, inside the step, so it may block: nothing
   else steps or changes this CPU while it has not returned (the nd500x shell holds the CPU
   lock across the step; a DAP read waits for it). With no handler set, a SINTRAN MON call
   stops the machine by name, as the `ND500X_WITH_NDMON=OFF` stub did. MON 600 (the NDIX
   front-end call) and the attached-host lane are not changed.

2. **`nd500_cpu` no longer compiles any ndmonlib code.** The other things the CPU and machine
   asked of the seam (file table init and reset, the debugger's trace console, CALL argument
   logging, MON names for the disassembly) are a table of functions given once per process:
   `nd500_mon_set_services(const Nd500MonServices*)`. NULL entries do what the stub did.
   (The file table init and reset are no longer asked for: the host sets the SINTRAN tables up once.)
   The link-time choice between `nd500_mon_sintran.c` and `nd500_mon_sintran_stub.c` is gone;
   the stub's behaviour is the CPU's own "no handler" path.

3. **The glue is a library of its own: `nd500_mon`** (`src/mon/`). It is the old
   `nd500_mon_sintran.c`, moved: the memory callbacks, the `MonContext` from the CPU, the
   dispatch, the wait, halt and break handling. Its handler is

       int nd500_mon_glue_call(void* context /* Nd500MonGlue* or NULL */, Nd500Cpu* cpu,
                               const Nd500MonCall* call, uint32_t* out_resolved);

   `Nd500MonGlue` holds the `MonSession*` the call is made for (NULL: the console session)
   and, when `collect_stop` is set, takes the stop text instead of printing it.
   `nd500_mon_install(cpu, glue)` sets the services and the handler in one call.

4. **The run call: library `nd500_run`** (`src/mon/nd500_run.c`): stage a :DOM, place it,
   run it to its end on the `ConsoleIO` and `MonSession` given, give back how it ended,
   release its memory. No `printf` and no standard input inside; every line the shell
   printed around a run is printed by the shell from the result, so the shell output is the
   same bytes. A stop flag the caller may set from another thread ends the run.

5. **One ndmonlib.** When the parent build already has a `mon` target (sintranx, or nd100x),
   nd500x uses it and does not add `external/ndmonlib` again.

## Not changed

The CPU's `nd500_mon_sintran_call` and the seam header keep their names, so `nd500_indirect.c`,
`Call.c`, `io.c` and `debug_api.c` are untouched apart from what the header says.
Several programs at once in one process: see "Several programs in one process" below.

## The machine and CPU as one call (added 2026-12-01, evening)

`nd500_run_machine_start(machine, cpu, glue, mem_size)` in `nd500_run` sets up the
`Nd500Machine` and `Nd500Cpu` the caller owns exactly as `nd500x --shell` does: the
monitor-call services, `nd500_machine_init` (0 = `ND500_RUN_MACHINE_MEMORY`, 16 MB),
`nd500_cpu_init`, `nd500_mon_install` for `glue`, `nd500_cpu_reset`.
`nd500_run_machine_stop` frees both. The shell uses it. The ndmonlib call `mon_init()` stays with
the caller, since it resets the SINTRAN state of the whole process; segment 31 is set per
program by the :DOM loader when `nd500_run_place` places a domain.

## Every ndmonlib call on the host's own thread (added 2026-12-01, night)

A host such as sintranx keeps the SINTRAN state on one thread (its kernel thread) and runs each
terminal's CPU on that terminal's thread. Two kinds of ndmonlib call happen during a run:

- **the CPU's monitor calls** go to `mon_handler`; the host's handler hands each one to its
  own thread and calls `nd500_mon_glue_call` there (this was already possible);
- **the library's own calls.** Read from `nd500_run.c` on 2026-12-01: stage and place make
  none (the :DOM loader in `src/ndlib` calls no ndmonlib function). Execute makes them before
  the first instruction (`mon_session_serve`, `mon_program_load`, `mon_set_command_buffer`,
  `mon_config_set_domain`, `mon_file_table_set_console`, `mon_config_get_auto_scratch_64`,
  `mon_file_table_get`, `mon_open_scratch_file`), every 16K instructions
  (`mon_console_poll_user_break`), and at an input wait (`mon_console_wait_begin`,
  `mon_file_table_get_console`, `mon_tin_pop_raw`, `mon_tin_count`, `mon_is_escape_break`,
  `mon_set_command_buffer`). Release makes
  one (`mon_config_set_domain(NULL)`).

**The choice: one hook in the request,** `mon_enter`:

    int (*mon_enter)(void* mon_host, int (*fn)(void* arg), void* arg);
    void* mon_host;

The library's own calls are grouped in steps (begin, poll for ESCAPE, note the input wait,
take what came of a device-0 line, release), and each step runs as `mon_enter(mon_host, step, &args)`. The host runs `step(args)`
on its own thread and returns what it returned. NULL calls the step directly, so the shell and
every host that does not set it run the same code as before, in the same order. Each step
serves the run's session for its own calls and puts the one before back, so no session stays
served between steps (before, the run's session stayed served for the whole run).

Why this and not splitting the steps into calls the host makes itself: the poll and the input
wait happen inside the run loop, so a split would need the loop to stop and return to the host
there and be started again; the host would then have to copy the loop's logic, and the shell
and sintranx would run different code. With the hook the loop stays one piece and the only
thing a host adds is "run this on my thread". No step waits for input (next section).

**The input wait is on the program's thread (2026-12-02, sintranx S6).** The calls that wait
for input are 1B, 21B, 50B (a name from the terminal), 310B, 503B and 511B. ndmonlib does not
commit them (`wait_requested`), and the run loop does the rest:

1. `mon_enter`: `mon_console_wait_begin` notes the console's wait (`MonInputWait`).
2. On the CPU's thread, with nothing held: `mon_console_wait_block` calls the console's
   `wait_for_input` (or `wait_for_new_input`). Other sessions' calls go through meanwhile.
3. `stop_flag` set: the run ends, ABORTED. The wait gave 0: INPUT_ENDED.
4. The CALLG is made again and takes the byte, through `mon_handler` as every call. For device 0
   a `mon_enter` step takes what has come of the line and echoes it, and 1 to 3 repeat until its
   RETURN.

The call's own state is never read or changed on the CPU's thread. With `mon_enter` set, begin
sets `MonSession.reads_wait_outside`: 503B and 511B then wait for a whole line the same way, in
place of reading the console byte by byte inside the call. Without it (the shell) nothing
changed for them.

What the host must do: the console's wait functions may be called on the program's thread while
its other functions are called on the MON thread; and to end a run, set `stop_flag` and make the
console's wait return (an abort that only sets a flag does not wake it). There is no new field
in the request. The arguments of a monitor call are logged (DEBUG) by `nd500_mon_glue_call`, not
by the CALL instruction, so that they are logged on the MON thread.

**A call's own wait (ndmonlib `mon_wait.h`, 2026-12-02).** A call may wait for something other
than typed input (a window's event, a message). Its handler calls `mon_request_wait` with a
`MonCallWait` and returns; the glue notes it (`Nd500MonGlue.wait`) and puts P back to the call, and `nd500_run_execute` calls
`wait` on the program's thread, with nothing held, then makes the call again. The second
entry sees `wait_retry` 1, `wait_result` (woken or the time limit passed) and `wait_left_ms`; it
may ask to wait again with that. The mark is for that call at that address only. The console's wait
is not touched, and typed bytes do not end a call's own wait.

What the host must do so that no wake is lost: keep a counter that every event and every stop
changes, under a lock; read it in the same look, under that lock, that finds no event, and give
it as `ticket`; `wait` returns at once when the counter is not the ticket. To stop a run, set
`stop_flag` FIRST and change the counter after it (the other way round the program may see the
change, find no flag and no event, and wait again for a change that has already been made).
Give `mon_glue` with `mon_handler`; without it, or outside the run library, a call that asks for
its own wait stops the program by name. A `wait` that answers `MON_WAIT_ABORTED` ends the run
ABORTED too.

**How a run ended, with a host handler.** `mon_glue` names the `Nd500MonGlue` the host's
handler uses. The end of the run reads `program_ended` and `stop_text` from it, as it reads its
own glue without a handler. With a handler and no `mon_glue` the library cannot tell whether a
MON halt was the program's own end: it says so, `ND500_RUN_MON_STOP` with a text naming
`mon_glue`. (Before, any halt was taken as the program's own end.)

**MonProgram.** Begin calls `mon_program_load(MON_CPU_ND500, name, 0)` for the run's session,
as nd100x's loader does for a :PROG: `name` is `program_name`, or the domain's name; the start
word is not set for ND-500 (ndmonlib `mon_session.h`); the domain follows from
`mon_config_set_domain`, which `mon_program_load` keeps.

**The test** `test/test_run_mon_thread.c` (ctest `run_mon_thread`) runs a small domain with the
handler and `mon_enter` on a second thread. Every ndmonlib function the nd500x libraries call
is wrapped with the linker's `--wrap`, and no call may come from the CPU thread; the ctest
`run_mon_thread_list` checks with `nm` that the wrap list still names every such function.
## A program that faults without end

The run call switches on the CPU's fault loop measure (`Nd500FaultLoop`, `src/cpu/cpu_protos.h`):
1,000 fatal traps in a row without progress end the program as `ND500_RUN_FAULTS`, and
`Nd500RunResult.text` names the last 8. `Nd500RunRequest.fault_limit` gives another number, or -1
for never; the shell has `--fault-limit <n>` and the INI key `fault-limit` (0 for never). It is off
for a CPU with a trap sink, for NDIX and for `--dom --run`. With a debugger attached the run stops
as at a breakpoint. The older guard of 501 identical traps is still there and ends a program that
repeats one fault first; its record now starts empty for each program.

## The dump of an ended program

A program ended by a trap it does not handle (`ND500_RUN_FAULT`), by faults without end, by a monitor
call stopped by name, at `max_steps`, or by a host that sets `*stop_flag` to `ND500_RUN_STOP_DUMP`
leaves a dump: `NAME-001:DUMP` in the user's SINTRAN folder. The file, its form and what is kept are in
ndmonlib `docs/dump-files.md`. No other ending makes one. `Nd500RunResult.dump` says how it went: `name`
(a dump was written), or `why` (one should have been and was not, for example because the session's user
is not in `USERS.JSON`), or both empty. Whatever happens to the dump, `end` and `text` are the same.

It is made inside `nd500_run_execute`, after the loop and before the MMU tables are given back:
`src/mon/nd500_dump.c` reads the CPU by peek on the thread that ran it, with the CPU lock held;
the session's part and the writing are steps made through `mon_enter`: one to begin, one for each
256 KB, one to end. The memory is copied into the file's bytes on the program's thread between them. So
a host that keeps the SINTRAN state on one thread answers its other sessions between two pieces
(ctest `run_dump`).

`MAP`, version 2: 8 bytes an entry, high byte first: a letter, the domain, 2 bytes, 4 bytes. The first entry is `F`:
in its value bit 0 the MMU is on for program, bit 1 for data, bit 2 the machine's own switch, bit 3 the guest's own
tables are used (version 1 had no `F`). `P` and `D`:
a program or data capability that is not 0 (segment, value). `S`: the physical segment table entry the one
before names (number; index mode in the top two bits, then the physical page). Spaces in `MEM`: `P` and
`D` of the running domain, `p` and `d` of the alternative domain when it is another one, `T` the index pages
of the segments `MAP` names (by physical page number, one or two levels); pages of 2,048 bytes. The index
pages of the alternative domain are not taken, as `MAP` holds the running domain only. `LAST` holds at most 256 addresses.

Reading one back: `nd500_dump_load` (`src/mon/nd500_dump_load.h`) puts the pages, tables and registers of a dump
into a fresh machine; nothing may run on it. It refuses by name: another kind of program, a file that is cut off or
damaged, a `MAP` of version 1 (it does not say whether the MMU was on), and a machine on the guest's own tables.
PC is the instruction that failed (`P`). `nd500_dump_has_page` says whether a physical page is in the dump.
`nd500x --dump FILE [--dap PORT]` serves one to a debugger (`docs/DAP_INTEGRATION.md`; ctest `dap_dump`, `dump_dap`).

## Several programs in one process

One machine and CPU per program, each run on its own thread, every ndmonlib call on the host's one kernel
thread. The SINTRAN file tables belong to the process: machine start and end and `nd500_mon_install`
leave them alone, the host calls `nd500_mon_files_init` once. A staged domain is an object of the
caller (`ndlib_staged_new`, `Nd500RunRequest.staged`; `nd500_run_program` makes its own when it is NULL).
Demand-grown segments (422B, 412B) belong to the machine. When the console of a session is gone, the host stops
the run (`stop_flag`, then its wait counter) and calls ndmonlib's `mon_session_end`; a late call is refused by name.
104B waits on the program's thread and looks at `stop_flag` every 20 ms.
The trap store belongs to the CPU. The run call and the monitor call glue bind it to their thread; a host's
own code that reads or writes a program's memory or registers outside them binds it first: `Nd500TrapState *before =
nd500_trap_bind(&cpu->trap); ...; nd500_trap_bind(before);`. A debug build stops when this is forgotten.
`nd500_cpu_lock` and `nd500_cpu_set_external_driver` are one per machine. Translation caches belong to a memory
(`Nd500MemoryShare`); CPUs that share one memory are made with `nd500_machine_init_shared`.

**A debugger on one of several.** `nd500_dap_start(NULL, port)` starts the server, `nd500_dap_add_machine(m, number,
name)` makes a program known, `nd500_dap_remove_machine(m, exit_code)` takes it away before its machine is freed (call it
with no CPU lock held). The client names the number in its attach (`programContext`); breakpoints, hooks and steps are
for that machine only, the others run on, and an attach to another one takes them back from the machine before.
`nd500_dbg_pause` stops a machine driven by a run loop of its own: the loop calls `debugger_stop` as at a breakpoint,
and the program goes on afterwards. `nd500_run_park(m, stop_flag)` can be that `debugger_stop`: it waits until the
debugger lets the program go on (1) or the stop flag is set (0). Test: `run_many` cases `dap_attach` and `dap_pause`.
