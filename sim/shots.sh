#!/bin/sh
# 全シナリオ・全タブの画面を sim/shots にPNGで保存する（Git Bashで実行）。
cd "$(dirname "$0")/.." && ROOT="$(pwd -W 2>/dev/null || pwd)" && mkdir -p sim/shots && rm -f sim/shots/*.bmp sim/shots/*.png &&
(cd sim/build && ./pl_sim.exe "$ROOT" --shots "$ROOT/sim/shots") &&
test_host/.venv/Scripts/python -c "
from PIL import Image; from pathlib import Path
for p in Path('sim/shots').glob('*.bmp'):
    im=Image.open(p); im.save(p.with_suffix('.png')); p.unlink()"
