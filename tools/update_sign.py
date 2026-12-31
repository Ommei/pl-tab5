"""更新の署名で使う共通の処理（鍵の場所、openssl の呼び出し、署名の対象の文字列）。

署名は ECDSA P-256 + SHA-256。秘密の鍵はリポジトリの外に置く。
    既定の場所: ~/pl-tab5-keys/update_key.pem
    変えるとき: 環境変数 PL_TAB5_SIGN_KEY に鍵のファイルを指定する
"""
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEY_HEADER = ROOT / "src" / "update_key.h"


def key_path() -> Path:
    env = os.environ.get("PL_TAB5_SIGN_KEY")
    return Path(env) if env else Path.home() / "pl-tab5-keys" / "update_key.pem"


def openssl() -> str:
    found = shutil.which("openssl")
    if found:
        return found
    for p in (r"C:\Program Files\Git\mingw64\bin\openssl.exe", r"C:\Program Files\Git\usr\bin\openssl.exe"):
        if Path(p).exists():
            return p
    raise SystemExit("openssl が見つかりません（Git for Windows に入っています）")


def run(*args: str, data: bytes = None) -> bytes:
    r = subprocess.run([openssl(), *args], input=data, capture_output=True)
    if r.returncode != 0:
        raise SystemExit("openssl が失敗しました: " + r.stderr.decode(errors="replace").strip())
    return r.stdout


def public_point(key: Path) -> bytes:
    """公開鍵（04 + X + Y の65バイト）。"""
    der = run("ec", "-in", str(key), "-pubout", "-outform", "DER")
    point = der[-65:]
    if len(der) != 91 or point[0] != 4:
        raise SystemExit("P-256 の鍵ではありません")
    return point


def header_point() -> bytes:
    """src/update_key.h に書いてある公開鍵。"""
    import re
    text = KEY_HEADER.read_text(encoding="utf-8")
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", text))


def message(version: int, name: str, size: int, sha256_hex: str) -> bytes:
    """署名の対象。本体側の pl::updateSigMessage と同じ並び。"""
    return f"pl-tab5-update-v1\n{version}\n{name}\n{size}\n{sha256_hex.lower()}\n".encode("ascii")


def _der_to_raw(der: bytes) -> bytes:
    """DER形式の署名（SEQUENCE { r, s }）を、r と s を32バイトずつ並べた形に直す。"""
    if der[0] != 0x30:
        raise SystemExit("署名の形式が想定と違います")
    i = 2 if der[1] < 0x80 else 2 + (der[1] & 0x7F)
    out = b""
    for _ in range(2):
        if der[i] != 0x02:
            raise SystemExit("署名の形式が想定と違います")
        n = der[i + 1]
        v = int.from_bytes(der[i + 2:i + 2 + n], "big")
        out += v.to_bytes(32, "big")
        i += 2 + n
    return out


def _raw_to_der(raw: bytes) -> bytes:
    def integer(b: bytes) -> bytes:
        b = b.lstrip(b"\0") or b"\0"
        if b[0] & 0x80:
            b = b"\0" + b
        return bytes([0x02, len(b)]) + b
    body = integer(raw[:32]) + integer(raw[32:])
    return bytes([0x30, len(body)]) + body


def sign(key: Path, msg: bytes) -> bytes:
    return _der_to_raw(run("dgst", "-sha256", "-sign", str(key), data=msg))


def verify(point: bytes, msg: bytes, raw_sig: bytes) -> bool:
    """公開鍵だけで署名を確かめる（本体と同じ確認をPCで行う）。"""
    # P-256 の公開鍵のDERは、決まった26バイトの頭に65バイトの点を続けたもの
    head = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200")
    with tempfile.TemporaryDirectory() as d:
        pub, sig = Path(d) / "pub.der", Path(d) / "sig.der"
        pub.write_bytes(head + point)
        sig.write_bytes(_raw_to_der(raw_sig))
        r = subprocess.run([openssl(), "dgst", "-sha256", "-verify", str(pub), "-keyform", "DER", "-signature", str(sig)],
                           input=msg, capture_output=True)
        return r.returncode == 0
