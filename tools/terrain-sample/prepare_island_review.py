"""为整岛验收准备枯水、开局暴雨和退水的真实三维水情。"""
import argparse
import json
import os
from pathlib import Path
import sys
import tempfile
import time

import numpy as np

from channel_states import RiverRun
from prepare import ROOT, GEN


WORK = ROOT/"build/dry-season-6068"
RUN = "seed42-terrain-v6-history"
DATES = (72,85,94)

def build_calendar(work, cache, native, *, run_id=RUN, group=None, days=(14,28,42,56,69,79,88,91)):
    from skyisle_gen.cli import _ctx_from_run
    from skyisle_gen.web.water_calendar import reference_file,history_signature,weather_and_response
    from skyisle_gen.web.water_source import published_frame
    from skyisle_gen.web.water_replay import trajectory_key,file_identity
    catalog = json.loads((work/"sources.json").read_bytes())
    settings = catalog["runs"][run_id]["settings_sha256"]
    group = group or work/"groups/6068"
    run = RiverRun(group,work/"source-observations/states/land"/file_identity(native))
    ctx = _ctx_from_run(str(work/"web"/run_id))
    rim = json.loads((group/"world.json").read_bytes())["hydro"]["watershed_weather_rim_m"]
    _, response = weather_and_response(ctx,6068,run.mesh,run.config,run.forcing,rim,0)
    count = len(run.forcing["reference_temp_c"])
    path = reference_file({"root":work},run_id,6068,1)
    path.parent.mkdir(parents=True,exist_ok=True)
    source = trajectory_key(run.folder,6068,1,settings,native,0,0.)
    index = dict(version=2,source=source,references=[],review_days=[
        dict(day=72,label="枯水"),dict(day=85,label="暴雨"),dict(day=94,label="退水")])
    with tempfile.TemporaryDirectory(dir=path.parent) as temp:
        for day in days:
            origin = (0,0.) if day < run.checkpoint_day else (int(run.checkpoint_day),
                (run.checkpoint_day%1)*run.forcing["day_seconds"])
            key = trajectory_key(run.folder,6068,1,settings,native,*origin)
            state = cache.find(key,(day,0.),(day,0.),run.topo["cell_count"],run.pipes)
            if state is None:
                published_frame(run.folder,run.signature,run.flat,6068,1,day,0.,print,None,
                                replay_cache=cache,settings_id=settings)
                state = cache.find(key,(day,0.),(day,0.),run.topo["cell_count"],run.pipes)
            if state is None:
                raise ValueError(f"缺少第 {day} 天完整午夜库存")
            filename = Path(temp)/"reference.npz"
            np.savez_compressed(filename,day=day,seconds=0.,**state[2])
            sha = file_identity(filename)
            os.replace(filename,path.parent/f"day-{day}-{sha}.npz")
            index["references"].append(dict(day=day,sha256=sha,response=history_signature(response,count+day).tolist(),
                                            surface_m3=float(state[2]["moment_volume"].sum())))
        tmp = Path(temp)/"index.json"
        tmp.write_text(json.dumps(index,indent=2)+"\n","utf8")
        if not path.exists() or path.read_bytes()!=tmp.read_bytes():
            os.replace(tmp,path)
        measured=ROOT/"tools/terrain-view/evidence/lowflow/island-water.json"
        if measured.is_file():
            survey=json.loads(measured.read_bytes())
            if (survey["bed"],survey["weather"],survey["native"])==(run.bed_sha,run.weather_sha,file_identity(native)):
                tmp.write_text(json.dumps(dict(source=source,days=survey["days"]),separators=(",",":")),"utf8")
                os.replace(tmp,path.parent/"survey.json")
    print("已准备历日估算参考库存",path,flush=True)
    return [r["day"] for r in index["references"]]


def seed_observations(work, cache, native):
    from skyisle_gen.web.water_replay import file_identity,trajectory_key,validate_state
    folder=work/"groups/6068"
    report=ROOT/"tools/terrain-view/evidence/lowflow/report.json"
    observed=work/"source-observations"
    if not (observed/"land.json").is_file() or not report.is_file():return 0
    case=json.loads((observed/"land.json").read_bytes())
    recipe=json.loads(report.read_bytes())["land"]
    kernel=file_identity(native)
    settings=json.loads((work/"sources.json").read_bytes())["runs"][RUN]["settings_sha256"]
    if (case.get("sampling")!="midnight_branches" or recipe["kernel_sha256"]!=kernel or
            case["kernel_sha256"]!=kernel or any(recipe[k]!=file_identity(folder/"watershed"/f)
            for k,f in (("bed_sha256","bed-1.bin"),("weather_sha256","weather.bin"),("checkpoint_sha256","state-1.bin"))) or
            any(recipe[k]!=case[k] for k in ("bed_sha256","weather_sha256"))):
        return 0
    run=RiverRun(folder,observed/"states/land"/kernel)
    origin_key=trajectory_key(run.folder,6068,1,settings,native,0,0.)
    opening=run.checkpoint_day
    imported=0
    for directory,seconds in ((run.cache/"midnight",0.),(run.cache,27000.)):
        for path in sorted(directory.glob("day*.npz")):
            number=path.stem.removeprefix("day")
            if not number.isdecimal():continue
            day=int(number)
            if day+seconds/run.forcing["day_seconds"]>=opening:continue
            if cache.find(origin_key,(day,seconds),(day,seconds),run.topo["cell_count"],run.pipes) is not None:
                continue
            state=run.read(day,directory,seconds)
            if state is None or "step" not in state:continue
            validate_state(state,run.topo["cell_count"],run.pipes)
            cache.save(origin_key,day,seconds,state)
            imported+=1
    return imported


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sample",type=Path,default=WORK)
    ap.add_argument("--days",type=int,nargs="+",default=DATES)
    ap.add_argument("--seed-only",action="store_true")
    ap.add_argument("--game",action="store_true",help="准备第 94 天 07:30 的游戏样板")
    ap.add_argument("--play",action="store_true",help="进入同一份第 94 天游戏样板")
    ap.add_argument("--calendar",action="store_true",help="从八个真实午夜库存建立跨年历日估算样本")
    args=ap.parse_args();work=args.sample.resolve()
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(work/"native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_view import WaterViews
    from skyisle_gen.web.water_replay import ReplayCache
    native=Path(_core.__file__).resolve()
    if native.parent!=work/"native":raise RuntimeError("载入的原生核与样板不符")
    cache=ReplayCache(work/"views"/"replay-states")
    if args.game or args.play:
        from game_review import prepare_game,play
        group=prepare_game(work,cache,native)
        print("游戏样板",group,flush=True)
        if args.play:play(group)
        return
    print("登记可复用的原生水量状态",seed_observations(work,cache,native),flush=True)
    if args.seed_only:return
    web=WaterViews(work/"web",work/"sources.json",work/"views")
    days = build_calendar(work,cache,native) if args.calendar else args.days
    seconds = 0 if args.calendar else 27000
    for day in days:
        start=time.perf_counter()
        token=web.prepare(dict(run=RUN,node=6068,island=1,year=0,day=day,seconds=seconds))
        status=web.status(token);last=None
        while not isinstance(status,Path):
            if status["state"]=="error":raise RuntimeError(status["message"])
            if last!=status["message"]:
                last=status["message"];print(day,last,flush=True)
            time.sleep(.25);status=web.status(token)
        scene=json.loads(status.read_bytes())
        if scene["missing"] or (scene["day"],scene["seconds"])!=(day,seconds):
            raise ValueError("整岛水情未完整到达验收时刻")
        print(f"第 {day} 天全岛已就绪 {token}，用时 {time.perf_counter()-start:.3f} 秒",flush=True)


if __name__=="__main__":main()
