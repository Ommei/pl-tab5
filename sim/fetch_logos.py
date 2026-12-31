#!/usr/bin/env python3
"""PC版シミュレーターで使うクラブのエンブレム画像を、sim/data/logos に取得する。

使い方:
    python sim/fetch_logos.py

エンブレムは各クラブの商標なので、このリポジトリには入れていない（.gitignore の対象）。
画像が無くてもPC版は動く（エンブレムの位置に無地の丸を表示する）。
実機は、起動後に同じ置き場所から自分で取得する。
"""
import json
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "sim" / "data" / "logos"
FIXTURES = ROOT / "test_host" / "fixtures"
PNG_MAGIC = b"\x89PNG\r\n\x1a\n"


def espn_ids():
    """5大リーグのチームのESPN ID（テスト用に保存してあるチーム一覧から読む）。"""
    ids = []
    for name in ("teams.json", "pd_teams.json", "bl1_teams.json", "sa_teams.json", "fl1_teams.json"):
        data = json.loads((FIXTURES / name).read_text(encoding="utf-8"))
        for entry in data["sports"][0]["leagues"][0]["teams"]:
            ids.append(str(entry["team"]["id"]))
    return ids


def fd_ids():
    """プレミアリーグのチームの football-data.org ID（PC版の順位表データから読む）。"""
    data = json.loads((ROOT / "sim" / "data" / "fd_standings.json").read_text(encoding="utf-8"))
    return [str(row["team"]["id"]) for row in data["standings"][0]["table"]]


def fetch(url, path):
    if path.exists():
        return "あり"
    request = urllib.request.Request(url, headers={"User-Agent": "pl-tab5-sim/1.0"})
    try:
        with urllib.request.urlopen(request, timeout=20) as response:
            body = response.read(400_000)
    except Exception as error:  # 1枚取れなくても続ける
        return f"失敗（{error}）"
    if not body.startswith(PNG_MAGIC):
        return "失敗（PNGではない）"
    path.write_bytes(body)
    time.sleep(0.2)  # 置き場所に負荷をかけない
    return "取得"


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    jobs = [(f"https://a.espncdn.com/combiner/i?img=/i/teamlogos/soccer/500/{i}.png&w=200&h=200", OUT / f"espn_{i}.png")
            for i in espn_ids()]
    jobs += [(f"https://crests.football-data.org/{i}.png", OUT / f"fd_{i}.png") for i in fd_ids()]
    failed = 0
    for url, path in jobs:
        result = fetch(url, path)
        if result.startswith("失敗"):
            failed += 1
            print(f"{path.name}: {result}")
    print(f"{len(jobs)} 枚のうち {len(jobs) - failed} 枚がそろいました: {OUT}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
