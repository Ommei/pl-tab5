"""確認用: sim/shots の画像を4枚ずつ1枚にまとめる。使い方: python sim/sheet.py 出力名 画像名...（拡張子なし）"""
import sys
from PIL import Image
out, names = sys.argv[1], sys.argv[2:]
ims = [Image.open(f"sim/shots/{n}.png").resize((960, 540), Image.LANCZOS) for n in names]
s = Image.new("RGB", (960 * 2, 540 * ((len(ims) + 1) // 2)))
for i, im in enumerate(ims): s.paste(im, ((i % 2) * 960, (i // 2) * 540))
s.save(f"sim/shots/_{out}.png")
