"""无损重包单座精细岛的样板群，并核对原始岩土、逐面水量和地下库存。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zlib

from prepare import GEN,ROOT


def verify(source,dest):
    from skyisle_gen.web.water_source import Archive
    stamp=json.loads((source/"stamp.json").read_bytes())
    world=json.loads((source/"world.json").read_bytes())
    island,=world["hydro"]["watershed_source_islands"]
    node=stamp["node"];profile=stamp["run"]["island_sha1"]
    name=f"bed-{island}.bin";checkpoint=f"state-{island}.bin"
    old,new=source/"watershed",dest/"watershed"
    if {p.name for p in old.iterdir()}!={p.name for p in new.iterdir()}:
        raise ValueError("源包和紧凑包的水文文件数量不同")
    other=lambda root:{p.relative_to(root) for p in root.rglob("*") if p.is_file() and
                       p.relative_to(root) not in (Path("watershed")/name,Path("watershed")/checkpoint)}
    others=other(source)
    if others!=other(dest) or any((source/f).read_bytes()!=(dest/f).read_bytes() for f in others):
        raise ValueError("天气、地图、配置或其他群文件发生变化")
    first=Archive(old/name,b"ZWB1",node,profile);second=Archive(new/name,b"ZWB1",node,profile)
    if second.kind!=b"ZWB3" or first.raw!=second.raw:raise ValueError("两份床面的原始岩土或拓扑字节不同")
    digest=hashlib.sha256(first.raw).hexdigest()
    old_crc,new_crc=first.crc,second.crc
    del first,second
    first=Archive(old/checkpoint,b"ZWC1",node,profile);second=Archive(new/checkpoint,b"ZWC1",node,profile)
    weather=zlib.crc32((old/"weather.bin").read_bytes())
    if first.take("iII")!=(island,old_crc,weather) or second.take("iII")!=(island,new_crc,weather) or first.raw[12:]!=second.raw[12:]:
        raise ValueError("检查点未绑定各自的床面或接受的物理状态发生变化")
    size=lambda root:sum(f.stat().st_size for f in root.rglob("*") if f.is_file())
    return dict(node=node,island=island,day=world["hydro"]["watershed_calendar_day"],canonical_bed_sha256=digest,
                accepted_state_sha256=hashlib.sha256(first.raw[12:]).hexdigest(),source_bed_bytes=(old/name).stat().st_size,
                compact_bed_bytes=(new/name).stat().st_size,source_group_bytes=size(source),compact_group_bytes=size(dest))


def compact(source,dest):
    source,dest=source.resolve(),dest.resolve()
    if source==dest or dest.is_relative_to(source) or source.is_relative_to(dest):
        raise ValueError("源群与新群需要独立目录")
    if dest.exists():return verify(source,dest)
    stamp=json.loads((source/"stamp.json").read_bytes());world=json.loads((source/"world.json").read_bytes())
    island,=world["hydro"]["watershed_source_islands"]
    dest.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        product=Path(temp)/"group"
        shutil.copytree(source,product,ignore=lambda path,names:{"watershed"} if Path(path)==source else set())
        folder=source/"watershed"
        subprocess.run([str(ROOT/"cmake-build-debug/zhouzhu_gen.exe"),"compact-watershed","--config",str(folder/"config.tsv"),
                        "--node",str(stamp["node"]),"--watershed-island",str(island),"--source",str(folder),
                        "--out",str(product/"watershed")],cwd=ROOT,check=True)
        result=verify(source,product)
        os.rename(product,dest)
    return result


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source",type=Path,required=True);p.add_argument("--output",type=Path,required=True)
    p.add_argument("--report",type=Path)
    args=p.parse_args();sys.path.insert(0,str(GEN))
    receipt=compact(args.source,args.output)
    if args.report:args.report.write_text(json.dumps(receipt,indent=2)+"\n","utf8")
    print(json.dumps(receipt,ensure_ascii=False))
