"""将现有游戏行星按已经支持的 ZZG1 / ZZR1 无损打包，并核算实占字节。"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import tempfile
import zlib


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def unpack(data, tag, prefix):
    if data[:4] != tag or len(data) < 12:
        raise ValueError(f"缺少 {tag.decode()} 文件头")
    size, = struct.unpack_from("<Q", data, 4)
    raw = zlib.decompress(data[12:])
    if len(raw) != size or not raw.startswith(prefix):
        raise ValueError(f"{tag.decode()} 内部数据的长度或标识不符")
    return raw


def copy_source(path, target, group_file):
    with path.open("rb") as stream:
        header = stream.read(48)
    if header.startswith(b"version https://git-lfs.github.com/spec/v1"):
        raise ValueError(f"{path} 是 Git LFS 指针，需要恢复源数据")
    tag = prefix = None
    if group_file and path.name == "terrain.bin":
        tag, prefix, level = b"ZZG1", b"ZZWG", 1
    elif group_file and path.name == "rivers.tsv" and not path.with_suffix(".bin").exists():
        tag, prefix, level = b"ZZR1", b"rivers ", 6
    if tag and not header.startswith(tag):
        raw = path.read_bytes()
        if not raw.startswith(prefix):
            raise ValueError(f"{path} 缺少 {prefix.decode()} 文件头")
        packed = tag + struct.pack("<Q", len(raw)) + zlib.compress(raw, level)
        if len(packed) < len(raw):
            if tag == b"ZZR1":
                target = target.with_suffix(".bin")
            target.write_bytes(packed)
            if unpack(target.read_bytes(), tag, prefix) != raw:
                raise ValueError(f"打包后还原结果与原文不同：{path}")
            return target, hashlib.sha256(raw).hexdigest()
    shutil.copyfile(path, target)
    if digest(path) != digest(target):
        raise ValueError(f"复制后数据不符：{path}")
    return target, None


def compact_planet(source, destination):
    source, destination = source.resolve(), destination.resolve()
    if destination.exists() or destination.is_relative_to(source):
        raise ValueError("请指定源行星目录之外的新输出目录")
    with (source / "planet.bin").open("rb") as stream:
        magic, version, seed, count = struct.unpack("<4sIII", stream.read(16))
    if magic != b"ZZPL" or version != 1 or not count:
        raise ValueError("需要游戏 ZZPL v1 行星目录")
    required = ("config.tsv", "weather.bin", "lods.bin")
    if not all((source / name).is_file() for name in required):
        raise ValueError("行星目录缺少配置、天气或远景")
    destination.parent.mkdir(parents=True, exist_ok=True)
    groups, compressed = {}, {}
    before = after = shared = 0
    with tempfile.TemporaryDirectory(dir=destination.parent) as staging:
        new = Path(staging) / "planet"
        for path in sorted(source.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(source)
            group = rel.parts[1] if len(rel.parts) >= 3 and rel.parts[0] == "groups" and rel.parts[1].isdigit() else None
            target = new / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            size = path.stat().st_size
            target, raw_sha = copy_source(path, target, group is not None and len(rel.parts) == 3)
            result = target.stat().st_size
            before += size
            after += result
            if group is None:
                shared += result
            else:
                row = groups.setdefault(group, dict(source_bytes=0, package_bytes=0, island_beds=0))
                row["source_bytes"] += size
                row["package_bytes"] += result
                row["island_beds"] += int(path.parent.name == "watershed" and path.match("bed-*.bin"))
            if raw_sha:
                compressed[str(rel.as_posix())] = dict(output=target.relative_to(new).as_posix(),
                    source_bytes=size, package_bytes=result, decoded_sha256=raw_sha)
        if len(groups) > count:
            raise ValueError("精细群数大于行星登记的群数")
        new.rename(destination)
    remaining = count - len(groups)
    return dict(seed=seed, total_groups=count, installed_groups=len(groups), island_beds=sum(g["island_beds"] for g in groups.values()),
        shared_bytes=shared, source_bytes=before, package_bytes=after, saved_bytes=before-after,
        remaining_groups=remaining, remaining_budget_bytes={str(gb): gb*10**9-after for gb in (5,10)},
        groups=groups, verified_compressed_files=compressed)


def compact_command(args):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--report", type=Path)
    options = parser.parse_args(args)
    if options.report and (options.report.resolve().is_relative_to(options.source.resolve()) or
                           options.report.resolve().is_relative_to(options.destination.resolve())):
        parser.error("核算报告应放在源目录和发布目录之外")
    report = compact_planet(options.source, options.destination)
    if options.report:
        options.report.parent.mkdir(parents=True, exist_ok=True)
        options.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf8")
    print(f"seed{report['seed']}，{report['installed_groups']}/{report['total_groups']} 群有随包精细文件，"
          f"{report['island_beds']} 座岛的成熟床面。{report['source_bytes']:,} → {report['package_bytes']:,} 字节。")
    return 0
