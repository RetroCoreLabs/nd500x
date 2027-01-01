# The web debugger

A debugger for ND-500 programs in a web page, built from the same source code as nd500x. Back to [the front page](../README.md).

It shows the C source, the assembly source or the instructions of a program, with the registers beside them:

![The web debugger: the C source of the example kernel with the current line marked in yellow, and the registers of the processor on the right.](images/readme/web-debugger.png)

## Build and start it

```bash
make wasm                       # needs the Emscripten SDK
cd build_wasm/bin
python3 -m http.server 8000     # a local web server
```

Then open <http://localhost:8000> in your browser. It loads a small example, a kernel in C, by itself.

Try this:

1. Click the **Console** button, type `bp 269` and press Enter. That is a breakpoint at the kernel's scheduler.
2. Close the console and click **Run**. The program stops at the breakpoint after a moment.
3. Open the **C** tab and click **Step** some times. The yellow line is where the program stands.
4. Click **Reset** to load the program again. The breakpoint stays.

`make wasm-serve` does all of this in one step, and builds the example again first. That needs an ND-500 C compiler for the PC, which is not public.

## What it has

- **File Upload**: Load .o/.out files via file picker or drag-and-drop
- **Three-Panel Layout**: Disassembly (left), registers/TRAP/memory (right)
- **JSON-Based Disassembly**: Structured output with address, bytes, mnemonic, operands
- **Interactive Registers**: Click any register to edit value (hex or decimal input)
- **PC-Synchronized Disassembly**: Changing PC automatically updates disassembly view
- **TRAP Information Panel**: Real-time trap display with clear traps button
- **Clickable Memory Addresses**: Click addresses to navigate memory view
- **Enhanced Breakpoints**: Click gutter to toggle, visual dots without content shifting
- **Color-Coded Disassembly**: ANSI-inspired colors (blue mnemonics, magenta branches)
- **Step/Run Controls**: Single-step execution or continuous running
- **Memory Viewer**: Hex dump with ASCII representation
- **Real-time Updates**: Live register, trap, and disassembly updates during execution

## Browsers

- Modern browsers with WebAssembly support (Chrome 57+, Firefox 52+, Safari 11+)
- No external dependencies - pure vanilla JavaScript
- Responsive design works on desktop and mobile

## How to use it

1. Build it and start the web server as above
2. Open http://localhost:8000 in your browser
3. Load a .o or .out file with the **Load** button or by dropping it on the page, or a ZIP file with the program, its sources and its map with **Source Files**
4. Use Step/Run controls to execute code
5. **Click registers** to edit values (PC changes update disassembly)
6. **Click breakpoint gutter** (left of address) to toggle breakpoints
7. **Click memory addresses** to navigate to new memory locations
8. View traps in real-time and clear them with the clear button
9. The disassembly is color-coded
