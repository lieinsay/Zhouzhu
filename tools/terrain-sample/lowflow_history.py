"""从同一 v6 游戏包重放枯水期。三种开局分别保留上一年的天气和实际水库库存。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

import numpy as np

from channel_sections import EASTINGS, ValleySections, Z_MAX, Z_MIN
from channel_states import RiverRun
from prepare import ROOT, GEN


MORNING = 27000.
SAMPLE = ROOT / "build/terrain-sample-v6"
CAMERA = ROOT / "docs/water-evidence/20261202-terrain-shapes/registration.json"


def load_sample(sample=SAMPLE):
    sys.path.insert(0, str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(sample/"native"))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent != (sample/"native").resolve():
        raise ValueError("当前进程载入的原生核与所选床面样板不匹配")
    run = RiverRun(sample/"groups/6068", sample/"channel-states/after")
    return run, ValleySections(run.topo,json.loads(CAMERA.read_bytes()))


def calendar(run, sample, prior_years):
    from skyisle_gen import _core
    from skyisle_gen.cli import _ctx_from_run
    from skyisle_gen.island.engine import inputs, planet_obj
    base = sample/"web/seed42-terrain-v6"
    ctx = _ctx_from_run(str(base))
    inp,planet = inputs(ctx,6068,{}),planet_obj(ctx)
    rim = json.loads((base/"islands/6068/island.json").read_bytes())["islands"][0]["rim_m"]
    years = []
    for year in range(-prior_years, 1):
        generated = _core.weather_year(inp,planet,run.config,rim,year)
        rain,temp = (np.asarray(generated["weather"][k]) for k in ("precip_mm","temp_c"))
        if year == 0:
            np.testing.assert_array_equal(rain,run.forcing["rain_mm"][:len(rain)])
            np.testing.assert_array_equal(temp,run.forcing["temp_c"][:len(temp)])
            np.testing.assert_array_equal(generated["daily"]["temp_c"],run.forcing["reference_temp_c"])
        years.append((rain,temp))
    return {k:np.concatenate(series) for k,series in zip(("rain_mm","temp_c"),zip(*years),strict=True)}


def physical_cells(topo):
    tri = topo["triangles"]
    xy = topo["xyz"][:,(0,2)][tri[:,:3]]
    u,v = xy[:,1]-xy[:,0],xy[:,2]-xy[:,0]
    areas = .5*abs(u[:,0]*v[:,1]-u[:,1]*v[:,0])
    owner = tri[:,3]
    cell_area = np.bincount(owner,areas)
    centers = np.column_stack([np.bincount(owner,areas*xy[:,:,k].mean(axis=1))/cell_area for k in (0,1)])
    x,z = centers.T
    inside = (x>min(EASTINGS)) & (x<max(EASTINGS)) & (z>Z_MIN) & (z<Z_MAX)
    np.testing.assert_allclose(cell_area[inside].sum(), (max(EASTINGS)-min(EASTINGS))*(Z_MAX-Z_MIN), rtol=1e-12)
    return cell_area, centers, inside


def measured_springs(topo, result, centers, inside, duration):
    # Native edges go from a surface cell to a store and from that store to
    # its mapped spring. Each source's 24 h transfer is integrated by the solver.
    n = len(centers)
    edges = zip(result["ground_from"],result["ground_to"],result["mean_ground_transfer_m3s"],strict=True)
    recharge,returns = {},{}
    for a,b,q in edges:
        if 0 <= a < n and inside[a] and b >= n and q > 0:
            recharge[int(b)] = recharge.get(int(b),0.) + float(q)*duration
        elif a >= n and 0 <= b < n:
            returns[int(a)] = (int(b),float(q)*duration)
    rim = set(topo["faces"][topo["faces"][:,1]<0,0])
    out = []
    for store,local in sorted(recharge.items()):
        cell,release = returns[store]
        borders = np.flatnonzero((topo["faces"][:,0] == cell) & (topo["faces"][:,1] < 0))
        out.append(dict(store=store,cell=cell,xz_m=centers[cell].tolist(),local_recharge_m3=local,
                        store_release_m3=release,island_exit_m3=float(result["mean_transfer_m3s"][borders].sum()*duration)))
    return dict(receivers=out, mapped_stores=len(returns),
                rim_release_m3=sum(q for cell,q in returns.values() if cell in rim),
                all_release_m3=sum(q for cell,q in returns.values()))


def save_arrays(path, **arrays):
    with tempfile.NamedTemporaryFile(dir=path.parent,delete=False) as stream:
        pending = Path(stream.name)
    try:
        with pending.open("wb") as output:
            np.savez_compressed(output,**arrays)
        os.replace(pending,path)
    finally:
        pending.unlink(missing_ok=True)


def save_json(path, value):
    with tempfile.NamedTemporaryFile(dir=path.parent,mode="w",encoding="utf-8",delete=False) as stream:
        pending = Path(stream.name)
    try:
        pending.write_text(json.dumps(value,ensure_ascii=False,separators=(",",":"),allow_nan=False)+"\n","utf-8")
        os.replace(pending,path)
    finally:
        pending.unlink(missing_ok=True)


def daily_inflow(intervals, last_day):
    """Rejoin accepted sub-day intervals at midnight, conserving the native gross exchanges."""
    fields=("input","evap","seep","surface_in","surface_out","ground_in","ground_out")
    days={}
    for row in sorted(intervals,key=lambda r:r["interval_start_day"]):
        start=row["interval_start_day"]
        end=row["calendar_day"]+row["seconds"]/row["day_seconds"]
        previous=np.zeros(7); stock=row["ground"]["initial"]
        for current in row["daily_region"]:
            day=int(np.floor(start+1e-12)); stop=min(day+1.,end)
            if stop<=start:continue
            amounts=np.asarray(current[1:])
            d=days.setdefault(day,dict(coverage=0.,initial=stock,totals=np.zeros(7)))
            d["coverage"]+=stop-start;d["totals"]+=amounts-previous;d["final"]=current[0]
            start,previous,stock=stop,amounts,current[0]
        if abs(start-end)>1e-8:raise ValueError("整岛回放记录有时段缺失")
    result=[]
    for day in range(49,last_day+1):
        d=days[day]
        if abs(d["coverage"]-1.)>1e-8:raise ValueError("逐日水账不足或超过 24 小时")
        result.append(dict(day=day,initial=d["initial"],final=d["final"],**dict(zip(fields,d["totals"].tolist(),strict=True))))
    return result


def replay(sample, dest, mode, last, daily, lead=None):
    run,survey = load_sample(sample)
    prior = int(mode != "empty")
    weather = calendar(run,sample,prior)
    year_days = len(run.forcing["reference_temp_c"])
    offset = prior*year_days
    if lead is None:
        lead = offset if mode == "full" else 0
    if lead < 0 or lead > offset or (mode != "full" and lead):
        raise ValueError("地表预运行天数超出已登记的前一年天气")
    cell_area,centers,inside = physical_cells(run.topo)
    # This run supplies its own signed-year prefix. A published history must
    # not be counted again when replaying the same meteorological days.
    for key in ("antecedent_rain_mm","antecedent_temp_c"):
        run.forcing.pop(key,None)
    run.forcing.update(**weather, start_day=offset-lead,audit_cells=np.flatnonzero(inside).tolist(),audit_daily=True)
    identity = hashlib.sha256()
    identity.update(json.dumps([run.bed_sha,run.weather_sha,mode,lead]).encode())
    for data in weather.values():
        identity.update(np.ascontiguousarray(data,dtype="<f8").tobytes())
    from skyisle_gen import _core
    from channel_states import file_sha
    kernel_sha = file_sha(Path(_core.__file__))
    identity.update(kernel_sha.encode())
    key = identity.hexdigest()
    dest.mkdir(parents=True,exist_ok=True)
    path = dest/"restart.npz"
    if path.exists():
        with np.load(path,allow_pickle=False) as data:
            if str(data["identity"]) != key:
                raise ValueError("检查点与所选天气、地形或开局条件不符")
            run.restore(data)
    secs = run.forcing["day_seconds"]
    start = int(run.forcing["start_day"])*secs + run.forcing.get("start_seconds",0.)
    targets = [(d,0.) for d in range(offset-lead+28,offset+1,28)]
    dates = {0,40,48,60,72,73,74,79,80,85,94}
    if daily:
        dates.update(range(48,last+1))
    targets.extend((offset+d,MORNING) for d in sorted(dates) if d <= last)
    summary_path = dest/"days.json"
    rows = json.loads(summary_path.read_bytes()) if summary_path.exists() else {}
    from lowflow_reach import ReachSurvey
    reach = ReachSurvey(run.topo,survey)
    for day,seconds in targets:
        end = day*secs+seconds
        if end <= start:
            continue
        run.forcing.update(moment_day=day,moment_seconds=seconds)
        accepted = {}
        def capture(d,hi,vol,active,step,lo,t):
            if abs(d*secs+t-end) < 1e-6:
                accepted.update(active=active.copy(),step=step)
        result = run.mesh.water(run.forcing,run.config,[],max_step_seconds=run.flat["num"]["local.max_water_step_s"],day_frame=capture)
        if (result["moment_day"],result["moment_seconds"]) != (day,seconds) or accepted.get("step",0) <= 0:
            raise ValueError("回放未到达登记时刻")
        if not np.isclose(result["modeled_area_m2"],cell_area.sum(),rtol=1e-12):
            raise ValueError("观测须覆盖整岛及相联的地下通路")
        pipes = result["finite_pipes"]
        patches = [p.get("final_patch_m3",[]) for p in pipes]
        frame = {k:result[k] for k in ("moment_volume","moment_stage","moment_low","moment_flow")}
        state = dict(**frame,**accepted,day=day,seconds=seconds,identity=key,
                     ends=np.asarray([[p["inlet_node"],p["spring_node"]] for p in pipes],dtype=int).reshape(-1,2),
                     stocks=np.asarray([p["final_m3"] for p in pipes]),
                     offsets=np.r_[0,np.cumsum(list(map(len,patches)))].astype(int),
                     patches=np.concatenate([np.asarray(a) for a in patches]) if patches else np.array([]))
        row = dict(calendar_day=day-offset,seconds=seconds,day_seconds=secs,interval_start_day=start/secs-offset,
                   initial_condition=mode,physical_lead_days=lead,bed_sha256=run.bed_sha,weather_sha256=run.weather_sha,
                   identity=key,kernel_sha256=kernel_sha,island_area_m2=result["modeled_area_m2"],area_m2=cell_area[inside].sum(),
                   ground={k:float(v) for k,v in result["region_audit"].items() if isinstance(v,(int,float))},
                   daily_region=np.asarray(result["region_audit"]["daily_cumulative"]).tolist())
        if day>=offset:
            surface = run.surface(frame)
            observed = survey.observe(surface,frame)
            row["reach"] = reach.observe(surface["depth"],frame["moment_flow"],observed)
            row["wet_area_1cm_m2"] = observed["wet_m2"]["0.01"]
            row["springs"] = measured_springs(run.topo,result,centers,inside,end-start)
            if day-offset in (48,60,72,74,79,85,94):
                save_arrays(dest/f"day{day-offset}.npz",**frame,bed_id=run.bed_sha,weather_id=run.weather_sha,
                            day=day-offset,seconds=seconds,identity=key)
        rows[f"{day-offset}:{int(seconds)}"] = row
        save_json(summary_path,rows)
        save_arrays(path,**state)
        if mode=="full" and ((day==offset and seconds==0.) or (day==offset+72 and seconds==MORNING)):
            save_arrays(dest/f"day{day-offset}-full-state.npz",**state)
        run.restore(state)
        start=end
        print(mode,day-offset,seconds,flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sample",type=Path,default=SAMPLE)
    ap.add_argument("--output",type=Path,required=True)
    ap.add_argument("--mode",choices=("empty","weather","full"),required=True)
    ap.add_argument("--last",type=int,default=85)
    ap.add_argument("--daily",action="store_true")
    ap.add_argument("--lead-days",type=int,help="使用上年度末的多少天重放实际地表及地下库存")
    args = ap.parse_args()
    replay(args.sample.resolve(),args.output.resolve(),args.mode,args.last,args.daily,args.lead_days)
