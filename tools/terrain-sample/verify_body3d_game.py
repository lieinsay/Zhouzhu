"""顺序无头运行真实地形验收场景，保留报告与 Godot 日志。"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import subprocess
import sys
import time

from prepare_body3d_game import OUTPUT, ROOT, WORK


def status_seed42():
    result = subprocess.run(["git", "-c", f"safe.directory={ROOT.as_posix()}",
                             "status", "--porcelain", "--", "game/planet/seed42"],
                            cwd=ROOT, capture_output=True, text=True, check=True, timeout=15)
    if result.stdout.strip():
        raise RuntimeError("正式 seed42 包存在改动，不能通过独立样板验收")


def verify_calendar(data):
    """同一验收位置逐日比对网页原生水情、场景点查和 M 地图，避免只检查时间标签。"""
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(WORK / "native"))
    from skyisle_gen import _core
    from skyisle_gen.cli import _ctx_from_run
    from skyisle_gen.web.body3d_views import find_zib_entry, water_at_date

    ctx = _ctx_from_run(str(WORK / "web/seed42-body3d"))
    info = find_zib_entry(ctx, dict(json.loads((WORK / "sources.json").read_bytes()), root=WORK), 6068, 1)
    survey = json.loads((OUTPUT / "terrain_review.json").read_bytes())
    raw = info["zib_path"].read_bytes()
    if (hashlib.sha256(raw).hexdigest() != survey["source_sha256"] or
            raw != (OUTPUT / "watershed/island-1.zib").read_bytes() or
            info["weather_path"].read_bytes() != (OUTPUT / "watershed/weather.bin").read_bytes()):
        raise ValueError("网页与游戏样板的岛体或天气不一致")
    body, _ = _core.IslandBody3D.deserialize_zib1(raw)
    pool = survey["points"][0]
    for row in data["sequence"] + data["calendar"]:
        year, day = row.get("year", 0), row.get("day", 85)
        wm, _, method = water_at_date(ctx, info, body, 6068, year, day, 27000.)
        expected = body.evaluate_water_at(pool["x"], pool["z"], wm)["depth_m"]
        actual = row.get("game", row.get("pool"))
        row.update(web_depth_m=expected, web_source=method)
        if not math.isclose(actual["depth"], expected, abs_tol=.001) or (
                "map" in row and not math.isclose(row["map"]["depth_m"], expected, abs_tol=.001)):
            data["failures"].append(f"第 {year} 年第 {day} 天深潭与网页差异超过 1 mm")
            data["ok"] = False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--godot", type=Path, default=Path("D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe"))
    args = parser.parse_args()
    status_seed42()
    report = WORK / "game_verify_report.json"
    log = WORK / "game_verify.log"
    if not (OUTPUT / "terrain_review.json").is_file():
        raise FileNotFoundError("先运行 prepare_body3d_game.py")
    report.write_text("{}", encoding="utf-8")
    before = time.perf_counter()
    command = [str(args.godot), "--headless", "--path", "game", "--log-file", log.as_posix(),
               "res://terrain_review/terrain_sample.tscn", "--", f"--terrain-package={OUTPUT.as_posix()}",
               f"--body3d-verify={report.as_posix()}"]
    try:
        with (WORK / "game_verify_console.log").open("wb") as console:
            result = subprocess.run(command, cwd=ROOT, stdout=console, stderr=subprocess.STDOUT, timeout=90)
        code = result.returncode
    except subprocess.TimeoutExpired:
        code = 124
    elapsed = (time.perf_counter() - before) * 1000
    status_seed42()
    data = json.loads(report.read_bytes())
    data.update(exit_code=code, total_process_ms=elapsed, seed42_clean=True)
    if data.get("ok"):
        try:
            verify_calendar(data)
        except Exception as exc:
            data["failures"].append(f"网页时间核对失败 {exc}")
            data["ok"] = False
    if not data.get("ok"):
        data["ok"] = False
    report.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Godot 退出码 {code}，耗时 {elapsed:.1f} ms。报告 {report}")
    return code if 0 < code < 256 else (0 if code == 0 and data["ok"] else 1)


if __name__ == "__main__":
    raise SystemExit(main())
