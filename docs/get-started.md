# The first hour with nd500x

From the download to a program of your own, first in Unix and then with the SINTRAN compilers. Back to [the front page](../README.md).

## Get the program

Take the file for your system from the [Releases page](https://github.com/RetroCoreLabs/nd500x/releases/latest).

| Platform | File | Notes |
|----------|------|-------|
| Windows x64 | `nd500x-windows-x64.zip` | Standalone `.exe`, no DLLs to install |
| Windows x86 | `nd500x-windows-x86.zip` | 32-bit build |
| Linux amd64 | `nd500x_<version>_amd64.deb` | `sudo dpkg -i nd500x_*.deb`. Needs Ubuntu 24.04 or as new |
| Linux arm64 | `nd500x_<version>_arm64.deb` | Raspberry Pi OS 64-bit (Pi 3/4/5) |
| Linux armhf | `nd500x_<version>_armhf.deb` | Raspberry Pi OS 32-bit (Pi 2/3/4/Zero 2) |
| macOS arm64 | `nd500x-macos-arm64.tar.gz` | Apple Silicon |
| macOS x86_64 | `nd500x-macos-x86_64.tar.gz` | Intel |

The binaries carry no runtime dependencies: cJSON is compiled in, and the Windows builds are statically linked. On an older Linux,
[build it from the source code](building.md).

Open a terminal window in the folder where the program is. On Windows type `nd500x`, on macOS `./nd500x`. After installing the Linux package,
`nd500x` works in any folder.

## Unix

1. Download [NDIX.IMG.bz2](https://github.com/RetroCoreLabs/nd100x/raw/main/images/NDIX.IMG.bz2) and unpack it. On Linux and macOS:
   `bunzip2 NDIX.IMG.bz2`. On Windows a program such as 7-Zip does it.
2. Start it:

   ```
   nd500x --ndix NDIX.IMG
   ```

3. At `login:` type `root`. There is no password.

### Write a program in vi

Tell Unix first what kind of terminal you have, then open a new file:

```
TERM=vt100; export TERM
vi wave.c
```

Press `i`, type the program, press Esc, and type `:wq` and Enter to save:

```c
main()
{
   int i, x, y;
   x = 0;  y = 2400;
   for (i = 0; i < 19; i++) {
      printf("%*s\n", 40 + x / 80, "*");
      x = x + y / 3;  y = y - x / 3;
   }
}
```

Compile it and run it. `cc -S` shows the ND-500 instructions the compiler makes:

```
cc wave.c -o wave
./wave
cc -S wave.c; cat wave.s
```

### Good to know

- **The folder you stand in is not searched** for programs, so type `./wave`, not `wave`.
- **F12 opens the menu of nd500x:** go to another terminal of the same machine, shut down, or leave at once.
- **What you save is written to `NDIX.IMG`.** Keep the `.bz2` file to start afresh, or
  [try things without saving](user-guide.md#ndix).

## The SINTRAN compilers

nd500x gives SINTRAN programs the `@` prompt and the files they expect. The programs are kept in another repository, and this part sets them up.
**Linking needs a newer nd500x than version 1.0.8:** [build it from the source code](building.md). With 1.0.8 you can compile, but not link.

### Set up the folders

On Linux or macOS, in an empty folder. In Windows, make the same folders and files by hand.

```bash
git clone --depth 1 --filter=blob:none --sparse https://github.com/RetroCoreLabs/NDInsight
cd NDInsight && git sparse-checkout set SINTRAN/ND500-APPS SINTRAN/XMSG/nd-files && cd ..

mkdir -p nd500/SYSTEM nd500/GUEST nd500/SCRATCH
cp NDInsight/SINTRAN/ND500-APPS/*/files/* nd500/SYSTEM/
cp NDInsight/SINTRAN/XMSG/nd-files/DDBTABLES-G06.VTM nd500/SYSTEM/
```

Each folder in `nd500` is one SINTRAN user. `SYSTEM` holds the programs, and `DDBTABLES-G06.VTM` tells them how each kind of terminal works.

Make `nd500/USERS.JSON`, the list of users:

```json
{ "users": [ { "name": "SYSTEM",  "directory_index": 0, "user_index": 0 },
             { "name": "SCRATCH", "directory_index": 0, "user_index": 1 },
             { "name": "GUEST",   "directory_index": 0, "user_index": 9 } ] }
```

Make `nd500x.ini`, the settings:

```ini
sintran-root  = nd500
user          = GUEST
terminal-type = 93
cpu-instructions-per-second = 1000000
```

Put the program `wave.c` from above in `nd500/GUEST/WAVE.C`. File names are in capital letters. Then start:

```
nd500x --monitor
```

### Try a program

Type a name at `@`. `CPU-STAT` tells which machine it believes it runs on:

```
@CPU-STAT
```

### Compile

Make the three files the compiler writes to, then start it. `NC:` is its prompt:

```
@CREATE-FILE WAVE:CAT,0
@CREATE-FILE WAVE:LIST,0
@CREATE-FILE WAVE:NRF,0
@NC-A06
NC: CHECK WAVE,WAVE,WAVE
NC: GENERATE-CODE WAVE,WAVE
NC: EXIT
```

Each step answers `ok`. A mistake in the program is explained in `WAVE:LIST`. `#include` does not work with these files, because the C header files are not among them.

### Link and run

Wait for the prompt `NDL(ADV):` before you type, and type one line at a time: the linker throws away what was typed ahead.

```
@LINKER-B01
NDL(ADV): OPEN-DOMAIN "WAVE"
NDL(ADV): LOAD WAVE
NDL(ADV): SPECIAL-LOAD USLIB3,LIBRARY
NDL(ADV): SPECIAL-LOAD NC-LIB,LIBRARY
NDL(ADV): SPECIAL-LOAD CAT-LIB,LIBRARY
NDL(ADV): CLOSE
NDL(ADV): EXIT
@WAVE
```

`LIST-FILES ,,` shows what you have made, and `EXIT` leaves nd500x.

Each program has a guide of its own in
[NDInsight](https://github.com/RetroCoreLabs/NDInsight/tree/main/SINTRAN/ND500-APPS): the C and PLANC compilers, the linker, the
editor LED, and more.

## Where to go next

- [Using nd500x](user-guide.md): all commands at the `@` prompt, telnet, the settings file.
- [Debugging](debugging.md): stop inside your program.
