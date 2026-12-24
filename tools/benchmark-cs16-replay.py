#!/usr/bin/env python3
"""Measure frame pacing while playing a CS 1.6 or Half-Life demo, at normal speed or, with --frames, as a timedemo.

A timedemo draws each recorded frame once, as fast as it can, so two builds can be
compared over exactly the same frames."""
import argparse
import csv
import json
import os
import re
import subprocess
import time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--recording', type=Path, default=Path.home()/'Library/Application Support/Steam/steamapps/common/Half-Life/cstrike/dHb_gg_rec_2.dem')
parser.add_argument('--engine', type=Path)
parser.add_argument('--windowed', action='store_true', help='Start with -windowed instead of -fullscreen (same width and height)')
parser.add_argument('--offset', type=float, default=10, help='Playback seconds to skip before measurement')
parser.add_argument('--seconds', type=float, default=20)
parser.add_argument('--frames', type=int, nargs=2, metavar=('FIRST', 'LAST'), help='Run as a timedemo and measure these frames instead of a time')
parser.add_argument('--width', type=int, default=1024)
parser.add_argument('--height', type=int, default=768)
parser.add_argument('--fps-max', type=float, default=1000)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
if args.offset < 0 or args.seconds <= 0:
    parser.error('--offset must be nonnegative and --seconds positive')
if args.frames and not 0 <= args.frames[0] < args.frames[1]-1:
    parser.error('--frames needs FIRST below LAST')
root = Path(__file__).resolve().parents[1]
args.output.mkdir(parents=True, exist_ok=True)
recording = args.recording.expanduser().resolve()
if not recording.is_file():
    parser.error(f'recording does not exist: {recording}')
# GoldSrc playdemo accepts the demo basename from the game directory.
installed = Path.home()/'Library/Application Support/Steam/steamapps/common/Half-Life'
if recording.parent not in ((installed/'cstrike').resolve(), (installed/'valve').resolve()):
    parser.error(f'recording must be installed directly in cstrike or valve of {installed}')
if not re.fullmatch(r'[A-Za-z0-9_-]+', recording.stem):
    parser.error('recording name must contain only letters, digits, underscores, and hyphens')
log = (args.output/'replay.log').resolve()
frames = (args.output/'replay.csv').resolve()
results_path = args.output/'results.json'
for path in (log, frames, results_path):
    path.unlink(missing_ok=True)
env = dict(os.environ, MOD=recording.parent.name, MAC32_FRAMESTATS='1', MAC32_FRAMECSV=str(frames))
if args.engine:
    env['MAC32_ENGINE'] = str(args.engine.resolve())
cmd = [str(root/'bin/mac32'), 'run', '--log', str(log), 'Half-Life', '-windowed' if args.windowed else '-fullscreen', '-width', str(args.width), '-height', str(args.height), '-nomsaa',
       '+fps_override', '1', '+fps_max', str(args.fps_max), '+timedemo' if args.frames else '+playdemo', recording.stem]
process = subprocess.Popen(cmd, env=env, cwd=recording.parent)
try:
    # Require explicit demo playback evidence before timing; a fresh log prevents stale acceptance.
    deadline = time.monotonic()+60
    play_re = re.compile(rf'Playing demo from {re.escape(recording.name)}\.', re.IGNORECASE)
    # HLTV recordings may lack the server number, but show what the recorded server sent.
    map_re = re.compile(r'Server\s+#\s*\d+|Server tried to send invalid command', re.IGNORECASE)
    error_re = re.compile(r'(couldn.t open demo|failed to.*demo|error:|fatal error|demo.*(ended|finished|stopped))', re.IGNORECASE)
    playback_seen = False
    map_seen = recording.parent.name == 'valve'  # a single-player recording names no server
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f'Game exited before demo playback; see {log}')
        log_text = log.read_text(errors='replace') if log.exists() else ''
        if error_re.search(log_text):
            raise RuntimeError(f'Demo playback reported an error or ended early; see {log}')
        playback_seen |= bool(play_re.search(log_text))
        map_seen |= bool(map_re.search(log_text))
        if playback_seen and map_seen:
            break
        time.sleep(.2)
    else:
        raise RuntimeError(f'Demo playback was not confirmed in log: {log}')
    def read_samples():
        try:
            with frames.open(newline='') as stream:
                return [(float(r[0]), float(r[1])) for r in csv.reader(stream) if len(r) == 2]
        except (OSError, ValueError):
            return []
    if args.frames:
        # The slow frames at the start are the map loading; count from the last of them.
        first, last = args.frames
        deadline = time.monotonic()+60+last/100
        while True:
            samples = read_samples()
            start = max((i for i, (_, dt) in enumerate(samples[:140]) if dt > 150), default=0)
            if len(samples) >= start+last:
                break
            if process.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f'Demo ended or stalled at frame {len(samples)-start} of {last}; see {log}')
            time.sleep(.2)
        selected = samples[start+first:start+last]
        started, ended = selected[0][0], selected[-1][0]
    else:
        time.sleep(args.offset)
        started = time.clock_gettime(time.CLOCK_MONOTONIC)
        time.sleep(args.seconds)
        ended = time.clock_gettime(time.CLOCK_MONOTONIC)
        if process.poll() is not None:
            raise RuntimeError(f'Game exited during measurement; see {log}')
        if log.exists() and error_re.search(log.read_text(errors='replace')):
            raise RuntimeError(f'Demo playback ended or reported an error during measurement; see {log}')
        # Frame CSV may be buffered by the engine; wait for its timestamp range to flush.
        samples = []
        deadline = time.monotonic()+8
        while time.monotonic() < deadline:
            samples = read_samples()
            selected = [(stamp, dt) for stamp, dt in samples if started <= stamp <= ended]
            before = [stamp for stamp, _ in samples if stamp <= started]
            after = [stamp for stamp, _ in samples if stamp >= ended]
            if before and after and started-before[-1] <= .1 and after[0]-ended <= .1:
                break
            time.sleep(.25)
        if len(selected) < 2 or not before or not after or started-before[-1] > .1 or after[0]-ended > .1:
            raise RuntimeError(f'Frame CSV did not bracket the complete measurement window ({len(selected)} samples); benchmark discarded')
    intervals = sorted(dt for _, dt in selected)
    if any(dt <= 0 for dt in intervals):
        raise RuntimeError('Non-positive frame interval; benchmark discarded')
    over = sum(dt > 10 for dt in intervals)
    result = {'windowed': args.windowed, 'recording': str(recording), 'offset': args.offset, 'seconds': args.seconds, 'timedemo': args.frames, 'frames': len(intervals), 'fps': len(intervals)*1000/sum(intervals),
                  'median_ms': intervals[len(intervals)//2], 'p95_ms': intervals[int((len(intervals)-1)*.95)], 'p99_ms': intervals[int((len(intervals)-1)*.99)],
                  'max_ms': intervals[-1], 'over_10ms': over, 'over_10ms_pct': over*100/len(intervals), 'log': str(log), 'frame_csv': str(frames), 'actions_start': started, 'actions_end': ended}
    results_path.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(result), flush=True)
finally:
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill(); process.wait()
