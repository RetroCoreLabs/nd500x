# Building nd500x

From the source code to a working program on Linux, Windows and macOS, and as WebAssembly. Back to [the front page](../README.md).

## Quick start

```bash
# Clone the repository, with the libraries it uses
git clone --recursive https://github.com/RetroCoreLabs/nd500x.git
cd nd500x

# Build and run (using Makefile wrapper)
make
make run

# Or build with CMake directly
mkdir -p build && cd build
cmake ..
make
./bin/nd500x --debug
```

## What you need

**Native build:**

- CMake 3.16+
- C11-compatible compiler (GCC or Clang; on Windows use MinGW - MSVC is untested)
- pthread (supplied by winpthreads under MinGW, by libSystem on macOS)
- libcjson - the code needs it, but CMake downloads and compiles a private copy when the system has none, so nothing
  needs installing.
- libreadline - optional, adds tab completion and history to the `--debug` REPL

**WebAssembly build:**

- Emscripten SDK
- CMake 3.16+

## Native build

Using the Makefile wrapper (Linux and macOS):
```bash
make            # Build the project
make release    # Optimised build into build_release/ - what releases ship
make run        # Build and run with --debug flag
make clean      # Clean build artifacts
```

On **Windows**, use the batch wrapper instead - it puts w64devkit on PATH for
the build only and forces the Ninja generator (left alone, CMake picks the
Visual Studio generator, which needs MSVC and cannot drive MinGW):
```bat
build.bat            :: release build -> build_release\bin\nd500x.exe
build.bat debug      :: debug build   -> build\bin\nd500x.exe
build.bat clean      :: remove both build directories
```
Set the environment variable `W64DEVKIT` to the folder where w64devkit is.

Using CMake directly:
```bash
mkdir -p build
cd build
cmake ..
make
```

The native build will:

1. Compile all libraries and the main executable. The instruction table made from `instructions.json` is part of the source code
2. Output the binary to `build/bin/nd500x`

**Note:** In-source builds are not allowed. Always use a separate build directory.

## WebAssembly build

Using the Makefile wrapper:
```bash
make wasm           # Build WASM target
make wasm-clean     # Clean WASM build
```

Using CMake directly:
```bash
mkdir -p build_wasm
cd build_wasm
emcmake cmake -DBUILD_WASM=ON ..
make
```

The WASM build automatically:

- Fetches cJSON via CMake FetchContent
- Exports JavaScript-callable functions for debugging
- Configures Emscripten with proper memory and export settings
- Copies web interface files to build output

## CMake options

| Option | Default | Description |
|--------|---------|-------------|
| `BUILD_WASM` | OFF | Build WebAssembly target with Emscripten |
| `DEBUGGER_ENABLED` | ON | Enable debugger support (forced OFF for WASM) |
| `SKIP_LIBDAP` | OFF | Build without the DAP server even if `external/libdap` is present |

**Example:**
```bash
cmake -DBUILD_WASM=ON ..
cmake -DDEBUGGER_ENABLED=OFF ..
cmake -DSKIP_LIBDAP=ON ..        # same as: make without-dap
```

## Dependencies

### For the native build

| Dependency | Required | Purpose | Installation |
|------------|----------|---------|--------------|
| **libcjson** | Yes | JSON files and the debug server | Fetched by CMake when missing. Or `apt install libcjson-dev` (Debian/Ubuntu), check with `pkg-config --modversion cjson` |
| **pthread** | Yes (Unix) | Background execution thread | Built into libc on Linux/Unix |
| **external/ndmonlib** | Yes | The monitor calls of SINTRAN III | Git submodule: `git submodule update --init --recursive` |
| **external/libdap** | Optional | Debug Adapter Protocol server | Git submodule, the same command (also needs libcjson) |
| **external/libsymbols** | Optional | Symbol table support | Clone into `external/libsymbols/` |

If libreadline is not found, the debugger will work without tab completion and command history.

### For the WebAssembly build

| Dependency | Required | Purpose | Installation |
|------------|----------|---------|--------------|
| **Emscripten SDK** | Yes | WASM compilation | [Get Emscripten](https://emscripten.org/docs/getting_started/downloads.html) |
| **cJSON** | Yes | JSON support | Auto-fetched via CMake FetchContent |

## Platforms

| Platform | Status | Notes |
|----------|--------|-------|
| **Linux** | Full support | Tested on Ubuntu 20.04+ |
| **Windows** | Full support | MinGW (w64devkit or MSYS2) - see `build.bat`. MSVC is not tested. |
| **WebAssembly** | It builds | Emscripten-based, [web debugger](web-debugger.md) |
| **macOS** | Full support | Built for Apple Silicon and Intel with each release |

Windows notes: `~` in a path expands to your **Documents** folder (resolved
through the shell API, so folder redirection into OneDrive is handled), and the
console is switched to virtual-terminal input mode so function keys - including
**F12** for the NDIX menu - reach the emulator.
