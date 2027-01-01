# Using nd500x

The Unix, the SINTRAN prompt, telnet and the settings file. Back to [the front page](../README.md).

The commands below start nd500x from a build of the source code. With a download, type `nd500x` in place of `./build/bin/nd500x`.

## NDIX

NDIX is the Unix of Norsk Data, on an ND-5000. Everything it needs is on its disk image:

```bash
nd500x --ndix NDIX.IMG               # in this window
nd500x --ndix NDIX.IMG --telnet      # its terminals over telnet, port 5000
```

Log in as `root`, with no password. [The first hour](get-started.md#unix) shows where to get the disk and what to do first.

- **F12 opens the menu:** 1 goes to another terminal of the machine, 2 shuts NDIX down in the right order, 3 stops at once without saving what is still in
  memory, and 0 goes back.
- **What is written is saved** in the disk image. Set the environment variable `ND500X_DISK_RW=cow` for a session that saves nothing, or `=0` for a disk
  that cannot be written.
- **Take a file out** without starting it: `nd500x --ndix NDIX.IMG --extract /lib/crt0.o crt0.o`.
- **The network:** [NDIX networking](NDIX-NETWORKING.md). [docker/README.md](../docker/README.md) shows how to
  run it in a container.

## The SINTRAN prompt

`--monitor` starts a SINTRAN-flavoured command shell: an `@` prompt you log in to,
run DOM (`:DOM`) programs from by name, and log out of. The command surface is
sourced from the ND-60.128.5 SINTRAN III Reference Manual; see
[`docs/SINTRAN-SHELL-SPEC.md`](SINTRAN-SHELL-SPEC.md).

```bash
# Local terminal, pointing at a directory that holds your programs
./build/bin/nd500x --monitor --sintran-root ./sintran
```

### Where programs live

The shell resolves a program name under the SINTRAN root
(`--sintran-root`, default: the directory you launch from):

```
<root>/<USER>/<NAME>.DOM     (searched first, after you log in)
<root>/SYSTEM/<NAME>.DOM      (searched next)
```

So put your `.DOM` files in `<root>/SYSTEM/` or `<root>/<USER>/` and run them by
name. The example below uses a SINTRAN user area with the vendor programs
staged in `SYSTEM/` - the ND linker, compiler and their support files.
[The first hour](get-started.md#the-sintran-compilers) shows how to make one.

The user folders in this repository are empty, so point `--sintran-root` at a folder that has files in it. Otherwise nothing is found:
not `RECOVER-DOMAIN`/`@<name>` against `<root>/SYSTEM/`, and not source files under `<root>/GUEST/`.

```
$ ./build/bin/nd500x --monitor --sintran-root ~/ND500USERS
SINTRAN III (nd500x) - user SYSTEM. Type HELP for commands.
@ login GUEST
User GUEST logged in.
@ list-files
@ recover-domain BPROG        # or just: BPROG
-- program exited (15374 instructions) --
@ logout
```

### Commands

Abbreviate to any unique prefix, e.g. `LI-FI` for `LIST-FILES`, and
type `HELP` for the list:

| Command | Purpose |
|---------|---------|
| `LOGIN <user>` | Log in (simplified; switches the current user) |
| `LOGOUT` | Log out (date line, `--EXIT--`); a telnet line then answers ESCAPE with the log-in, when `USERS.JSON` names users |
| `WHO-IS-ON`, `ENTER` | The users logged in; `ENTER` at `@` does nothing |
| `CHANGE-PASSWORD`, `CLEAR-PASSWORD` | The passwords of `USERS.JSON` (ndmonlib `docs/users-json.md`) |
| `RECOVER-DOMAIN <name>` / `<name>` | Load and run a DOM by name |
| `LIST-FILES [<name>],[<output file>]` | SINTRAN III's file list; asks for what is not given |
| `CREATE-FILE <name>,<pages>`, `DELETE-FILE`, `RENAME-FILE`, `COPY-FILE`, `LIST-USERS`, `CREATE-USER`, `CC` | As SINTRAN III, texts and questions ([`docs/SINTRAN-SHELL-SPEC.md`](SINTRAN-SHELL-SPEC.md)) |
| `SET-TERMINAL-TYPE [<term>],<type>` | Set the terminal type (a number) |
| `SHELL-TERMINAL-TYPES` | nd500x's own command: the types defined in the system's `.VTM` file |
| `GET-TERMINAL-TYPE` | Show the current terminal type |
| `SHELL-DUMPS` / `SHELL-DUMP <name>` | nd500x's own commands: list the dumps of the user's ended programs, print the report of one (ndmonlib `docs/dump-files.md`) |
| `SHELL-PARITY ADD\|STRIP\|CHECK <name:type>...` | nd500x's own command, not SINTRAN's: add or strip SINTRAN's even parity in bit 7 of text files, or check a file (ndmonlib `docs/parity.md`) |
| `SHELL-PARITY COPY-IN <pc-file> <(user)name:type>` / `COPY-OUT <(user)name:type> <pc-file>` | Copy a PC file into a SINTRAN user folder with parity added, or back out with it stripped. The PC program `ndparity` (built in ndmonlib) does the same |
| `HELP [<command>],[<output file>]` | SINTRAN III's command list, then nd500x's own commands |
| `EXIT` | Leave the emulator |

The terminal type is stored in the emulator's per-terminal state (the same value
`SET-TERMINAL-TYPE`/`GET-TERMINAL-TYPE` monitor calls use), so a running program
that queries it sees what you set. `SHELL-TERMINAL-TYPES` reads the names from the system's `.VTM`
file, never hardcoded.

## Telnet

Connect a TDV or VT terminal over TCP:

```bash
./build/bin/nd500x --telnet 4600 --sintran-root ./sintran
# then from anywhere:
telnet <host> 4600
```

## The settings file

Instead of flags, put settings in `nd500x.ini` (auto-loaded from
the current directory, or pass `--config <path>`). Command-line flags override it:

```ini
# nd500x.ini
sintran-root  = ./sintran
user          = GUEST
terminal-type = 6
telnet-port   = 4600
```

`cpu-instructions-per-second` sets how many ND-500 instructions count as one second
of CPU time (114B, TIME-USED). There is no default: the
ND-500's microcode clock was about 40 MHz, but how many instructions a second it did is not known.
Without the setting, a program that asks for its time used is stopped, with a message that says so. Any round number will do, for example 1000000.

`sintran-root` expands a leading `~`, so the line below works on any machine without naming one. It does not expand `$VAR`, so an environment variable
cannot be used inside the file itself:

```ini
sintran-root  = ~/ND500USERS
user          = GUEST
terminal-type = 53
```

Other settings: `monitor`, `fault-limit`, `cpu` (`nd500` or `nd5000`) and `trap-trace`, each the same as
[the start option](reference.md#start-options) of that name.

To use one fixed set-up every time, name the file:

```bash
nd500x --monitor --config my-nd500x.ini          # in this window
nd500x --telnet 4600 --config my-nd500x.ini      # for a terminal on port 4600
```

## Commands from a file

`--script <file>` feeds shell commands from a file (one per
line, a leading `@` is allowed) before returning to interactive input - useful for
reproducible sessions.
