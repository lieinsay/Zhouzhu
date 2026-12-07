"""把主河调查的真实水情交给同一份游戏和网页样板。"""
import argparse
import json
import re
from pathlib import Path
import subprocess
import sys
import time

import numpy as np

from channel_states import RiverRun,file_sha
from compact_sample import compact,verify
from game_review import checkpoint_bytes
from lowflow_history import save_json
from prepare import GEN,ROOT,register_variants,sample_config
from prepare_island_review import build_calendar
from river_pool_site import SITE,STATIONS
from river_geology import DEEP_POINT


def dry_observers(run,dates,positions):
    tri=run.topo["triangles"][:,:3];xyz=run.topo["xyz"]
    center=xyz[tri].mean(1);xy=center[:,[0,2]]
    near=np.flatnonzero(np.min([np.linalg.norm(xy-pos,axis=1) for pos in positions],axis=0)<=200.)
    if not len(near):raise ValueError("调查点离开原生床面")
    pts=xyz[tri[near]];normal=np.cross(pts[:,1]-pts[:,0],pts[:,2]-pts[:,0])
    angle=run.flat["num"]["surface.slide_friction_deg"]
    dry=np.abs(normal[:,1])>=np.linalg.norm(normal,axis=1)*np.cos(np.deg2rad(angle))
    for day in dates:dry&=run.surface(run.read(day))["depth"][near].max(1)<=0.
    valid=near[dry];offsets=[]
    for pos in positions:
        distance=np.linalg.norm(xy[valid]-pos,axis=1)
        if not len(distance) or distance.min()>200.:raise ValueError("登记河段两百米内缺少共同干燥的缓岸")
        offsets.append((xy[valid[distance.argmin()]]-pos).tolist())
    return offsets


def publish(trial,native,profile,generator,out,run_id,label,upstream=False):
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(native))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import matches_manifest
    from skyisle_gen.web.water_replay import ReplayCache,trajectory_key,validate_state
    from skyisle_gen.web.water_view import WaterViews
    if Path(_core.__file__).resolve().parent!=native:raise ValueError("实际样板内核不符")
    native_file=Path(_core.__file__)
    base=trial/"groups/6068"
    config=(base/"watershed/config.tsv").read_bytes()
    if sample_config(profile).encode("utf8")!=config:
        # reach_flow_trial --fine changes exactly one survey resolution. Bind
        # the web climate and cache key to the same effective profile as the game.
        raw=profile.read_text("utf8")
        fine,changes=re.subn(r"(?m)^detail_refinement = 8\s*$","detail_refinement = 16",raw)
        if changes!=1:raise ValueError("给定调查配置与生成床面的配置不符")
        out.mkdir(parents=True,exist_ok=True)
        profile=out/"survey-profile.toml"
        profile.write_text(fine,"utf8")
        if sample_config(profile).encode("utf8")!=config:raise ValueError("细网格配置与已制包的床面不符")
    run=RiverRun(base,trial/"states");dates=(72,74,79,85,94)
    for day in dates:
        if run.read(day) is None:raise ValueError(f"第 {day} 天真实库存尚未就绪")
    review=json.loads((ROOT/"game/terrain_review/terrain_sample_points.json").read_bytes())
    slope_site=next(p for p in review["points"] if p["name"]=="直条水痕中段")
    positions=[SITE,DEEP_POINT,(slope_site["x"],slope_site["z"])]
    if upstream:positions.append(STATIONS["upstream"].point)
    bank,inner,slope,*other=dry_observers(run,dates,positions)
    station=dict(name="2 号主河调查点",x=SITE[0],z=SITE[1],span_m=180.,standing_offset_m=bank)
    deep=dict(name="同断面原深线",x=DEEP_POINT[0],z=DEEP_POINT[1],span_m=180.,standing_offset_m=inner)
    slope_site["standing_offset_m"]=slope
    replacements=[{k:slope_site[k] for k in ("name","x","z","standing_offset_m")}]
    extra=[station,deep]
    if upstream:
        x,z=positions[-1]
        extra.append(dict(name="上游两处浅滩之间",x=x,z=z,span_m=130.,standing_offset_m=other[0]))
    review["points"].extend(extra)
    out.mkdir(parents=True,exist_ok=True)
    for day in (85,94):
        package=out/f"native-day{day}/groups/6068"
        frame=run.read(day)
        source=out/f"state-{day}.bin"
        expected=checkpoint_bytes(run,frame,day,27000.)
        source.write_bytes(expected)
        if not (package/"world.json").is_file():
            subprocess.run([str(generator),"group","--config",str(base/"watershed/config.tsv"),"--seed","42",
                            "--node","6068","--watershed-island","1","--out",str(package),"--lod-layout",
                            str(ROOT/"game/planet/seed42/lods.bin"),"--previous-weather-year","1",
                            "--calendar-day",str(day+.3125),"--watershed-checkpoint",str(source)],cwd=ROOT,check=True)
        if (json.loads((package/"world.json").read_bytes())["hydro"]["watershed_calendar_day"]!=day+.3125 or
                any((package/"watershed"/n).read_bytes()!=(base/"watershed"/n).read_bytes() for n in ("bed-1.bin","weather.bin"))):
            raise ValueError("正式游戏入口重建的地形、天气或时刻不同")
        import zlib
        saved=(package/"watershed/state-1.bin").read_bytes()
        if saved[:56]!=expected[:56] or zlib.decompress(saved[56:])!=zlib.decompress(expected[56:]):
            raise ValueError("正式制包的地表、地下或步长与接受状态不同")
        destination=out/("source" if day==85 else "game")/"groups/6068"
        compact(package,destination)
        for folder in (package,destination):
            save_json(folder/"terrain_review.json",dict(node=6068,island=1,island_sha1=run.signature,
                                                       points=extra,standing=replacements))
        receipt=verify(package,destination)
        save_json(out/f"compact-day{day}.json",receipt)
    group=out/"source/groups/6068"
    planet=ROOT/"build/dry-season-6068/web/seed42-terrain-v6-history"
    known=json.loads((ROOT/"tools/water-view/sources.json").read_bytes())["runs"]["seed42"]
    if not matches_manifest(planet/"manifest.json",known):raise ValueError("所选行星与原始登记不符")
    stamp=json.loads((group/"stamp.json").read_bytes())
    register_variants(out,planet,[(run_id,group,profile,stamp,label)],review)
    entry=json.loads((out/"sources.json").read_bytes())["runs"][run_id]
    target=RiverRun(group,trial/"states")
    cache=ReplayCache(out/"views/replay-states")
    for directory,sec in ((run.cache/"midnight",0.),(run.cache/"after-opening",0.),(run.cache,27000.)):
        if not directory.is_dir():continue
        for f in sorted(directory.glob("day*.npz")):
            day=int(f.stem[3:])
            if sec==27000. and day not in dates:continue
            s=run.read(day,directory,sec)
            if s is None or "step" not in s:continue
            validate_state(s,target.topo["cell_count"],target.pipes)
            origin=(0,0.) if (day,sec)<(85,27000.) else (85,27000.)
            key=trajectory_key(target.folder,6068,1,entry["settings_sha256"],native_file,*origin)
            cache.save(key,day,sec,s)
    reference_days=build_calendar(out,cache,native_file,run_id=run_id,group=group,days=(14,28,42,56,70,79,88,91))
    web=WaterViews(out/"web",out/"sources.json",out/"views")
    for day,seconds in [*((d,27000.) for d in dates),*((d,0.) for d in reference_days)]:
        token=web.prepare(dict(run=run_id,node=6068,island=1,year=0,day=day,seconds=int(seconds)))
        result=web.status(token)
        while not isinstance(result,Path):
            if result["state"]=="error":raise RuntimeError(result["message"])
            time.sleep(.2);result=web.status(token)
        scene=json.loads(result.read_bytes())
        if scene["missing"] or (scene["day"],scene["seconds"])!=(day,seconds):raise ValueError("网页缺少指定时刻数据")
        if [v["name"] for v in scene["review_points"]]!=[v["name"] for v in review["points"]]:
            raise ValueError("网页测点与登记的原位、深线或上游测段不符")
        if seconds:
            save_json(out/f"reference-{day}.json",{k:scene[k] for k in ("run","node","island","day","seconds","review_points")})
        print("网页水情已就绪",day,seconds,token,flush=True)
    save_json(out/"review.json",dict(run=run_id,source=str(trial),native=str(native),stations=extra))


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for k in ("trial","native","profile","output"):p.add_argument("--"+k,type=Path,required=True)
    p.add_argument("--generator",type=Path,default=ROOT/"cmake-build-debug/zhouzhu_gen.exe")
    p.add_argument("--run",default="seed42-river-pool");p.add_argument("--label",default="自然主河深段试算")
    p.add_argument("--upstream-station",action="store_true",help="加入已登记的上游浅滩间测点，网页和游戏使用同一坐标")
    a=p.parse_args()
    if not a.output.resolve().is_relative_to(ROOT/"build"):p.error("验收包写入独立的 build 子目录")
    sys.path.insert(0,str(GEN))
    publish(a.trial.resolve(),a.native.resolve(),a.profile.resolve(),a.generator.resolve(),a.output.resolve(),a.run,a.label,a.upstream_station)
