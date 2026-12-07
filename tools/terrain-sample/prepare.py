"""用正式制包入口为水系调试台和可步行的游戏场景生成同一份候选岛。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
import zlib

ROOT = Path(__file__).resolve().parents[2]
GEN = ROOT / "extern/skyisle-gen"
PROFILE = GEN / "config/watershed_terrain_sample_v3.toml"
OUTPUT = ROOT / "build/terrain-sample-v3"
RUN = ROOT / "build/river-bank-repair-20261126/release-worlds/seed42"
RUN_NAME = "seed42-terrain-v3"
SHIPPED = ROOT/"game/planet/terrain-sample-v3/groups/6068"
PREVIOUS = ROOT/"game/planet/terrain-sample/groups/6068"
PREVIOUS_PROFILE = GEN/"config/watershed_terrain_sample.toml"
REFORMED_PROFILE = GEN/"config/watershed_terrain_sample_v4.toml"
SHORE_PROFILE = GEN/"config/watershed_terrain_sample_v5.toml"
CHANNEL_PROFILE = GEN/"config/watershed_terrain_sample_v6.toml"
SHORE_FLAGS = ("shore_weathering", "river_banks", "lake_banks")


def sample_config(profile_path=None):
    raw = (ROOT/"game/planet/seed42/config.tsv").read_text(encoding="utf-8")
    profile = tomllib.loads((profile_path or PROFILE).read_text(encoding="utf-8"))["island"]
    changes = {}
    for section, fields in profile.items():
        for key, value in fields.items():
            field = f"{section}.{key}"
            kind = "vec" if isinstance(value, list) else "num"
            data = ",".join(str(float(v)) for v in value) if kind == "vec" else str(float(value))
            changes[field] = "\t".join(("island", kind, field, data))
    lines = []
    for line in raw.splitlines():
        parts = line.split("\t")
        lines.append(changes.pop(parts[2], line) if len(parts) == 4 and parts[0] == "island" else line)
    return "\n".join([*lines, *changes.values(), ""])


def shore_config(variant):
    enabled, refinement = {
        "full": (SHORE_FLAGS, 8), "fine": (SHORE_FLAGS, 16),
        "weather": (SHORE_FLAGS[:1], 8), "weather-fine": (SHORE_FLAGS[:1], 16),
        "river": (SHORE_FLAGS[:2], 8), "lake": (SHORE_FLAGS[::2], 8),
    }[variant]
    removed = {f"watershed.{k}" for k in SHORE_FLAGS if k not in enabled}
    rows = []
    for line in sample_config(SHORE_PROFILE).splitlines():
        fields = line.split("\t")
        if len(fields)==4 and fields[0]=="island":
            if fields[2] in removed:
                continue
            if fields[2]=="watershed.detail_refinement":
                fields[3]=str(float(refinement))
        rows.append("\t".join(fields))
    return ("\n".join(rows)+"\n").encode()


def verify_package(group, config, previous_weather=False):
    stamp = json.loads((group/"stamp.json").read_bytes())
    world = json.loads((group/"world.json").read_bytes())
    if ([x["island"] for x in stamp["direct_formation"]] != [1] or stamp["node"] != 6068 or stamp["run"]["seed"] != 42
            or stamp["run"]["config_sha1"] != hashlib.sha1(config).hexdigest()
            or world["hydro"]["watershed_source_islands"] != [1] or world["hydro"]["watershed_calendar_day"] != 85.3125):
        raise ValueError("候选包的岛号、配置或开局历日与样板不同")
    archive = group/"watershed"
    if (archive/"config.tsv").read_text("utf-8") != config.decode():
        raise ValueError("水情与制包配置不同")
    crc = []
    predictive=b"island\tnum\twatershed.predictive_archive\t1.0" in config.splitlines()
    for name, magic in (("bed-1.bin", b"ZWB3" if predictive else b"ZWB2"), ("weather.bin", b"ZWW2" if previous_weather else b"ZWW1"), ("state-1.bin", b"ZWC1")):
        raw = (archive/name).read_bytes()
        tag, node, signature, length = struct.unpack_from("<4sq40sI", raw)
        if (tag, node, signature.decode()) != (magic, 6068, stamp["run"]["island_sha1"]):
            raise ValueError(f"{name} 与样板源不符，请核对 Git LFS 实体")
        if tag == b"ZWC1":
            payload = zlib.decompress(raw[56:])
            if len(payload) != length or struct.unpack_from("<iIIid", payload) != (1, *crc, 85, 27000.):
                raise ValueError("检查点与实际床面、天气或历日不符")
        else:
            crc.append(zlib.crc32(raw))
    return stamp


def link_input(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.exists():
        if source.samefile(target):
            with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as copied:
                with source.open("rb") as original:
                    shutil.copyfileobj(original, copied)
            os.replace(copied.name, target)
            return
        if target.read_bytes() == source.read_bytes():
            return
        raise ValueError(f"已有不同的行星输入，请选新的样板目录：{target}")
    shutil.copyfile(source, target)


def publish_web(output, planet_run, group, stamp, reformed=False, shores=False, channel=False, previous_weather=False):
    # Only immutable upstream planet stages are shared. All island products,
    # dates and web caches have a separate location from the original run.
    sys.path.insert(0, str(GEN))
    import skyisle_gen
    native = output/"native-final" if (output/"native-final").is_dir() else output/"native"
    if native.is_dir():
        skyisle_gen.__path__.insert(0, str(native))
    from skyisle_gen.cli import main as skyisle
    from skyisle_gen.web.water_source import matches_manifest
    known = json.loads((ROOT/"tools/water-view/sources.json").read_bytes())["runs"]["seed42"]
    if not (planet_run/"manifest.json").is_file():
        planet_run = output/"planet-input"/"seed42"
        if not (planet_run/"manifest.json").is_file():
            if skyisle(["run", "--seed", "42", "--upto", "9", "--out", str(planet_run.parent)]):
                raise RuntimeError("无法重建样板所用行星")
    if not matches_manifest(planet_run/"manifest.json", known):
        raise ValueError("输入与登记的 seed42 行星阶段指纹不符")
    review = json.loads((ROOT/"game/terrain_review/terrain_sample_points.json").read_bytes())
    if shores or channel:
        old_name,old_profile=("v6",CHANNEL_PROFILE) if previous_weather else ("v5",SHORE_PROFILE) if channel else ("v4",REFORMED_PROFILE)
        base=ROOT/f"build/terrain-sample-{old_name}/groups/6068"
        if not base.is_dir():
            base=ROOT/f"game/planet/terrain-sample-{old_name}/groups/6068"
        before=verify_package(base,sample_config(old_profile).encode())
        variants=[("seed42-terrain-v6",group,CHANNEL_PROFILE,stamp,"河槽复核") if channel else
                  ("seed42-terrain-v5",group,SHORE_PROFILE,stamp,"风化与河湖岸冲淤"),
                  ("seed42-terrain-"+old_name,base,old_profile,before,"退回的浅滩样板" if channel else "原岸线")]
        if previous_weather:
            variants=[("seed42-terrain-v6-history",group,CHANNEL_PROFILE,stamp,"继承上年降水与融雪"),
                      ("seed42-terrain-v6",base,CHANNEL_PROFILE,before,"v6 空库存开局")]
    elif reformed:
        before=verify_package(SHIPPED,sample_config(PROFILE).encode())
        variants=[("seed42-terrain-v4",group,REFORMED_PROFILE,stamp,"坡面输土后"),
                  (RUN_NAME,SHIPPED,PROFILE,before,"坡面输土前")]
    else:
        variants=[(RUN_NAME, group, PROFILE, stamp, "河网与湿面修订")]
    if not (reformed or shores or channel) and PREVIOUS.is_dir():
        previous = verify_package(PREVIOUS, sample_config(PREVIOUS_PROFILE).encode())
        variants.append(("seed42-terrain", PREVIOUS, PREVIOUS_PROFILE, previous, "退回的直接成形样板"))
    register_variants(output,planet_run,variants,review)


def register_variants(output,planet_run,variants,review):
    from overview import write_overview
    from skyisle_gen.cli import _ctx_from_run
    from skyisle_gen.island import with_island_profile,resolve_island_settings
    catalog = {"runs": {}}
    for name, package, profile, identity, label in variants:
        run = output/"web"/name
        for item in ("config.resolved.toml", "manifest.json"):
            link_input(planet_run/item, run/item)
        for stage in sorted(planet_run.glob("s[0-9][0-9]_*")):
            for path in stage.iterdir():
                if path.is_file() and path.suffix in (".json", ".npz"):
                    link_input(path, run/stage.name/path.name)
        ctx = _ctx_from_run(str(run))
        write_overview(ctx, package, identity)
        ctx = with_island_profile(ctx, GEN/"config/watershed_group.toml")
        cfg = resolve_island_settings(with_island_profile(ctx, profile)).island
        signature = hashlib.sha256(json.dumps(cfg, sort_keys=True, ensure_ascii=False).encode()).hexdigest()
        catalog["runs"][name] = {
            "manifest_sha256": hashlib.sha256((run/"manifest.json").read_bytes()).hexdigest(),
            "profile": os.path.relpath(profile, output), "groups": os.path.relpath(package.parent, output),
            "review": review, "source_label": label, "island_sha1": identity["run"]["island_sha1"],
            "settings_sha256": signature}
    (output/"sources.json").write_text(json.dumps(catalog, ensure_ascii=False, indent=2), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--planet-run", type=Path, default=RUN)
    parser.add_argument("--publish-existing", action="store_true", help="只登记已按这份配置生成的候选包")
    parser.add_argument("--use-shipped", action="store_true", help="从随游戏提供的候选岛准备网页，不重新计算地貌和水情")
    parser.add_argument("--install", action="store_true", help="首次安装候选岛到游戏的样板目录")
    parser.add_argument("--watershed-checkpoint", type=Path, help="从与新生成的床面、天气完全匹配的检查点继续")
    modes=parser.add_mutually_exclusive_group()
    modes.add_argument("--creep", action="store_true", help="用原岩土与同一场天气成形坡面输土样板")
    modes.add_argument("--shores", action="store_true", help="生成河湖岸冲淤样板并登记与 v4 的同日水情")
    modes.add_argument("--shore-controls", action="store_true", help="生成风化、独立河岸、独立湖岸和网距对照的静态床面")
    modes.add_argument("--channel", action="store_true", help="生成 v6 河槽候选和被退回样板的同源网页登记")
    modes.add_argument("--channel-fine", action="store_true", help="仅细化调查网距，独立重生 v6 的成熟床面")
    parser.add_argument("--previous-weather-year", action="store_true", help="在同一 v6 河床上接入前一年天气并独立制包")
    args = parser.parse_args()
    if args.previous_weather_year and not args.channel:
        parser.error("--previous-weather-year 需要 --channel")
    output = (args.out or (ROOT/"build/dry-season-6068" if args.previous_weather_year else
                           ROOT/"build/terrain-sample-v6" if args.channel or args.channel_fine else
                           ROOT/"build/terrain-sample-v5" if args.shores or args.shore_controls else
                           ROOT/"build/terrain-sample-v4" if args.creep else OUTPUT)).resolve()
    if output == ROOT or output.is_relative_to(ROOT/"game"):
        parser.error("请使用独立的样板输出目录")
    output.mkdir(parents=True, exist_ok=True)
    def generate(group,config,day,resume=()):
        subprocess.run([str(ROOT/"cmake-build-debug/zhouzhu_gen.exe"), "group", "--config", str(config),
                        "--seed", "42", "--node", "6068", "--watershed-island", "1", "--out", str(group),
                        "--lod-layout", str(ROOT/"game/planet/seed42/lods.bin"), "--calendar-day", str(day), *resume],
                       cwd=ROOT, check=True)
    if args.shore_controls:
        for name in ("weather","weather-fine","river","lake","fine"):
            cfg=output/(name+"-config.tsv")
            cfg.write_bytes(shore_config(name))
            generate(output/"controls"/name/"groups/6068",cfg,0.)
        return
    if args.channel_fine:
        config=output/"fine.tsv"
        config.write_bytes(sample_config(CHANNEL_PROFILE).replace("watershed.detail_refinement\t8.0",
                                                                  "watershed.detail_refinement\t16.0").encode())
        generate(output/"fine/groups/6068",config,0.)
        return
    shipped=(ROOT/"game/planet/terrain-sample-v6-history/groups/6068" if args.previous_weather_year else
             ROOT/"game/planet/terrain-sample-v6/groups/6068" if args.channel else
             ROOT/"game/planet/terrain-sample-v5/groups/6068" if args.shores else
             ROOT/"game/planet/terrain-sample-v4/groups/6068" if args.creep else SHIPPED)
    group = shipped if args.use_shipped else output/"groups/6068"
    config = output/"config.tsv"
    data = sample_config(CHANNEL_PROFILE if args.channel else SHORE_PROFILE if args.shores else
                         REFORMED_PROFILE if args.creep else PROFILE).encode()
    if not args.publish_existing and not args.use_shipped:
        config.write_bytes(data)
        resume = ["--watershed-checkpoint", str(args.watershed_checkpoint.resolve())] if args.watershed_checkpoint else []
        if args.previous_weather_year:
            resume+=["--previous-weather-year","1"]
        generate(group,config,85.3125,resume)
    stamp = verify_package(group, data, args.previous_weather_year)
    if args.install and group != shipped:
        if shipped.exists():
            files = sorted(p.relative_to(group) for p in group.rglob("*") if p.is_file())
            if any(not (shipped/f).is_file() or (group/f).read_bytes() != (shipped/f).read_bytes() for f in files):
                parser.error("游戏样板目录已有另一份产物。请先核对两个包，再决定替换")
        else:
            shipped.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=shipped.parent) as parent:
                new = Path(parent)/"candidate"
                shutil.copytree(group, new)
                new.rename(shipped)
        group = shipped
    publish_web(output, args.planet_run.resolve(), group, stamp, args.creep, args.shores, args.channel, args.previous_weather_year)
    print(group)


if __name__ == "__main__":
    main()
