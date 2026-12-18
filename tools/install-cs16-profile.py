#!/usr/bin/env python3
"""Install the CS 1.6 profile and layout overrides, preserving existing files."""
from datetime import datetime
from pathlib import Path
import shutil
import sys
import re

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
        text = re.sub(r'^\s*mp_(?:startmoney|freezetime)\s+.*\n?', '', target.read_text(), flags=re.M)
        target.write_text(text.rstrip() + '\n\n' + src.read_text())
    else:
        shutil.copy2(src, target)
print(f'Installed profile in {game}; previous files saved in {backup}')
