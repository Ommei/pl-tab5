"""PC表示用のビルド。使い方: test_host/.venv/Scripts/python sim/build.py
ライブラリは初回だけコンパイルし、2回目以降はアプリ側のファイルだけ作り直す。"""
import subprocess, sys, shutil
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor

ROOT = Path(__file__).resolve().parent.parent
LIBS = ROOT / ".pio/libdeps/tab5"
SDL = ROOT / "sim/third_party/SDL2-2.30.9/x86_64-w64-mingw32"
OUT = ROOT / "sim/build"
ZIG = [sys.executable, "-m", "ziglang"]
INC = [LIBS / "M5GFX/src", LIBS / "M5Unified/src", LIBS / "ArduinoJson/src", ROOT / "lib/pldata",
       ROOT / "src", ROOT / "include", ROOT / "sim", SDL / "include", SDL / "include/SDL2"]
COMMON = ["-target", "x86_64-windows-gnu", "-O1", "-fno-sanitize=undefined", "-DM5GFX_BOARD=board_M5Tab5",
          "-DM5GFX_ROTATION=1", "-DSDL_MAIN_HANDLED"] + [f"-I{p}" for p in INC]

def compile_one(src: Path, lib: bool):
    obj = OUT / ("lib" if lib else "app") / (src.as_posix().replace("/", "_").replace(":", "") + ".o")
    obj.parent.mkdir(parents=True, exist_ok=True)
    if lib and obj.exists() and obj.stat().st_mtime > src.stat().st_mtime:
        return obj, None
    cxx = src.suffix == ".cpp"
    cmd = ZIG + (["c++", "-std=c++17"] if cxx else ["cc"]) + COMMON + (["-w"] if lib else ["-Wall"]) + ["-c", str(src), "-o", str(obj)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    # 失敗時はエラーを、アプリ側のファイルは警告も返す
    return obj, r.stderr if (r.returncode or (not lib and r.stderr.strip())) else None

def main():
    lib_src = [p for d in ("M5GFX/src", "M5Unified/src") for p in (LIBS / d).rglob("*") if p.suffix in (".c", ".cpp")]
    app_src = [ROOT / "src/ui.cpp", ROOT / "lib/pldata/pl_parse.cpp", ROOT / "sim/sim_store.cpp", ROOT / "sim/sim_main.cpp"]
    jobs = [(s, True) for s in lib_src] + [(s, False) for s in app_src]
    objs, failed = [], False
    with ThreadPoolExecutor(8) as ex:
        for (src, lib), (obj, err) in zip(jobs, ex.map(lambda j: compile_one(*j), jobs)):
            objs.append(obj)
            if err:
                print(f"--- {src}\n{err[:3000]}")
                if not obj.exists() or obj.stat().st_mtime < src.stat().st_mtime: failed = True
    if failed: sys.exit(1)
    exe = OUT / "pl_sim.exe"
    r = subprocess.run(ZIG + ["c++", "-target", "x86_64-windows-gnu"] + [str(o) for o in objs] + [str(SDL / "lib/libSDL2.dll.a"), "-o", str(exe)],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stderr[:6000]); sys.exit(1)
    shutil.copy(SDL / "bin/SDL2.dll", OUT / "SDL2.dll")
    print("OK", exe)

main()
