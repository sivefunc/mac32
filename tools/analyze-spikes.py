#!/usr/bin/env python3
"""Correlate [engine-spike] stage dumps with the frame-delivery CSV.

Usage: analyze-spikes.py RUN_DIR [--over MS] [--top N]
Reads run-1.csv (CLOCK_MONOTONIC swap timestamps) and run-1.log, buckets the
slow frames, and reports which engine stages dominate them.
"""
import argparse, csv, json, re, sys
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('run', type=Path)
ap.add_argument('--over', type=float, default=12.0, help='frame time considered a spike (ms)')
ap.add_argument('--top', type=int, default=12)
a = ap.parse_args()

log = (a.run / 'run-1.log').read_text(errors='replace')
results = json.loads((a.run / 'results.json').read_text())
st, en = results[0]['actions_start'], results[0]['actions_end']
frames = [(float(t), float(dt)) for t, dt in csv.reader((a.run / 'run-1.csv').open()) if len((t, dt)) == 2]
win = [(t, dt) for t, dt in frames if st <= t <= en]

spikes = [(t, dt) for t, dt in win if dt > a.over]
print(f"frames={len(win)} spikes>{a.over}ms={len(spikes)} "
      f"({100*len(spikes)/max(1,len(win)):.0f}%)  "
      f"nonspike_avg={sum(dt for _,dt in win if dt<=a.over)/max(1,len(win)-len(spikes)):.2f}ms")

# Parse [engine-spike] <mono> <stage> <ms> ms: s1 x s2 x ...
sp = []
for m in re.finditer(r'\[engine-spike\] ([0-9.]+) (\S+) ([0-9.]+) ms:(.*)', log):
    mono, stage, ms, body = m.group(1), m.group(2), float(m.group(3)), m.group(4)
    toks = body.split()
    parts = []
    i = 0
    while i + 1 < len(toks):
        try:
            parts.append((toks[i], float(toks[i + 1])))
            i += 2
        except ValueError:
            i += 1
    sp.append((float(mono), stage, ms, parts))

# Match each slow frame to the nearest spike dump at or just before its swap.
from collections import defaultdict
agg = defaultdict(lambda: [0, 0.0])
matched = 0
for t, dt in spikes:
    best = None
    for mono, stage, ms, parts in sp:
        if mono <= t + 0.002 and (best is None or mono > best[0]):
            best = (mono, stage, ms, parts)
    if best is None:
        agg['(no dump)'][0] += 1
        continue
    matched += 1
    for nm, val in best[3][:a.top]:
        agg[nm][0] += 1
        agg[nm][1] += val
print(f"matched {matched}/{len(spikes)} spikes to a dump\n")
print(f"{'stage':28s} {'in spikes':>9s} {'avg ms/spike':>12s}")
for nm, (n, tot) in sorted(agg.items(), key=lambda kv: -kv[1][1])[:a.top + 3]:
    print(f"{nm:28s} {n:9d} {tot/max(1,n):12.2f}")