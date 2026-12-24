#!/usr/bin/env python3
"""Install the CS 1.6 profile and layout overrides, preserving existing files."""
import shutil
import sys
from datetime import datetime
from pathlib import Path

source = Path(__file__).resolve().parents[1] / 'configs/cs16'
game = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / 'Library/Application Support/Steam/steamapps/common/Half-Life/cstrike'
if not (game / 'liblist.gam').exists():
    raise SystemExit(f'Not a CS 1.6 installation: {game}')
backup = game / ('mac32-backup-' + datetime.now().strftime('%Y%m%d-%H%M%S'))
for src in source.rglob('*'):
    if not src.is_file() or src.suffix not in ('.cfg', '.res'):
        continue
    relative = src.relative_to(source)
    target = game / relative
    if target.exists():
        saved = backup / relative
        saved.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(target, saved)
    target.parent.mkdir(parents=True, exist_ok=True)
    if src.name in ('listenserver.cfg', 'server.cfg') and target.exists():
        # Replace the lines this profile sets; keep the rest of the user's file.
        ours = src.read_text()
        names = {line.split()[0] for line in ours.splitlines() if line.strip()}
        names.discard('//')
        comments = {line.strip() for line in ours.splitlines() if line.startswith('//')}
        comments.add('// Local server defaults')
        kept = [line for line in target.read_text().splitlines()
                if line.strip() not in comments and (line.split() or [''])[0] not in names]
        target.write_text('\n'.join(kept).rstrip() + '\n\n' + ours)
    else:
        shutil.copy2(src, target)
print(f'Installed profile in {game}; previous files saved in {backup}')
