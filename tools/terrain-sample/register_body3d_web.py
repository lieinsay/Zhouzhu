"""为 6068 岛 1 整岛三维连续底子（ZIB1）登记正式『岛屿水系 3D 透视』与『岛屿地形与地下 3D 透视』运行目录。"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys

ROOT = Path(__file__).resolve().parents[2]
GEN = ROOT / "extern" / "skyisle-gen"
DEFAULT_OUT = ROOT / "build" / "island-body-6068"
DEFAULT_PLANET = ROOT / "build" / "river-bank-repair-20261126" / "release-worlds" / "seed42"
DEFAULT_GROUP = ROOT / "build" / "reach-review-6068" / "both-6m" / "groups" / "6068"
RUN_NAME = "seed42-body3d"


def game_review(output: Path, digest: str, island_sha1: str) -> dict:
    review = {"node": 6068, "island": 1, "source_sha256": digest, "points": []}
    path = output / "game/groups/6068/terrain_review.json"
    if path.is_file():
        source = json.loads(path.read_bytes())
        if (source.get("island_sha1") == island_sha1 and
                all(source.get(k) == review[k] for k in ("node", "island", "source_sha256"))):
            review["points"] = source["points"]
    return review


def refresh_game_review(output: Path, digest: str) -> None:
    path = output / "sources.json"
    if path.is_file():
        catalog = json.loads(path.read_bytes())
        run = catalog["runs"][RUN_NAME]
        run["review"] = game_review(output, digest, run["island_sha1"])
        path.write_text(json.dumps(catalog, ensure_ascii=False, indent=2), encoding="utf-8")


def copy_if_needed(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file():
        if dst.stat().st_size == src.stat().st_size and dst.read_bytes() == src.read_bytes():
            return
    shutil.copyfile(src, dst)


def register_body3d(output: Path, planet_run: Path, group_dir: Path, zib_path: Path) -> Path:
    if not zib_path.is_file():
        raise FileNotFoundError(f"找不到 ZIB1 岛体文件：{zib_path}")
    if not (group_dir / "stamp.json").is_file() or not (group_dir / "watershed" / "weather.bin").is_file():
        raise FileNotFoundError(f"找不到配套逐日天气与群包：{group_dir}")

    sys.path.insert(0, str(GEN))
    native = output / "native"
    import skyisle_gen
    if native.is_dir():
        skyisle_gen.__path__.insert(0, str(native.resolve()))
    from skyisle_gen.web.water_source import matches_manifest

    known = json.loads((ROOT / "tools" / "water-view" / "sources.json").read_bytes())["runs"]["seed42"]
    if not (planet_run / "manifest.json").is_file() or not matches_manifest(planet_run / "manifest.json", known):
        raise ValueError(f"行星阶段产物无效或指纹不匹配：{planet_run}")

    web_run = output / "web" / RUN_NAME
    for item in ("config.resolved.toml", "manifest.json"):
        copy_if_needed(planet_run / item, web_run / item)
    for stage in sorted(planet_run.glob("s[0-9][0-9]_*")):
        for path in stage.iterdir():
            if path.is_file() and path.suffix in (".json", ".npz"):
                copy_if_needed(path, web_run / stage.name / path.name)

    # 若本机已有 6068 群 2D 总览缓存，直接复用并标注三维连续底子入口，保证 ‹ 岛群调试台 秒开
    island_out = web_run / "islands" / "6068"
    donor = ROOT / "build" / "dry-season-6068" / "web" / "seed42-terrain-v6-history" / "islands" / "6068"
    if not (island_out / "island.json").is_file() and (donor / "island.json").is_file():
        island_out.mkdir(parents=True, exist_ok=True)
        for p in donor.iterdir():
            if p.is_file():
                copy_if_needed(p, island_out / p.name)
        ij = json.loads((island_out / "island.json").read_bytes())
        if "terrain_sample" in ij.get("meta", {}):
            ij["meta"]["terrain_sample"]["model"] = "整岛三维连续底子 ZIB1"
        (island_out / "island.json").write_text(json.dumps(ij, ensure_ascii=False, indent=2), "utf-8")

    stamp = json.loads((group_dir / "stamp.json").read_bytes())
    review = game_review(output, hashlib.sha256(zib_path.read_bytes()).hexdigest(), stamp["run"]["island_sha1"])

    catalog = {
        "runs": {
            RUN_NAME: {
                "manifest_sha256": hashlib.sha256((web_run / "manifest.json").read_bytes()).hexdigest(),
                "source_manifest_sha256": known["source_manifest_sha256"],
                "groups": os.path.relpath(group_dir.parent, output).replace("\\", "/"),
                "zib_islands": {
                    "6068:1": os.path.relpath(zib_path, output).replace("\\", "/"),
                },
                "island_sha1": stamp["run"]["island_sha1"],
                "review": review,
                "source_label": "整岛三维连续底子（方案 A）",
            }
        }
    }
    sources_path = output / "sources.json"
    sources_path.write_text(json.dumps(catalog, ensure_ascii=False, indent=2), encoding="utf-8")
    return sources_path


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--planet-run", type=Path, default=DEFAULT_PLANET)
    ap.add_argument("--group", type=Path, default=DEFAULT_GROUP)
    ap.add_argument("--zib", type=Path, default=DEFAULT_OUT / "island-1.zib")
    args = ap.parse_args()
    path = register_body3d(args.out.resolve(), args.planet_run.resolve(), args.group.resolve(), args.zib.resolve())
    print(path)


if __name__ == "__main__":
    main()
