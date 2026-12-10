"""顺序无头运行真实地形验收场景，保留报告与 Godot 日志。"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import time

from prepare_body3d_game import OUTPUT, ROOT, WORK


def status_seed42():
    result = subprocess.run(["git", "-c", f"safe.directory={ROOT.as_posix()}",
                             "status", "--porcelain", "--", "game/planet/seed42"],
                            cwd=ROOT, capture_output=True, text=True, check=True, timeout=15)
    if result.stdout.strip():
        raise RuntimeError("正式 seed42 包存在改动，不能通过独立样板验收")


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
    if not data.get("ok"):
        data["ok"] = False
    report.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Godot 退出码 {code}，耗时 {elapsed:.1f} ms。报告 {report}")
    return code if 0 < code < 256 else (0 if code == 0 and data["ok"] else 1)


if __name__ == "__main__":
    raise SystemExit(main())
