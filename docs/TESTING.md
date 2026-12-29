# Testing and debugging

The runtime reads environment variables that start with `RT_`. They are for testing; normal play needs none. Output files are
written to the current folder, and **some hold game data, so don't publish them**.

A frame number counts pictures drawn since the start. Pictures come at 30 a second in menus.

## Playing by itself

| Variable | Effect |
|---|---|
| `RT_WATCH=seconds` | stop after this long, listing what each game thread is doing. The exit code is 4 |
| `RT_PRESS=frame:buttons,...` | press buttons (hexadecimal mask: 10 is Start, 1000 is A) for 8 frames each |
| `RT_GAS=frame`, `RT_GASEND=frame` | accelerate from one frame until the other |
| `RT_BOT=seed` | with `RT_GAS`, steer and brake at random. The same seed drives the same way |
| `RT_MISSION=n` | every menu entry starts mission n: 0-9 are maps A01-A10, 10-19 are B01-B10 |
| `RT_WIN=frame` | finish the mission at this frame |
| `RT_ANYFOCUS=1` | accept input when the window is not in front |

## Settings for one run

`RT_FPS=30|60`, `RT_SCALE=1..6`, `RT_SCREEN=0|1|2` (window, borderless, exclusive), `RT_HEIGHT=pixels` (window height),
`RT_CPU=n` (processor for the game's code), `RT_MUTE=1` (no sound device; mixing still runs).

## Looking inside

| Variable | Effect |
|---|---|
| `RT_SHOT=n` | save a screenshot every n frames |
| `RT_DUMP=frame` | save that frame's render passes and list its draws |
| `RT_WHEN=text` | wait until a log message with this text appears: `RT_DUMP` then counts from that frame, and `RT_SHOT` lasts 200 frames |
| `RT_FRAME=frame` | write that frame's graphics commands to `frame.txt` |
| `RT_WAV=1` | write the sound to `sound.raw` (48 kHz, 16-bit, stereo) |
| `RT_VOICES=1` | write every playing voice, with its level, to `voices.txt` |
| `RT_AUDIOLOG=1` | log commands to the sound chip |
| `RT_NOFX=1` | leave out the engine distortion stage, which silences the player's engine |
| `RT_TRACE=1` | log kernel calls |
| `RT_POS=1` | log the camera at every picture |
| `RT_TIMES=1` | write the timing of each picture to `steps.txt` |
| `RT_PROF=seconds` | after this long, sample the threads and write `prof.txt` |
| `RT_STALL=1` | log what the threads are doing when no picture comes for 60 ms |
| `RT_WATCHMEM=address:seconds` | after this long, log the code that writes to an address |

The source has a few more for provoking rare timing problems, such as `RT_STRESS`, `RT_JITTER` and `RT_SLOWCALL`.

## Scripts

Run these from Git Bash. They expect the image at `../Wreckless.iso`.

| Script | Use |
|---|---|
| `run.sh` | start for a few seconds and show the end of the log |
| `one.sh name cpu seconds VAR=value ...` | one test run, in `private/one_<name>` |
| `missions.sh id ...` | drive at random in several missions at once |
| `stress.sh [microseconds ...]` | play the first mission until its clock runs out, in several copies |

In the results, look for `STOP`, `FAULT` or `not answered`. For example, to drive in two missions with this build:

```sh
sh missions.sh 0 9
```
