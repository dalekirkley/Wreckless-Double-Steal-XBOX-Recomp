# Building and playing

## First build

`setup.cmd [image]` does three things. To run them yourself:

```bat
python tools\xiso.py "D:\path\to\Wreckless.iso" private\xbe --only DSTEAL_US
python tools\recomp.py private/xbe/DSTEAL_US.xbe private/gen --overrides config/us.txt
.\build.cmd wreckless
```

The translator reports 4,572 functions and 161 untranslated instructions. Those are expected; the game has not been seen to
reach them, and it would stop with a message if it did. The whole process takes about a minute on a fast computer.

The result is `build\wreckless.exe`. The image can be a full disc image or one holding only the game partition.

## Later builds

- After changing `runtime/`: `build.cmd wreckless`
- After changing `config/us.txt` or `tools/recomp.py`: run the translation again and then build. `regen.sh` does both from Git
  Bash. Only translated files that changed are rebuilt.

## Playing

`play.cmd [30|60] [image]` runs the game in `private\run`, where its saves, settings and logs are kept. A number sets the frame
rate for that run only.

The program can also be started directly:

- `wreckless.exe <image or folder>` uses the current folder for saves and settings.
- `wreckless.exe` alone looks next to itself for a `game` folder, then for `wreckless.iso`.

## Running without an image

`tools/extractiso.py` copies the game's files to an ordinary folder and compares each one with the disc:

```bat
python tools\extractiso.py "D:\path\to\Wreckless.iso" "D:\Wreckless\game"
copy build\wreckless.exe D:\Wreckless
```

Another computer also needs the Microsoft Visual C++ 2015-2022 x64 runtime. `tools/compactiso.py` instead makes a smaller image,
without padding and the video partition. All of these results contain the game's data and code: they are for your own use.

## Files the game writes

| File | Contents |
|---|---|
| `save/` | saved games, laid out like the console's hard disk |
| `settings.ini` | display settings |
| `shaders.bin` | compiled shaders. Safe to delete, but there will be short pauses while it fills again |
| `wreckless.log` | log of the last run |

## Troubleshooting

| Message or problem | Cause |
|---|---|
| `not an original Xbox disc image or game folder` | the image is of another kind, or damaged |
| `DSTEAL_US.xbe is not on this disc` | the disc has no US program |
| `this build supports the US executable only` | the US program on this disc differs from the supported one |
| `untranslated code reached at ...` | the translator missed a function. Please report it with the log |
| `Visual Studio is installed without its C++ tools` | add *Desktop development with C++* in the Visual Studio Installer |
| Windows says the program is unrecognised | it is not signed |
