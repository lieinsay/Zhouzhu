"""从 CLI 的单岛供水群包构造隔离负例，用真实 GroupWorld 检查拒绝与重试。

python tests/check_visit_hydro_rejection.py --godot <Godot 4.4 可执行文件> --group <群包目录>
"""

import argparse
import json
import shutil
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PROBE = Path(__file__).with_name("visit_hydro_rejection.gd").resolve()


def make_case(root, case):
    world = root / "world.json"
    info = json.loads(world.read_bytes())
    hydro = info["hydro"]
    supplied = hydro["island_hydro_islands"]
    other = sorted(set(hydro["island_body_islands"]) - set(supplied))
    if len(supplied) != 1 or not other:
        raise ValueError("请使用至少两座岛、指定单岛 --hydro-island I 的逐岛包")
    data = root / "watershed"
    source = data / f"island-{supplied[0]}.hydro"
    if case == "missing-hydro":
        source.unlink()
        return f"{source.name} 缺少已登记"
    if case == "surplus-hydro":
        surplus = data / f"island-{other[0]}.hydro"
        shutil.copyfile(source, surplus)
        return f"{surplus.name} 未在天然供水清单登记"
    if case == "bad-config":
        with (data / "config.tsv").open("ab") as file:
            file.write(b"\n# mismatched config\n")
        return "config.tsv 天然供水配置不匹配"
    if case == "bad-hydro-byte":
        raw = bytearray(source.read_bytes())
        raw[-1] ^= 1
        source.write_bytes(raw)
        return "ZHY1: CRC32 mismatch"
    if case == "bad-manifest":
        supplied.append(supplied[0])
        expected = "island_hydro_islands 岛号不配套或重复"
    elif case == "wrong-day":
        day = hydro["watershed_calendar_day"]
        hydro["watershed_calendar_day"] = int(day) + (0.5 if day % 1 != 0.5 else 0.25)
        expected = "ZHY1: incorrect start seconds"
    else:
        raise ValueError(case)
    world.write_text(json.dumps(info, ensure_ascii=False), encoding="utf8")
    return expected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--godot", default="godot")
    parser.add_argument("--group", type=Path, required=True)
    args = parser.parse_args()
    good = args.group.resolve(strict=True)
    failures = []
    for case in ("missing-hydro", "surplus-hydro", "bad-manifest", "bad-config", "wrong-day", "bad-hydro-byte"):
        with tempfile.TemporaryDirectory(prefix="zhouzhu-") as directory:
            bad = shutil.copytree(good, Path(directory) / case)
            reason = make_case(bad, case)
            for mode in ("sync", "async"):
                cmd = [args.godot, "--headless", "--audio-driver", "Dummy", "--path", ROOT / "game",
                       "--log-file", Path(directory) / f"{mode}.log", "--script", PROBE, "--", bad, good, mode]
                try:
                    run = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=200)
                except subprocess.TimeoutExpired:
                    failures.append((case, mode, "timeout"))
                    continue
                text = run.stdout.decode("utf8", errors="replace")
                print(case, mode, f"exit={run.returncode}", text, sep="\n", flush=True)
                completed = [line for line in text.splitlines() if line.startswith("LOAD_COMPLETE ")]
                if (run.returncode != 0 or reason not in text or "CLEAN_EXIT ok=true" not in text or
                        completed != ["LOAD_COMPLETE loading=false loaded=false rebuilt=0",
                                      "LOAD_COMPLETE loading=false loaded=true rebuilt=1"]):
                    failures.append((case, mode, run.returncode))
    if failures:
        raise SystemExit(f"供水拒绝或重试失败 {failures}")
    print("12/12 供水坏包拒绝、释放和同进程重试通过")


if __name__ == "__main__":
    main()
