#!/usr/bin/env python3
"""実機（tab5-debug でビルドした版）の画面を取り込んだり、タッチを代行したりする。

使い方（pyserial と pillow が必要）:
    python tools/tab5_debug.py COM3 shot out.png          画面をPNGで保存
    python tools/tab5_debug.py COM3 tap 640 360           その位置をタッチ
    python tools/tab5_debug.py COM3 log 20                20秒間のログを表示
    python tools/tab5_debug.py COM3 reset                 再起動
    python tools/tab5_debug.py COM3 sd                    SDカードの中身の一覧
    python tools/tab5_debug.py COM3 wipe-sd               SDカードの中身をすべて消す（元に戻せない）
複数の操作を続けて書ける: ... tap 754 38 wait 2 shot a.png
"""
import base64
import sys
import time

import serial


def open_port(name):
    port = serial.Serial()
    port.port = name
    port.baudrate = 115200
    port.timeout = 0.3
    port.dtr = False  # 開いただけで再起動しないようにする
    port.rts = False
    port.open()
    return port


def read_until(port, marker, seconds, sink):
    buf = b""
    end = time.time() + seconds
    while time.time() < end:
        buf += port.read(65536)
        i = buf.find(marker)
        if i >= 0:
            sink(buf[:i])
            return buf[i + len(marker):]
    sink(buf)
    return None


def show(data):
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()


def read_rows(port, w, rows, seconds):
    """届いた行のうち、壊れていないものだけを rows に入れる。"""
    buf = b""
    end = time.time() + seconds
    while time.time() < end:
        buf += port.read(65536)
        if b"\nPLEND\n" in buf:
            break
    need = (w * 2 + 2) // 3 * 4
    for line in buf.split(b"\n"):
        if not line.startswith(b"~") or b":" not in line:
            continue
        parts = line[1:].split(b":")
        if len(parts) != 4 or not parts[0].isdigit() or not parts[1].isdigit() or len(parts[2]) != 6 or len(parts[3]) != need:
            continue
        try:
            raw = base64.b64decode(parts[3], validate=True)[: w * 2]
            want = int(parts[2], 16)
        except Exception:
            continue
        total = 0
        for b in raw:  # 本体側と同じ計算。合わない行は捨てて、取り直す
            total = (total * 31 + b) & 0xFFFFFF
        if total == want:
            rows[int(parts[0])] = (int(parts[1]), raw)


def shot(port, path):
    from PIL import Image

    port.reset_input_buffer()
    port.write(b"S\n")
    rest = read_until(port, b"\nPLSHOT ", 5, lambda data: None)
    if rest is None:
        print("画面を取り込めませんでした（tab5-debug の版ではない可能性があります）")
        return False
    while b"\n" not in rest:
        rest += port.read(64)
    w, h = (int(v) for v in rest.split(b"\n", 1)[0].split())
    if w == 0:
        print("画面を取り込めませんでした（裏の画面がありません）")
        return False
    rows = {}
    for attempt in range(4):
        rows = {}
        port.write(f"R 0 {h - 1}\n".encode())
        read_rows(port, w, rows, 40)
        for _ in range(6):  # ログの出力と混ざって壊れた行を取り直す
            missing = [y for y in range(h) if y not in rows]
            if not missing:
                break
            for y in missing[:200]:
                port.write(f"R {y} {y}\n".encode())
                read_rows(port, w, rows, 3)
        missing = [y for y in range(h) if y not in rows]
        if missing:
            print(f"{len(missing)} 行を取り込めませんでした")
            return False
        # 取り込みの途中で画面が描き直されると、前後の画面の行が混ざる。そのときは最初から取り直す
        if len({frame for frame, _ in rows.values()}) == 1:
            break
        time.sleep(0.5)
    else:
        print("画面が変わり続けていて、1枚にそろえられませんでした")
        return False
    rows = {y: raw for y, (frame, raw) in rows.items()}
    px = bytearray(w * h * 3)
    for y in range(h):
        raw = rows[y]
        for x in range(w):
            c = (raw[x * 2] << 8) | raw[x * 2 + 1]
            i = (y * w + x) * 3
            px[i] = (c >> 8) & 0xF8
            px[i + 1] = (c >> 3) & 0xFC
            px[i + 2] = (c << 3) & 0xF8
    Image.frombytes("RGB", (w, h), bytes(px)).save(path)
    print(f"保存: {path}")
    return True


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    port = open_port(argv[1])
    args = argv[2:]
    ok = True
    while args and ok:
        cmd = args.pop(0)
        if cmd == "shot":
            ok = shot(port, args.pop(0))
        elif cmd == "tap":
            x, y = args.pop(0), args.pop(0)
            port.write(f"T {x} {y}\n".encode())
            time.sleep(0.6)
        elif cmd == "sd":
            port.reset_input_buffer()
            port.write(b"L\n")
            read_until(port, b"PLEND\n", 30, lambda data: show(b"\n".join(l for l in data.split(b"\n") if l.startswith(b"PLSD")) + b"\n"))
        elif cmd == "wipe-sd":  # 元に戻せない
            port.reset_input_buffer()
            port.write(b"WIPE-SD\n")
            read_until(port, b"PLEND\n", 120, lambda data: show(b"\n".join(l for l in data.split(b"\n") if l.startswith(b"PLSD")) + b"\n"))
        elif cmd == "scroll":  # 一覧を進めて、描画にかかった時間（描画 ms、転送 ms）を表示
            dy = args.pop(0)
            port.reset_input_buffer()
            port.write(f"D {dy}\n".encode())
            rest = read_until(port, b"PLDRAW ", 3, lambda data: None)
            print("scroll", dy, "->", (rest or b"").split(b"\n")[0].decode(errors="replace"), "ms（描画 転送）")
        elif cmd == "sig":  # 署名の確認を本体で試す: sig <署名> <sha256> <番号> <大きさ> <名前> → 1=本物 0=偽物 -1=形式の誤り
            parts = [args.pop(0) for _ in range(5)]
            port.reset_input_buffer()
            port.write(("V " + " ".join(parts) + "\n").encode())
            rest = read_until(port, b"PLSIG ", 5, lambda data: None)
            print("sig ->", (rest or b"").split(b"\n")[0].decode(errors="replace"))
        elif cmd == "batt":  # 電池の残量・充電・電圧（mV）・電流（mA）
            port.reset_input_buffer()
            port.write(b"B\n")
            rest = read_until(port, b"PLBATT ", 3, lambda data: None)
            print("batt ->", (rest or b"").split(b"\n")[0].decode(errors="replace"))
        elif cmd == "perf":
            port.reset_input_buffer()
            port.write(b"P\n")
            rest = read_until(port, b"PLDRAW ", 3, lambda data: None)
            print("perf ->", (rest or b"").split(b"\n")[0].decode(errors="replace"), "ms（描画 転送）")
        elif cmd == "accel":  # 傾きセンサーの値（x y z、単位は重力加速度）
            port.reset_input_buffer()
            port.write(b"A\n")
            rest = read_until(port, b"PLACC ", 3, lambda data: None)
            print("accel ->", (rest or b"").split(b"\n")[0].decode(errors="replace"))
        elif cmd == "ppa":
            port.reset_input_buffer()
            port.write(b"PPA\n")
            read_until(port, b"PLEND\n", 30, lambda data: show(b"\n".join(l for l in data.split(b"\n") if l.startswith(b"PLPPA")) + b"\n"))
        elif cmd == "wait":
            time.sleep(float(args.pop(0)))
        elif cmd == "log":
            read_until(port, b"\x00never\x00", float(args.pop(0)), show)
        elif cmd == "reset":
            port.rts = True
            time.sleep(0.2)
            port.rts = False
        else:
            print(f"不明な操作: {cmd}")
            ok = False
    port.close()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
