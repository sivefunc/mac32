# Local CS 1.6 profile

Based on the user's config gist:
https://gist.github.com/vakesz/3aa06cdf82e1a5b7f1ad637709afc77e

Install with `python3 tools/install-cs16-profile.py` while the game is closed.
The installer backs up existing files. Server files are merged to preserve
other settings; config.cfg and userconfig.cfg are replaced.

Binds and sensitivity come from the gist. The profile keeps its 99.5 FPS cap
and override, disables VSync, uses raw mouse input, raises rate to 100000,
and keeps the command and update rates at 101. Gamma is limited to 3 rather
than the gist's 10. These are preferences and a frame cap, not a guarantee of
100 FPS under emulation.

Resource overrides repair control names absent from the shipped Mac UI
layouts. The options dialog height fix is in patches/goldsrc_gameui.c.
Local server defaults give new players $16000 and set freeze time to zero.

The GoldSrc video patch exposes classic render sizes in desktop fullscreen,
so 4:3 rendering does not require the monitor to expose a native 4:3 mode.
Do not use -stretchaspect if you want pillarboxing.

For frame-delivery measurements, launch with MAC32_FRAMESTATS=1. The log
reports five-second FPS and frame-time percentiles. Ignore loading intervals.
