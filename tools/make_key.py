#!/usr/bin/env python3
"""更新に署名するための鍵を作り、公開鍵を src/update_key.h に書く。

使い方:
    python tools/make_key.py          鍵を新しく作る（すでにあれば何もしない）
    python tools/make_key.py --header すでにある鍵から src/update_key.h だけ書き直す

秘密の鍵はリポジトリの外（既定は ~/pl-tab5-keys/update_key.pem）に置く。
この鍵をなくすと、配った本体へ以後の更新を届けられなくなる。必ず別の場所にも控えを取ること。
この鍵が漏れると、他人が更新に署名できてしまう。GitHub などには絶対に置かないこと。
"""
import sys

import update_sign as us


def write_header(point: bytes) -> None:
    rows = [", ".join(f"0x{b:02x}" for b in point[i:i + 13]) for i in range(0, 65, 13)]
    us.KEY_HEADER.write_text(
        "// 更新の署名を確かめるための公開鍵（ECDSA P-256、04 + X + Y の65バイト）。\n"
        "// tools/make_key.py が書く。公開してよい値。対になる秘密の鍵はリポジトリの外に置く。\n"
        "#pragma once\n"
        "#include <stdint.h>\n\n"
        "namespace cfg {\n"
        "constexpr uint8_t kUpdateKey[65] = {\n    " + ",\n    ".join(rows) + "};\n"
        "}  // namespace cfg\n",
        encoding="utf-8", newline="\n")


def main() -> int:
    key = us.key_path()
    only_header = sys.argv[1:] == ["--header"]
    if sys.argv[1:] and not only_header:
        print(__doc__)
        return 2
    if key.exists():
        if not only_header:
            print(f"鍵はすでにあります（上書きしません）: {key}")
            print("公開鍵だけ書き直すときは --header を付けてください。")
            return 1
    else:
        if only_header:
            print(f"鍵がありません: {key}")
            return 1
        key.parent.mkdir(parents=True, exist_ok=True)
        us.run("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(key))
        print(f"秘密の鍵を作りました: {key}")
        print("この鍵の控えを、PCとは別の場所（USBメモリなど）にも取ってください。")
    write_header(us.public_point(key))
    print(f"公開鍵を書きました: {us.KEY_HEADER}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
