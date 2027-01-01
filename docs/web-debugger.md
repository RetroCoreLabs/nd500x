# The web debugger

A debugger for ND-500 programs in a web page, built from the same source code as nd500x. Back to [the front page](../README.md).

**The web debugger does not work in the source code of today.** The instructions of its own example are shown as `???`, and Step does
not move. Use [the debugger in the terminal window](debugging.md) until it is repaired.

## Build and start it

```bash
make wasm                       # needs the Emscripten SDK
cd build_wasm/bin
python3 -m http.server 8000     # a local web server
```

Then open <http://localhost:8000> in your browser. It loads a small example, a kernel in C, by itself.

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
3. Load a .o or .out file using the "Load File" button or drag-and-drop
4. Use Step/Run controls to execute code
5. **Click registers** to edit values (PC changes update disassembly)
6. **Click breakpoint gutter** (left of address) to toggle breakpoints
7. **Click memory addresses** to navigate to new memory locations
8. View traps in real-time and clear them with the clear button
9. The disassembly is color-coded
