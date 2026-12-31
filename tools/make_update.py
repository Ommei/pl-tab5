#!/usr/bin/env python3
"""Wi-Fi経由の更新で配るファイル（firmware.bin と update.json）を dist/ に作る。

使い方:
    python tools/make_update.py
    python tools/make_update.py https://example.com/pl-tab5/firmware.bin

引数は、firmware.bin を置く予定のアドレス（https のみ）。省くと、src/config.h の kUpdateUrl が
GitHub のリリースを指しているときに限り、そのリリース（タグは v + 版の名前）のアドレスにする。
版の番号と名前は src/config.h の kFwVersion / kFwName から読む。
先に pio run でビルドしておくこと。

更新情報には署名を付ける。鍵は tools/make_key.py で作ったもの（リポジトリの外）を使う。
本体は、src/update_key.h の公開鍵で確かめられる署名の付いた更新だけを受け入れる。
"""
import hashlib
import json
import re
import shutil
import sys
from pathlib import Path

import update_sign as us

ROOT = Path(__file__).resolve().parent.parent
FIRMWARE = ROOT / ".pio" / "build" / "tab5" / "firmware.bin"
MAX_SIZE = 0x640000  # 書き込み先の領域の大きさ


def main() -> int:
    config = (ROOT / "src" / "config.h").read_text(encoding="utf-8")
    version = int(re.search(r"kFwVersion\s*=\s*(\d+)", config).group(1))
    name = re.search(r'kFwName\s*=\s*"([^"]+)"', config).group(1)
    github = re.search(r'kUpdateUrl\s*=\s*"https://github\.com/([^/"]+/[^/"]+)/releases/latest/download/update\.json"', config)
    if len(sys.argv) == 1 and github:
        url = f"https://github.com/{github.group(1)}/releases/download/v{name}/firmware.bin"
    elif len(sys.argv) == 2 and sys.argv[1].startswith("https://"):
        url = sys.argv[1]
        github = None
    else:
        print(__doc__)
        return 2
    if not FIRMWARE.exists():
        print(f"ファームウェアがありません。先にビルドしてください: {FIRMWARE}")
        return 1
    data = FIRMWARE.read_bytes()
    if len(data) > MAX_SIZE:
        print(f"ファームウェアが大きすぎます（{len(data)} バイト）")
        return 1
    key = us.key_path()
    if not key.exists():
        print(f"署名の鍵がありません: {key}（tools/make_key.py で作ります）")
        return 1
    point = us.public_point(key)
    if point != us.header_point():
        print("署名の鍵が、src/update_key.h の公開鍵と対になっていません。")
        print("この鍵で署名しても、配った本体は受け入れません。")
        return 1
    digest = hashlib.sha256(data).hexdigest()
    msg = us.message(version, name, len(data), digest)
    sig = us.sign(key, msg)
    if not us.verify(point, msg, sig):
        print("作った署名を確かめられませんでした。")
        return 1
    dist = ROOT / "dist"
    dist.mkdir(exist_ok=True)
    shutil.copyfile(FIRMWARE, dist / "firmware.bin")
    manifest = {
        "version": version,
        "name": name,
        "url": url,
        "size": len(data),
        "sha256": digest,
        "sig": sig.hex(),
    }
    (dist / "update.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"版 {name}（番号 {version}）、{len(data)} バイト")
    print(f"作成: {dist / 'firmware.bin'}")
    print(f"作成: {dist / 'update.json'}")
    if github:
        print("公開するとき（2つをまとめて置いてから公開される）:")
        print(f"  gh release create v{name} dist/firmware.bin dist/update.json --title {name} --notes \"...\"")
    else:
        print("firmware.bin を先に置き、update.json を最後に置いてください。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
