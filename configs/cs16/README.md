# Local CS 1.6 profile

Based on the user's config gist:
https://gist.github.com/vakesz/3aa06cdf82e1a5b7f1ad637709afc77e

Install with `python3 tools/install-cs16-profile.py` while the game is closed.
The installer backs up existing files. Server files are merged to preserve
other settings; config.cfg and userconfig.cfg are replaced.

Binds and sensitivity come from the gist. The profile leaves FPS uncapped
(`fps_max 1000` with `fps_override 1`) and disables VSync, uses raw mouse
input, raises rate to 100000,
and keeps the command and update rates at 101. Gamma is limited to 3 rather
than the gist's 10. These are preferences and a frame cap, not a guarantee of
100 FPS under emulation.

Resource overrides repair control names absent from the shipped Mac UI
layouts. The options dialog height fix is in patches/goldsrc_gameui.c.
Local server defaults give new players $16000 and set freeze time to zero.

The GoldSrc video patch exposes classic render sizes in desktop fullscreen,
so 4:3 rendering does not require the monitor to expose a native 4:3 mode.
Do not use -stretchaspect if you want pillarboxing.

## Local server: warmup, war and lo3

Type these in the console (`-`, `` ` `` or `~`):

| Command | Effect |
| --- | --- |
| `start_warmup` | from the main menu: de_dust2 in warmup mode |
| `start_war` | from the main menu: de_dust2 with match rules |
| `warmup` | switch the running server to warmup |
| `war` | switch the running server to match rules |
| `lo3` | match rules, then three restarts and live |

For another map use `exec war.cfg` (or `warmup.cfg`) and then
`map de_inferno`. The mode stays on after a map change: listenserver.cfg runs
at every map start and ends with `server_mode`, an alias that the last mode
file set. To start straight from the launcher, add
`+maxplayers 16 +exec war.cfg +map de_dust2`.

`war.cfg` follows the ESL 5on5 settings for CS 1.6 (2009): $800, 10 s freeze
time, 1:45 rounds, 35 s bomb timer, 15 s buy time, friendly fire on, dead
players see only their own team. MR15 is counted by the players: swap sides after
15 rounds and run `lo3` again. Voice and spectators stay allowed, unlike ESL.

`lo3.cfg` holds the frame rate at 100 while it runs, since `wait` lasts one
frame, and then sets `fps_max` back to 1000. Change that line if you use a
different cap. The game has no working bots without extra files.

listenserver.cfg raises the network limits to 102 updates and 100000 bytes per
second; the game's own defaults are 30 updates.

Do not put a semicolon in a comment: the game runs what follows it.

For frame-delivery measurements, launch with MAC32_FRAMESTATS=1. The log
reports five-second FPS and frame-time percentiles. Ignore loading intervals.

## Live performance benchmark

Close other game instances, then run:

```
python3 tools/benchmark-cs16-live.py --output /tmp/cs16-live --seconds 20
```

This launches a local insecure server in fullscreen at 1024x768, focuses the
window, waits for connection, presses Enter, M, 1, 1, and verifies that the
player joined Terrorists. It then alternates W/S, uses wheel-down for jump,
reloads, and taps mouse1. It does not use timedemo or demo playback. Keep the
game focused throughout; the input helper aborts if focus is lost.

The input sequence assumes the profile's W/S movement, R reload, mouse1 fire,
and wheel-down jump bindings. CSV timestamps use CLOCK_MONOTONIC, matching
the host's frame logger. Loading and menu samples are excluded. Results and
per-frame CSV files are written to the output directory. Frame percentiles
measure delivery intervals, including CPU, GPU and scheduling waits; they are
not GPU-only timings. Visual inspection is still needed to verify that the
player has spawned and the input events are effective.

Use `--engine /absolute/path/to/another/Mac32.app/Contents/MacOS/mac32` for a
comparison build, and `--width 800 --height 600` for a resolution comparison.
`MAC32_PROFILE_CALLS=1` additionally reports inclusive time and counts for the
busiest host-call bridges. Profiling adds overhead and should be disabled
when comparing frame delivery.

`MAC32_PROFILE_ENGINE=1` reports inclusive timings for the exact supported
GoldSrc engine build: server simulation, screen update, audio, render scene,
world, entities, and first-person weapon passes. Nested stages overlap; do not
sum them. Profiling adds overhead, so compare FPS with profiling disabled.

CS 1.6 launches enable the macOS threaded OpenGL driver to reduce render-thread
work. Set `MAC32_GL_MULTITHREAD=0` to disable it for comparison or troubleshooting.
Other games retain their existing driver behavior. This improves the measured
live workload but does not guarantee a 100 FPS minimum.

The live benchmark uses the same uncapped ceiling (`fps_override 1` and
`fps_max 1000`) by default to expose rendering headroom; `--fps-max 99.5`
reproduces the old 100 FPS cap for comparison. These are launch-time overrides.
The benchmark logs both active cvars and records the requested cap in its JSON
output.

Rendering-call batching is on by default for CS 1.6 (`MAC32_GL_BATCH=0` turns it off; other games keep it off unless `MAC32_GL_BATCH=1`). In the live benchmark it raised the average from about 77 to about 95 FPS.
It records common immediate-mode attributes/vertices in guest code on the main
rendering thread, snapshots vector arguments, and flushes before other host
calls. Secondary threads and display-list compilation use ordinary bridges.
All GL bridge hooks are no-ops when batching is off, since they run on every GL call.
`MAC32_GL_BATCH=1 MAC32_GL_BATCH_TEST=1 bin/mac32 selftest` checks framebuffer
output, vector snapshots, ordered fallback, and queue overflow through guest
stubs. This test needs a working macOS OpenGL context.

The benchmark temporarily appends the test cap to `userconfig.cfg`, because
GoldSrc can reload it after startup commands have printed their values. The
original bytes are restored after each run, including failed launches. Engine
stage profiling also reads the live cvar values every reporting interval.
