"""用原成形配置单独重建 6068 岛 1，保留旧包的世界坐标与岸边相机。"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys
import tomllib

from register_body3d_web import DEFAULT_OUT, GEN, ROOT, RUN_NAME, register_body3d

OUTPUT = ROOT / "build/island-body-6068-phase1"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    stages = parser.add_mutually_exclusive_group()
    stages.add_argument("--phase2", action="store_true", help="重建冲积岸坡、崖线和连续法线独立样板")
    stages.add_argument("--phase3", action="store_true", help="重建地下地质体和暗河水账独立样板")
    stages.add_argument("--phase4", action="store_true", help="对已验收的 v4 原包无损分页")
    stages.add_argument("--phase5", action="store_true", help="由原始输入重新生成精修阶段一分页样板")
    stages.add_argument("--phase6", action="store_true", help="重建湖口、岩溶湖盆与复合河槽分页样板")
    stages.add_argument("--hydro2", action="store_true", help="重建切穿岛缘的河槽与连续底壳")
    args = parser.parse_args()
    paged = args.phase5 or args.phase6 or args.hydro2
    output = ROOT / "build/island-body-6068-phase3" if args.phase3 else (
        ROOT / "build/island-body-6068-phase2" if args.phase2 else OUTPUT)
    if args.phase4:
        output = ROOT / "build/island-body-6068-phase4"
    if paged:
        output = ROOT / ("build/island-body-6068-phase6" if args.phase6 else "build/island-body-6068-phase5")
    if args.hydro2:
        output = ROOT / "build/island-body-6068-hydro2"
    sys.path.insert(0, str(GEN))
    import skyisle_gen
    native = output / "native"
    skyisle_gen.__path__.insert(0, str(native))
    from skyisle_gen import _core
    from skyisle_gen.config import _deep_merge
    from skyisle_gen.island import _node_inputs
    from skyisle_gen.island.engine import flat_config, inputs, planet_obj
    from skyisle_gen.pipeline import Context

    source = ROOT / "build/island-body-6068-phase6/original" if args.hydro2 else DEFAULT_OUT
    record = json.loads((source / "body-generation.json").read_bytes())
    original = source / "game/groups/6068"
    group = source / "baseline/groups/6068"
    if args.hydro2:
        record["original_generator_commit"] = record.pop("generator_commit")
        record["original_build_note"] = record.pop("build_note", "")
        record["native_sha256"] = hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest()
    review = json.loads((original / "terrain_review.json").read_bytes())
    if (Path(_core.__file__).parent != native or
            record["sha256"] != review["source_sha256"] or
            record["sha256"] != hashlib.sha256((source / "island-1.zib").read_bytes()).hexdigest() or
            review["island_sha1"] != json.loads((group / "stamp.json").read_bytes())["run"]["island_sha1"] or
            (original / "watershed/weather.bin").read_bytes() != (group / "watershed/weather.bin").read_bytes()):
        raise ValueError("原始岛体、测站、群天气或候选内核不匹配")
    cfg = {}
    for filename, digest in record["config_sha256"].items():
        data = (ROOT / filename).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"原始参数已改变 {filename}")
        cfg = _deep_merge(cfg, tomllib.loads(data.decode()))
    ctx = Context(cfg, 42, GEN / "out/seed42")
    flat = flat_config(cfg["island"])
    if {k: len(v) for k, v in flat.items()} != record["merged_config_keys"]:
        raise ValueError("岛屿输入字段不匹配")
    if args.phase2 or args.phase3 or paged:
        flat["num"]["surface.alluvial_banks"] = 1.0
        record["sample_overrides"] = {"surface.alluvial_banks": 1.0}
    if args.phase3 or paged:
        flat["num"]["surface.subsurface_network"] = 1.0
        record["sample_overrides"]["surface.subsurface_network"] = 1.0
    if args.phase4:
        phase3 = ROOT / "build/island-body-6068-phase3"
        checked = json.loads((phase3 / "connections.json").read_bytes())
        v4 = (phase3 / "island-1.zib").read_bytes()
        if (checked["sha256"] != hashlib.sha256(v4).hexdigest() or checked["failed"] or checked["falling_stage"]
                or checked["weather_sha256"] != hashlib.sha256((group / "watershed/weather.bin").read_bytes()).hexdigest()
                or int.from_bytes(v4[4:8], "little") != 4):
            raise ValueError("阶段四仅接受已通过连通复核的同源 v4 岛体")
        body, _ = _core.IslandBody3D.deserialize_zib1(v4)
        raw = body.serialize_zib1(paged=True)
        record.update(sample_overrides=json.loads((phase3 / "body-generation.json").read_bytes())["sample_overrides"],
                      v4_sha256=checked["sha256"], index_bytes=16 + int.from_bytes(raw[8:12], "little"))
    else:
        body = _core.IslandBody3D.build_from_planet(
            inputs(ctx, 6068, _node_inputs(ctx, 6068)), planet_obj(ctx), flat, 1, record["threads"])
        raw = body.serialize_zib1()
        if paged:
            v4 = raw
            raw = body.serialize_zib1(paged=True)
            record.update(v4_sha256=hashlib.sha256(v4).hexdigest(), index_bytes=16 + int.from_bytes(raw[8:12], "little"))
    if args.phase3 and int.from_bytes(raw[4:8], "little") != 4:
        raise ValueError("阶段三需要 ZIB1 v4 暗河与地下支路记录")
    if args.phase2 and int.from_bytes(raw[4:8], "little") != 3:
        raise ValueError("阶段二要求能读取冲积断面的 ZIB1 v3 生成器")
    restored, ms = _core.IslandBody3D.deserialize_zib1(raw)
    if (args.phase4 or paged) and (int.from_bytes(raw[4:8], "little") != 5 or restored.serialize_zib1() != v4):
        raise ValueError("ZIB1 v5 未能逐字节还原 v4 数据")
    if (restored.seed, restored.node_id, restored.island_id) != (42, 6068, 1):
        raise ValueError("样板岛身份错误")
    record.update(bytes=len(raw), sha256=hashlib.sha256(raw).hexdigest(), original_sha256=record["sha256"],
                  native=_core.__file__, build_seconds=body.build_seconds, decode_ms=ms)
    path = output / "island-1.zib"
    path.write_bytes(raw)
    (output / "body-generation.json").write_text(json.dumps(record, indent=2), "utf-8")
    catalog_path = register_body3d(output, ctx.out_dir, group, path)
    catalog = json.loads(catalog_path.read_bytes())
    run = catalog["runs"][RUN_NAME]
    for point in review["points"]:
        point["natural_bed"] = restored.sample_surface(point["x"], point["z"])["ground_y"]
    run["review"]["points"] = review["points"]
    label = "冲积岸坡与水体 · 阶段二" if args.phase2 else "河湖连通返工候选"
    if args.phase4:
        label = "分块读取与落地碰撞 · 阶段四"
    if args.phase5:
        label = "连续岸线 · 精修阶段一"
    if args.phase6:
        label = "湖口连续、岩溶湖盆与复合河槽"
    if args.hydro2:
        label = "岛缘河口贯通与连续底壳"
    run["source_label"] = ("地下地质体与暗河 · 阶段三" if args.phase3 else label) + " · 原机位"
    catalog_path.write_text(json.dumps(catalog, ensure_ascii=False, indent=2), "utf-8")
    print(record["sha256"], len(raw), body.build_seconds, ms)


if __name__ == "__main__":
    main()
