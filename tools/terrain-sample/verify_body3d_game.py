"""顺序无头运行真实地形验收场景，保留报告与 Godot 日志。"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import time

from prepare_body3d_game import PHASE1, PHASE2, PHASE4, PHASE5, ROOT, WORK


def status_seed42():
    result = subprocess.run(["git", "-c", f"safe.directory={ROOT.as_posix()}",
                             "status", "--porcelain", "--", "game/planet/seed42"],
                            cwd=ROOT, capture_output=True, text=True, check=True, timeout=15)
    if result.stdout.strip():
        raise RuntimeError("正式 seed42 包存在改动，不能通过独立样板验收")


def verify_calendar(data, work=WORK):
    output = work / "game/groups/6068"
    # 同一验收位置逐日比对网页原生水情、场景点查和 M 地图。
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(work / "native"))
    from skyisle_gen import _core
    from skyisle_gen.cli import _ctx_from_run
    from skyisle_gen.web.body3d_views import find_zib_entry, registered_points, water_at_date

    ctx = _ctx_from_run(str(work / "web/seed42-body3d"))
    info = find_zib_entry(ctx, dict(json.loads((work / "sources.json").read_bytes()), root=work), 6068, 1)
    survey = json.loads((output / "terrain_review.json").read_bytes())
    raw = info["zib_path"].read_bytes()
    if (hashlib.sha256(raw).hexdigest() != survey["source_sha256"] or
            raw != (output / "watershed/island-1.zib").read_bytes() or
            info["weather_path"].read_bytes() != (output / "watershed/weather.bin").read_bytes()):
        raise ValueError("网页与游戏样板的岛体或天气不一致")
    body, _ = _core.IslandBody3D.deserialize_zib1(raw)
    points = registered_points(info["entry"], body, info["zib_path"])
    if points != survey["points"]:
        raise ValueError("网页与游戏样板的登记测点不同")
    readings = [(points[0], row) for row in data["sequence"] + data["calendar"]]
    readings.extend((points[3], row) for row in data["inlet"])
    for point, row in readings:
        year, day = row.get("year", 0), row.get("day", 85)
        wm, _, method = water_at_date(ctx, info, body, 6068, year, day, 27000.)
        value = body.evaluate_water_at(point["x"], point["z"], wm)
        expected = value["depth_m"]
        actual = row.get("game", row.get("pool"))
        row.update(web_depth_m=expected, web_source=method)
        if point is points[3] and (value["lake_id"] != 25 or
                not math.isclose(actual["level"], wm.lake_stage_m[25], abs_tol=.001)):
            data["failures"].append(f"第 {day} 天河口与 25 号湖水位不一致")
            data["ok"] = False
        if not math.isclose(actual["depth"], expected, abs_tol=.001) or (
                "map" in row and not math.isclose(row["map"]["depth_m"], expected, abs_tol=.001)):
            data["failures"].append(f"第 {year} 年第 {day} 天{point['name']}与网页差异超过 1 mm")
            data["ok"] = False


def capture_banks(godot: Path, work: Path, destination: Path) -> int:
    """与 game/tests/water_view_e2e.gd 一样在屏外使用生产渲染器。"""
    output = work / "game/groups/6068"
    folder = destination / "banks"
    folder.mkdir(exist_ok=True)
    command = [str(godot), "--path", "game", "--position", "-30000,-30000", "--resolution", "1440x810",
               "--log-file", (folder / "godot.log").as_posix(), "--script", "res://terrain_review/capture_body3d_banks.gd",
               "--", f"--terrain-package={output.as_posix()}", f"--bank-output={folder.as_posix()}"]
    flags = 0
    if os.name == "nt":
        flags = subprocess.CREATE_NO_WINDOW
    start = time.monotonic()
    log = folder / "console.log"
    try:
        with log.open("wb") as console:
            code = subprocess.run(command, cwd=ROOT, stdout=console, stderr=subprocess.STDOUT,
                                  creationflags=flags, timeout=180).returncode
    except subprocess.TimeoutExpired:
        code = 124
    result = dict(exit_code=code, elapsed_s=time.monotonic()-start, timeout_s=180)
    (folder / "run.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    status_seed42()
    print(f"屏外渲染退出码 {code}，耗时 {result['elapsed_s']:.2f} s，日志 {log}")
    return code or int("ERROR:" in log.read_text(encoding="utf-8", errors="replace"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--godot", type=Path, default=Path("D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe"))
    parser.add_argument("--banks", action="store_true", help="仅运行屏外 GPU 岸边定点拍摄")
    parser.add_argument("--output-dir", type=Path, help="只写此目录，保留原样板的日志与报告")
    parser.add_argument("--landings-only", action="store_true", help="只测首次进场及四站瞬移，独立于完整验收报告")
    stages = parser.add_mutually_exclusive_group()
    stages.add_argument("--phase5", action="store_true", help="验收精修阶段一分页包和近岸画面")
    stages.add_argument("--phase4", action="store_true", help="验收阶段四分块读包与瞬移")
    stages.add_argument("--phase2", action="store_true", help="验收阶段二独立样板，报告单独存放")
    stages.add_argument("--phase1", action="store_true", help="验收阶段一独立样板，报告单独存放")
    args = parser.parse_args()
    work = PHASE5 if args.phase5 else PHASE4 if args.phase4 else PHASE2 if args.phase2 else PHASE1 if args.phase1 else WORK
    output = work / "game/groups/6068"
    if os.name == "nt":
        import ctypes
        ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002)
    status_seed42()
    prefix = "landings" if args.landings_only else "game_verify"
    destination = args.output_dir.resolve() if args.output_dir else work
    destination.mkdir(parents=True, exist_ok=True)
    report = destination / f"{prefix}_report.json"
    log = destination / f"{prefix}.log"
    if not (output / "terrain_review.json").is_file():
        raise FileNotFoundError("先运行 prepare_body3d_game.py")
    if args.banks:
        return capture_banks(args.godot, work, destination)
    report.write_text("{}", encoding="utf-8")
    before = time.perf_counter()
    command = [str(args.godot), "--headless", "--path", "game", "--log-file", log.as_posix(),
               "res://terrain_review/terrain_sample.tscn", "--", f"--terrain-package={output.as_posix()}",
               f"--body3d-verify={report.as_posix()}"]
    if args.landings_only:
        command.append("--landings-only")
    try:
        with (destination / f"{prefix}_console.log").open("wb") as console:
            result = subprocess.run(command, cwd=ROOT, stdout=console, stderr=subprocess.STDOUT, timeout=90)
        code = result.returncode
    except subprocess.TimeoutExpired:
        code = 124
    elapsed = (time.perf_counter() - before) * 1000
    status_seed42()
    data = json.loads(report.read_bytes())
    data.update(exit_code=code, total_process_ms=elapsed, timeout_s=90, seed42_clean=True)
    if data.get("ok") and not args.landings_only:
        try:
            verify_calendar(data, work)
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
