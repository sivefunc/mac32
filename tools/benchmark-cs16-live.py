#!/usr/bin/env python3
"""Measure live CS 1.6 movement and firing, with no demo playback."""
import argparse
import csv
import json
import os
import re
import subprocess
import tempfile
import time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--no-fire', action='store_true', help='Diagnostic movement-only control with identical timing')
parser.add_argument('--seconds', type=int, default=20)
parser.add_argument('--width', type=int, default=1024)
parser.add_argument('--height', type=int, default=768)
parser.add_argument('--extra', nargs='*', default=[])
parser.add_argument('--runs', type=int, default=1)
parser.add_argument('--cvar', action='append', default=[], metavar='NAME=NUMBER', help='Temporary numeric cvar preserved through map config reloads')
parser.add_argument('--fps-max', type=float, default=1000, help='High test cap; does not change the play profile')
parser.add_argument('--output', type=Path, required=True)
parser.add_argument('--engine', type=Path)
parser.add_argument('--windowed', action='store_true', help='Start with -windowed instead of -fullscreen (same width and height); input still needs the game frontmost')
args = parser.parse_args()
test_cvars = {}
for setting in args.cvar:
    match = re.fullmatch(r'([A-Za-z_][A-Za-z0-9_]*)=(-?[0-9]+(?:\.[0-9]+)?)', setting)
    if not match:
        parser.error('--cvar requires NAME=NUMBER')
    test_cvars[match[1]] = match[2]
root = Path(__file__).resolve().parents[1]
args.output.mkdir(parents=True, exist_ok=True)
helper = Path(tempfile.gettempdir()) / 'mac32-benchmark-input'
subprocess.run(['swiftc', '-O', str(root/'tools/cs16-benchmark-input.swift'), '-o', str(helper)], check=True)
results = []
for run in range(args.runs):
    log = (args.output/f'run-{run+1}.log').resolve()
    frames = (args.output/f'run-{run+1}.csv').resolve()
    # Never let a previous run's output satisfy this run's readiness or sample
    # checks. The engine creates these files when the process starts.
    log.unlink(missing_ok=True)
    frames.unlink(missing_ok=True)
    (args.output/'results.json').unlink(missing_ok=True)
    env = dict(os.environ, MOD='cstrike', MAC32_FRAMESTATS='1', MAC32_FRAMECSV=str(frames))
    if args.engine:
        env['MAC32_ENGINE'] = str(args.engine.resolve())
    userconfig = Path.home()/'Library/Application Support/Steam/steamapps/common/Half-Life/cstrike/userconfig.cfg'
    original_userconfig = userconfig.read_bytes()
    overrides = ''.join(f'\n{name} "{value}"\n' for name, value in test_cvars.items()).encode()
    userconfig.write_bytes(original_userconfig + overrides + f'\nfps_override "1"\nfps_max "{args.fps_max}"\nbind SPACE "+jump"\n'.encode())
    process = None
    try:
        process = subprocess.Popen([str(root/'bin/mac32'), 'run', '--log', str(log), 'Half-Life',
            '-windowed' if args.windowed else '-fullscreen', '-width', str(args.width), '-height', str(args.height), '-nomsaa', '-insecure',
            '+ip', '127.0.0.1', '+maxplayers', '16', '+map', 'de_dust2',
            '+fps_override', '1', '+fps_max', str(args.fps_max), *args.extra,
            '+fps_max', '+fps_override'], env=env)
        deadline = time.monotonic()+40
        while time.monotonic()<deadline:
            if process.poll() is not None:
                raise RuntimeError(f'Game exited; see {log}')
            if log.exists() and re.search(r'\x01[^\n]* connected', log.read_text(errors='replace')):
                break
            time.sleep(.25)
        else:
            raise RuntimeError(f'Connection timed out; see {log}')
        # The MOTD panel and team menu are not ready immediately after the
        # network connection.  Wait for the panel, dismiss it with Return (its
        # OK button), then choose Terrorist Force and a model.  Retry in case
        # the first Return landed before the VGUI panel accepted input.
        time.sleep(4)
        joined = False
        for attempt in range(6):
            # The helper exits when it cannot focus the window (a panel grab or
            # a slow MOTD can win the race); re-activate and retry instead of
            # failing the whole run.
            try:
                subprocess.run([str(helper), str(process.pid), '36'], check=True)
                time.sleep(1)
                subprocess.run([str(helper), str(process.pid), '46', '18', '18'], check=True)
            except subprocess.CalledProcessError:
                time.sleep(1)
                continue
            deadline = time.monotonic()+4
            while time.monotonic()<deadline:
                if 'joining the Terrorist force' in log.read_text(errors='replace'):
                    joined = True
                    break
                time.sleep(.1)
            if joined:
                break
            time.sleep(1)
        if not joined:
            raise RuntimeError('Player did not join the Terrorist team; benchmark discarded')
        # Joining a team is not spawning: if the model choice is lost the game
        # stays on the spectator camera. Nothing else is on the map, so the
        # first model drawn (the player's own weapon) shows the player is in.
        def drawn(log=log):
            text = log.read_text(errors='replace')
            text = text[text.index('joining the Terrorist force'):]
            # the second line is what builds before 2026-12-24 say
            return 'studio-mesh] first model drawn' in text or 'studio-normals] native draws' in text
        spawned = False
        for attempt in range(4):
            deadline = time.monotonic()+3
            while time.monotonic()<deadline and not drawn():
                time.sleep(.1)
            if drawn():
                spawned = True
                break
            subprocess.run([str(helper), str(process.pid), '18'], check=False)
        if not spawned:
            raise RuntimeError('Player did not spawn (spectator camera); benchmark discarded')
        time.sleep(2)
        started = time.clock_gettime(time.CLOCK_MONOTONIC)
        subprocess.run([str(helper), str(process.pid), '--stress', str(args.seconds), *(['--no-fire'] if args.no_fire else [])], check=True)
        ended = time.clock_gettime(time.CLOCK_MONOTONIC)
        log_text = log.read_text(errors='replace') if log.exists() else ''
        selected = []
        deadline = time.monotonic()+8
        while time.monotonic() < deadline:
            try:
                with frames.open(newline='') as stream:
                    samples = [(float(row[0]), float(row[1])) for row in csv.reader(stream)
                               if len(row) == 2]
            except (OSError, ValueError):
                samples = []
            selected = [(stamp, dt) for stamp, dt in samples if started <= stamp <= ended]
            before = [stamp for stamp, _ in samples if stamp <= started]
            after = [stamp for stamp, _ in samples if stamp >= ended]
            if before and after and started-before[-1] <= .1 and after[0]-ended <= .1:
                break
            time.sleep(.25)
        intervals = sorted(dt for stamp, dt in selected)
        if len(intervals) < 2 or not before or not after or started-before[-1] > .1 or after[0]-ended > .1:
            raise RuntimeError(f'Frame CSV did not bracket the complete action window ({len(intervals)} in-window samples); benchmark discarded')
        if any(dt <= 0 for dt in intervals):
            raise RuntimeError('Non-positive frame interval; benchmark discarded')
        total = sum(intervals)
        over_10ms = sum(dt > 10 for dt in intervals)
        p95 = intervals[int((len(intervals)-1)*.95)]
        result = {'run': run+1, 'windowed': args.windowed, 'fps_max': args.fps_max, 'cvars': test_cvars, 'firing': not args.no_fire, 'frames': len(intervals), 'fps': len(intervals)*1000/total,
                      'median_ms': intervals[len(intervals)//2], 'p95_ms': p95, 'p99_ms': intervals[int((len(intervals)-1)*.99)],
                      'max_ms': intervals[-1], 'over_10ms': over_10ms, 'over_10ms_pct': over_10ms*100/len(intervals),
                      'log': str(log), 'frame_csv': str(frames), 'actions_start': started, 'actions_end': ended}
        results.append(result)
        print(json.dumps(result), flush=True)
        (args.output/'results.json').write_text(json.dumps(results,indent=2)+'\n')
    finally:
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill(); process.wait()
        userconfig.write_bytes(original_userconfig)
