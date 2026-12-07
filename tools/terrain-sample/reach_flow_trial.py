"""在同一座岛、同一场天气复算淹水区分流与泥沙落位。"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

import numpy as np

from channel_sections import ValleySections
from channel_states import RiverRun,file_sha
from game_review import checkpoint_bytes
from lowflow_history import CAMERA,save_json
from lowflow_reach import ReachSurvey,DEPTHS_M
from prepare import ROOT,GEN,sample_config
from section_velocity import section_velocity


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--native",type=Path,required=True)
    parser.add_argument("--profile",type=Path,default=GEN/"config/watershed_terrain_sample_v7.toml")
    parser.add_argument("--generator",type=Path,default=ROOT/"cmake-build-debug/zhouzhu_gen.exe")
    parser.add_argument("--fine",action="store_true")
    parser.add_argument("--bed-only",action="store_true")
    parser.add_argument("--days",nargs="+",type=int,default=[72,74,79,85,94])
    args=parser.parse_args()
    out=args.output.resolve();native=args.native.resolve()
    if not out.is_relative_to(ROOT/"build") or out==ROOT/"build":
        parser.error("试算请使用独立的 build 子目录")
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(native))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=native:raise ValueError("原生核与指定目录不符")
    variant=sample_config(args.profile)
    if args.fine:
        key="watershed.detail_refinement\t8.0"
        if variant.count(key)!=1:raise ValueError("找不到独立加密的基准配置")
        variant=variant.replace(key,"watershed.detail_refinement\t16.0")
    out.mkdir(parents=True,exist_ok=True)
    exe=args.generator.resolve()
    config=out/"config.tsv";group=out/"groups/6068"
    identity=dict(native=file_sha(Path(_core.__file__)),generator=file_sha(exe),profile=file_sha(args.profile),fine=args.fine)
    stamp=out/"input.json"
    if stamp.exists() and json.loads(stamp.read_bytes())!=identity:
        raise ValueError("已有试算使用其他内核或配置，请选新的输出目录")
    if not stamp.exists():save_json(stamp,identity)
    if not (group/"watershed/state-1.bin").is_file():
        config.write_bytes(variant.encode("utf8"))
        subprocess.run([str(exe),"group","--config",str(config),"--seed","42","--node","6068",
                        "--watershed-island","1","--out",str(group),"--lod-layout",str(ROOT/"game/planet/seed42/lods.bin"),
                        "--calendar-day","0","--previous-weather-year","1"],cwd=ROOT,check=True)
    if (group/"watershed/config.tsv").read_bytes()!=variant.encode("utf8"):
        raise ValueError("真实样板配置与试算不同")
    if args.bed_only:return
    run=RiverRun(group,out/"states")
    reference=ROOT/"build/dry-season-6068/groups/6068"
    from skyisle_gen.web.water_source import Archive,published_weather
    signature=json.loads((reference/"stamp.json").read_bytes())["run"]["island_sha1"]
    weather=published_weather(Archive(reference/"watershed/weather.bin",b"ZWW1",6068,signature))
    for name,values in weather.items():
        np.testing.assert_array_equal(run.forcing[name],values)
    sections=ValleySections(run.topo,json.loads(CAMERA.read_bytes()))
    reach=ReachSurvey(run.topo,sections,DEPTHS_M+(3.,4.))
    data=out/"sections.json"
    record=(json.loads(data.read_bytes()) if data.exists() else dict(bed=run.bed_sha,weather=run.weather_sha,days={}))
    if (record["bed"],record["weather"])!=(run.bed_sha,run.weather_sha):raise ValueError("源包发生变化")
    dates=sorted(set(args.days))
    if any(d<0 or d>=len(weather["reference_temp_c"]) for d in dates):raise ValueError("年内日期越界")
    requested=set(dates)
    if dates[-1]>85:dates=sorted({*dates,85})
    for day in dates:
        frame=run.read(day)
        if frame is None:
            if day<=85:
                run.midnight(day,run.cache/"midnight")
            else:
                # The published opening itself is a compulsory stop. Later
                # mornings branch from midnight without changing it.
                saved=run.read(85)
                if saved is None:raise RuntimeError("缺少真实开局库存")
                run.restore(saved)
                for stop in [*range(88,day,3),day]:
                    state=run.read(stop,run.cache/"after-opening",0.)
                    if state is None:
                        state=run.solve(stop,0.)
                        run.save(stop,state,run.cache/"after-opening")
                    run.restore(dict(state,day=stop))
            frame=run.solve(day,27000.)
            run.save(day,frame)
        if day in (85,94):
            packed=checkpoint_bytes(run,frame,day,27000.)
            path=out/f"source-day{day}.bin"
            tmp=path.with_suffix(".tmp");tmp.write_bytes(packed);os.replace(tmp,path)
        if day not in requested:continue
        surface=run.surface(frame)
        cross=sections.observe(surface,frame)
        water=reach.observe(surface["depth"],frame["moment_flow"],cross)
        for x,s in cross["sections"].items():
            water["sections"][x].update(velocity=section_velocity(s["profile"]),central_80_m=s["central_80_m"])
        water.update(wet_area_m2=cross["wet_m2"],rain_mm=weather["rain_mm"][day])
        record["days"][str(day)]=water
        save_json(data,record)
        print("真实时刻",day,"中段最深",round(water["sections"]["23900"]["max_depth_m"],4),
              "3米贯通",water["routes"]["3.0"],flush=True)


if __name__=="__main__":main()
