"""使用现有验收包做无头主线程和屏外生产渲染器实测。"""
import argparse
import ctypes
import json
import subprocess
import time
from verify_body3d_game import PHASE5, PHASE6, ROOT, status_seed42

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase6", action="store_true", help="使用湖口与宽深河湖独立样板")
    parser.add_argument("--gpu", action="store_true")
    parser.add_argument("--output-dir", help="日志与报告目录，可与只读样板完全分离")
    parser.add_argument("--label", default="final")
    parser.add_argument("--godot", default="D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe")
    args = parser.parse_args()
    status_seed42()
    name = args.label + ("-gpu" if args.gpu else "-cpu")
    sample = PHASE6 if args.phase6 else PHASE5
    folder = ROOT / args.output_dir if args.output_dir else sample / "perf"
    folder.mkdir(parents=True, exist_ok=True)
    options = ["--position","-30000,-30000","--disable-vsync"] if args.gpu else ["--headless","--fixed-fps","60"]
    command = [args.godot, "--path", "game", *options, "--resolution", "1440x810", "--log-file",
               (folder/(name+".godot.log")).as_posix(), "--script","res://terrain_review/profile_body3d.gd",
               "--", f"--terrain-package={(sample/'game/groups/6068').as_posix()}",
               f"--perf-output={(folder/(name+'.json')).as_posix()}"]
    ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002)
    start = time.monotonic()
    log = folder/(name+".log")
    timeout = 300
    with log.open("wb") as f:
        try:
            code = subprocess.run(command, cwd=ROOT, stdout=f, stderr=subprocess.STDOUT, timeout=timeout,
                                  creationflags=subprocess.CREATE_NO_WINDOW).returncode
        except subprocess.TimeoutExpired:
            code = 124
    meta = dict(exit_code=code, elapsed_s=time.monotonic()-start, timeout_s=timeout, args=options)
    (folder/(name+".run.json")).write_text(json.dumps(meta,indent=2)+"\n",encoding="utf8")
    print(name,meta)
    status_seed42()
    return code or int("ERROR:" in log.read_text(encoding="utf8",errors="replace"))

if __name__ == "__main__":
    raise SystemExit(main())
