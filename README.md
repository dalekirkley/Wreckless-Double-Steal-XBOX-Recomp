# Wreckless Recompiled

An unofficial native 64-bit Windows port of the original Xbox game *Wreckless: The Yakuza Missions*, made by static
recompilation: a tool translates the program on your own disc from x86 to C, and that C is built together with a new runtime
that replaces the console's operating system, graphics chip, sound chip and controllers.

**This repository contains no part of the game.** You need an image of your own original Xbox disc, both to build the port and
to play it. Please don't ask for game files, and don't post them in issues.

## What works

- The first mission has been played through by hand, and its replay viewed. Every mission has been started and driven
  automatically for about a minute.
- 60 or 30 frames per second in missions, with the game's logic running at its original speed. Menus stay at 30.
- 1x to 6x resolution, window, borderless or exclusive full screen, VSync and a CRT filter.
- Depth blur, glow and soft focus can each be switched off.
- Saved games, replays, sound and music, keyboard and XInput controllers.

### Known limits

- Only the US program (`DSTEAL_US.xbe`) is supported. It has been built from one disc; other pressings may be refused.
- Not yet tested: a full play of the later missions, two players, a real controller, several monitors.
- Developed on one computer, so other graphics cards may show problems.
- The distortion on the player's engine sound is an approximation. Sound is stereo only.
- The picture is 4:3, as in the original.

## Quick start

You need 64-bit Windows 10 or 11, a DirectX 11 graphics card, and:

- Visual Studio 2022 or its Build Tools, with *Desktop development with C++* (including *C++ CMake tools for Windows*)
- Python 3.12 (the version used so far), on the `PATH`
- a disc image of your own copy

```bat
python -m pip install -r requirements.txt
.\setup.cmd "D:\path\to\Wreckless.iso"
.\play.cmd "D:\path\to\Wreckless.iso"
```

If the image is called `Wreckless.iso` and sits next to this folder, the path can be left out. More detail, including how to run
without an image: [docs/BUILDING.md](docs/BUILDING.md).

## Controls

A controller works as on the console. On the keyboard:

| Key | Button | Key | Button |
|---|---|---|---|
| W / S | right / left trigger | Enter | Start |
| A / D | steer (left stick) | Backspace | Back |
| Arrow keys | D-pad | Q / E | shoulder buttons (White / Black) |
| Space | A | X | X |
| Esc | B | C | Y |

F11 switches between a window and full screen.

## Display settings

In a mission: pause, then **Display**. In the menus: the **Back** button. Choices are kept in `settings.ini`; delete it to return
to the defaults (borderless, 30 fps, VSync off, 1x, CRT filter and all effects on). **Quit to desktop** is on the title screen.

## Documentation

- [Building, playing and troubleshooting](docs/BUILDING.md)
- [How it works](docs/HOW-IT-WORKS.md)
- [Testing and debugging](docs/TESTING.md)

## Contributing

Bug reports are welcome: say which mission and settings, and attach `wreckless.log`. Before sending a change, check that it adds
nothing taken from the disc: no game files, translated code, memory dumps, or screenshots and recordings in the repository.

## Legal

This is a fan project, not connected with or endorsed by the game's developers or publishers, or by Microsoft. *Wreckless* and
*Xbox* are trademarks of their owners.

Everything made from the disc is written to `private/` and `build/`, which git ignores. That includes the finished
`wreckless.exe`, because it contains the translated game code: **don't share builds or upload them as releases.**

## Licence

The code written for this port is under the [MIT licence](LICENSE), and its copyright notice refers to that code only.

*Wreckless* belongs to its copyright holders. This project claims no rights in the game, and the licence does not cover it or
anything produced from the disc, such as the translated code and the finished `wreckless.exe`.
