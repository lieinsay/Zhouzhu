"""用生成请求及世界清单逐岛验证交付物。读取和初态检查只由独立 C++ 目标执行。"""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def check_fixture(data, fixture, args):
    spec = json.loads(fixture.read_bytes())
    check(spec["schema"] == 1 and spec["seed"] == args.seed and spec["group"] == args.node and
          spec["day"] + spec["time_s"] / 86400 == args.calendar_day, "清单身份或时间不匹配")
    for item in spec["inputs"]:
        path = data / item["path"]
        check(path.stat().st_size == item["bytes"] and
              hashlib.sha256(path.read_bytes()).hexdigest() == item["sha256"], path.name)
    for suffix, key in (("zib", "island_list_sha256"), ("hydro", "hydro_list_sha256")):
        paths = sorted(data.glob(f"island-*.{suffix}"))
        rows = (f"{p.name} {p.stat().st_size} {hashlib.sha256(p.read_bytes()).hexdigest()}\n" for p in paths)
        check(len(paths) == spec["island_count"] and
              hashlib.sha256("".join(rows).encode("ascii")).hexdigest() == spec[key], key)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("reader", type=Path)
    parser.add_argument("group", type=Path)
    parser.add_argument("--config", type=Path, required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--node", type=int, required=True)
    parser.add_argument("--hydro-island", required=True)
    parser.add_argument("--calendar-day", type=float, required=True)
    parser.add_argument("--fixture", type=Path, help="额外核对固定版本的全群岛体和供水清单")
    args = parser.parse_args()
    root = args.group
    data = root / "watershed"
    world = json.loads((root / "world.json").read_bytes())
    stamp = json.loads((root / "stamp.json").read_bytes())
    hydro = world["hydro"]
    config = args.config.read_bytes().replace(b"\r\n", b"\n")
    check(config == (data / "config.tsv").read_bytes(), "配置原文不匹配")
    config_sha1 = hashlib.sha1(config).hexdigest()
    island_sha1 = hashlib.sha1(b"".join(line + b"\n" for line in config.splitlines()
                                       if line.startswith(b"island\t"))).hexdigest()
    check(stamp["run"]["config_sha1"] == hydro["island_hydro_config_sha1"] == config_sha1 and
          stamp["run"]["island_sha1"] == island_sha1, "配置指纹不匹配")
    check(world["source"]["seed"] == stamp["run"]["seed"] == args.seed and
          world["source"]["node"] == stamp["node"] == args.node, "群身份不匹配")
    check(stamp["visit_zib_version"] == 5 and stamp["hydro_version"] == hydro["island_hydro_version"] == 1,
          "岛体或伴生档格式不符")
    check(hydro["watershed_calendar_day"] == stamp["hydro_calendar_day"] == args.calendar_day,
          "世界开局时刻不匹配")
    all_ids = list(range(len(world["islands"])))
    ids = all_ids if args.hydro_island == "all" else [int(args.hydro_island)]
    check(hydro["island_body_islands"] == all_ids and hydro["island_hydro_islands"] == ids, "岛号清单不匹配")
    check(set(data.glob("*.zib")) == {data / f"island-{i}.zib" for i in all_ids}, "岛体文件不匹配")
    check(set(data.glob("*.hydro")) == {data / f"island-{i}.hydro" for i in ids}, "供水文件不匹配")
    marker = ["ZIB5", args.node, len(all_ids), "ZHY1", len(ids), *ids]
    check((root / "visit.id").read_text().split() == list(map(str, marker)), "缓存标记不匹配")
    if args.fixture:
        check_fixture(data, args.fixture, args)
    day = int(args.calendar_day)
    seconds = (args.calendar_day - day) * 86400
    for i in ids:
        print(f"Island {args.node}-{i}", flush=True)
        subprocess.run([args.reader.resolve(), data, str(args.seed), str(args.node), str(i), str(day),
                        str(seconds), config_sha1, island_sha1, "ZWW2"], check=True, timeout=240)
    print(f"{len(ids)} / {len(all_ids)} ZHY1 OK")


if __name__ == "__main__":
    main()
