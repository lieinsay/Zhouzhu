"""以磁盘上的文件长度结算阶段四样板，单独列出无上限和限额两种走访压力。"""
from __future__ import annotations

import argparse
import collections
import hashlib
import json
from pathlib import Path
import struct

from prepare_body3d_game import PHASE4, ROOT

PLANET = ROOT / "game/planet/seed42"
GB = 10**9


def size(folder: Path) -> int:
    return sum(p.stat().st_size for p in folder.rglob("*") if p.is_file())


def read(path: Path):
    return json.loads(path.read_bytes())


def lod_index(path: Path):
    entry = struct.Struct("<IfffHHHHQI")
    with path.open("rb") as f:
        magic, version, count = struct.unpack("<4sII", f.read(12))
        if magic != b"ZZLD" or version != 1:
            raise ValueError("远景档案版本不符")
        end = 12 + entry.size * count
        ids, intervals = set(), []
        for _ in range(count):
            node, res, _, _, rows, cols, islands, _, offset, length = entry.unpack(f.read(entry.size))
            if min(rows, cols, res, length) <= 0 or length < 24 * islands or (node, res) in ids:
                raise ValueError(f"远景分档无效 {node} {res}")
            ids.add((node, res))
            intervals.append((offset, length))
        for offset, length in sorted(intervals):
            if offset != end:
                raise ValueError("远景负载重叠或不连续")
            end += length
        if end != path.stat().st_size:
            raise ValueError("远景末尾与索引不同")
    return dict(records=count, groups=len({n for n, _ in ids}), bytes=end)


def cache_totals(root: Path, current: str):
    # 只汇总文件长度与生成器版本。玩家记忆、营造存档及日志内容不读入报告。
    if not root.is_dir():
        raise ValueError("指定的剧情世界目录不存在")
    summaries = []
    for folder in [root, *sorted(root.glob("islands-*"))]:
        if not folder.is_dir():
            continue
        groups = folder / "groups"
        stamps = [read(s)["run"]["island_sha1"] for s in groups.glob("*/stamp.json")]
        sizes = {k: size(folder / k) for k in ("groups", "lods", "memory", "works")}
        summaries.append(dict(groups=len(stamps), matching_config=stamps.count(current),
                              files_bytes=sizes, total_bytes=sum(sizes.values())))
    return dict(directories=summaries, total_bytes=sum(s["total_bytes"] for s in summaries))


def fixtures():
    scenarios = {}
    for name in ("single", "uniform", "alternating", "scattered", "sparse4096"):
        path = PHASE4 / "edit-fixtures" / (name + ".txt")
        chunks, cells = 0, 0
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line.startswith("chunk\t"):
                continue
            chunks += 1
            total = 0
            for run in line.split("\t")[3].split():
                value, _, length = run.partition("*")
                total += int(length or 1)
                if int(value):
                    cells += int(length or 1)
            if total != 256:
                raise ValueError("单块存档长度不符")
        scenarios[name] = dict(cells=cells, chunks=chunks, bytes=path.stat().st_size)
    if [s["cells"] for s in scenarios.values()] != [1, 65536, 65536, 65536, 4096]:
        raise ValueError("改地压力夹具不完整")
    return scenarios


def stress(cap: int, fixed: int, sizes: list[int], count: int):
    """仅回放尺寸，避免改写存档。预留完整新包的写入空间，然后才可释放可再生旧包。"""
    resident = collections.deque()
    total = fixed
    peak = total
    first_over = None
    no_limit = fixed
    reserve = max(sizes)
    if fixed + 2 * reserve > cap:
        raise ValueError("容量不足以同时保留一个完整包和一个在写包")
    for i in range(count):
        amount = sizes[i % len(sizes)]
        no_limit += amount
        if no_limit > cap and first_over is None:
            first_over = i + 1
        # 新包写完后，按先后次序让最早进入的可再生包退出。单次全星遍历无重复访问。
        peak = max(peak, total + amount)
        resident.append(amount)
        total += amount
        while total + reserve > cap:
            total -= resident.popleft()
    if peak > cap:
        raise ValueError("暂存阶段越过预算")
    return dict(budget_bytes=cap, fixed_bytes=fixed, temp_group_reserve=reserve,
                cache_limit=cap-fixed-reserve, cache_retained=len(resident), visits=count,
                peak_bytes=peak, final_bytes=total, uncapped_first_over=first_over,
                uncapped_final_bytes=no_limit)


def audit(story: Path):
    repack = read(PHASE4 / "seed42-storage.json")
    lod = lod_index(PLANET / "lods.bin")
    actual = size(PLANET)
    compact = size(PHASE4 / "compact-seed42")
    if ((repack["seed"], repack["total_groups"]) != (42, lod["groups"]) or
            (actual, compact) != (repack["source_bytes"], repack["package_bytes"])):
        raise ValueError("行星数据已变，请独立重做无损制包")
    scene = PHASE4 / "game/groups/6068"
    body = (scene / "watershed/island-1.zib").read_bytes()
    digest = hashlib.sha256(body).hexdigest()
    generation = read(PHASE4 / "body-generation.json")
    if (body[:8] != b"ZIB1\x05\0\0\0" or digest != generation["sha256"] or
            digest != read(scene / "terrain_review.json")["source_sha256"]):
        raise ValueError("独立样板身份不匹配")
    sample = size(scene)
    groups = repack["groups"]
    stamps = [read(PLANET / "groups" / node / "stamp.json") for node in groups]
    hashes = {s["run"]["island_sha1"] for s in stamps}
    if len(hashes) != 1:
        raise ValueError("剧情群版本不一致")
    visits = cache_totals(story, hashes.pop())
    edits = fixtures()
    largest = max(e["bytes"] for e in edits.values())
    # 同时计入整份独立验收群包，含网页测点和测试文件。原正式目录与紧凑发布包二选一。
    fixed = sample + visits["total_bytes"]
    measured = {}
    for label, package in (("installed", actual), ("compact", compact)):
        total = package + fixed + largest
        measured[label] = dict(package=package, total_bytes=total, with_save_temp=total+largest,
                               headroom={str(gb): gb*GB-total-largest for gb in (5, 10)})
    # 整星压力以未压缩正式目录为底，每群独立存 4096 个分散格。每次存档预留一份临时副本。
    sparse = edits["sparse4096"]["bytes"]
    stress_fixed = actual + fixed + (lod["groups"]+1) * sparse
    sizes = [g["source_bytes"] for g in groups.values()]
    pressure = {str(gb): stress(gb*GB, stress_fixed, sizes, repack["remaining_groups"]) for gb in (5, 10)}
    return dict(lod=lod, shared_bytes=repack["shared_bytes"], story_groups=groups,
                story_islands=repack["island_beds"], story_generation_seconds=[s["seconds"]["generate"] for s in stamps],
                sample_bytes=sample, zib_sha256=digest, zib_bytes=len(body), cache=visits, edits=edits,
                measured=measured, stress_replay=pressure,
                all_groups_scattered_save_only=lod["groups"]*edits["scattered"]["bytes"],
                scope="实测按文件逻辑字节计，包含旧版本缓存，独立开发工具及其网页缓存另存。压力回放循环使用六个实包的长度，未实装淘汰或删除存档。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--story", type=Path, required=True, help="只读剧情世界目录")
    args = parser.parse_args()
    result = audit(args.story)
    (PHASE4 / "budget.json").write_text(json.dumps(result, ensure_ascii=False, indent=2)+"\n", encoding="utf-8")
    print(json.dumps(result["measured"], ensure_ascii=False))


if __name__ == "__main__":
    main()
