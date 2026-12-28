# How it works

```
your disc image -> tools/xiso.py -> DSTEAL_US.xbe -> tools/recomp.py + config/us.txt -> private/gen/*.c -+
                                                                                      runtime/ ---------+-> wreckless.exe
```

## The translator

`tools/analyze.py` starts at the program's entry point, follows calls, jumps and jump tables, and finds about 4,600 functions.
`tools/recomp.py` turns each into a C function that works on a `Ctx`, a structure holding the x86 registers. The instructions
are disassembled with Capstone.

The game sees the same 32-bit addresses as on the console. They are mapped at a fixed place in the 64-bit process, and generated
code reaches memory through the macros in `runtime/cpu.h`. Indirect calls go through a table from guest address to C function.

## The runtime

| File | Replaces |
|---|---|
| `main.cpp` | start-up, memory map, crash reports |
| `iso.cpp` | the DVD drive: reads a disc image or a folder |
| `kernel.cpp` | the Xbox kernel: threads, events, interrupt levels, memory, files |
| `gpu.cpp` | the NV2A graphics chip's front end: registers, interrupts, command buffer |
| `render.cpp` | its drawing: NV2A state becomes Direct3D 11 shaders, textures and draws |
| `audio.cpp` | the sound chip: up to 256 voices, mixed to 48 kHz stereo |
| `input.cpp` | controllers and keyboard, and the timing of 60 fps |
| `settings.cpp`, `title.cpp` | the added menus, drawn by the game's own menu code |
| `cpu.h`, `cpu.c` | x86 registers, flags and floating point |

The game's own copies of the graphics and sound libraries are translated like the rest of its code. The runtime therefore deals
with hardware registers and command buffers, not with library calls.

### Sound effects

The console runs a small effects program on its sound chip. It is not included or run here. The one effect that matters for play,
distortion on the player's engine, is written afresh in `effects()` in `audio.cpp`. Its filter settings and amount are read
from the game's memory at run time; the distortion curve is a guess.

### 60 frames per second

The game steps its logic at a fixed 60 steps a second and draws every second step. At 60 fps it draws after every step, so
physics and mission time are unchanged. A few things that the game does once per picture, such as fades and menu animations, are
held to 30 times a second in `config/us.txt`.

## config/us.txt

Changes to the game are kept here rather than in generated code. All addresses belong to the US program.

| Line | Meaning |
|---|---|
| `address name` | the C function `name` in the runtime replaces this function |
| `address @setjmp` | marks the function as `setjmp` |
| `address =expression` | replaces the constant in one instruction |
| `address {code}` | runs C code before one instruction |

The translator stops if an address with a code change is not the start of an instruction.

## Tools

| Tool | Use |
|---|---|
| `xiso.py`, `extractiso.py`, `compactiso.py` | list, extract or shrink a disc image |
| `xbe.py`, `xbe2pe.py` | read the program file; wrap it for use in a disassembler |
| `analyze.py`, `boundary.py`, `describe.py`, `show.py`, `fdis.py`, `xdis.py` | study functions and code |
| `recomp.py` | the translator |
| `passes.py`, `sheet.py`, `png.py`, `sound.py`, `prof.py`, `mergeshaders.py` | examine what test runs produce |
