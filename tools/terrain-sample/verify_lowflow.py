"""从两份游戏用天气包复查同一河段，并登记各自的连续湿宽、实际交换和原机位图。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np

from channel_states import file_sha, RiverRun
from channel_sections import ValleySections
from lowflow_history import CAMERA, MORNING, SAMPLE, calendar, daily_inflow, load_sample, measured_springs, physical_cells, save_json
from lowflow_reach import ReachSurvey
from prepare import GEN, ROOT


WORK = ROOT/"build/dry-season-6068"
OUT = ROOT/"tools/terrain-view/evidence/lowflow"
DATES = (69,70,71,72,73,74,79,85,94)
MAP_DAYS = (72,79,85)


def measure(which, archive, dates, output, scratch, package=None):
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(WORK/"native"))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=(WORK/"native").resolve() or getattr(_core,"watershed_weather_archive_version",1)<2:
        raise ValueError("原位验证需要此轮编译的前期天气原生核")
    kernel_sha=file_sha(Path(_core.__file__))
    from skyisle_gen.web.water_source import Archive,published_weather
    from shore_maps import ShoreMaps
    from verify_shores import CENTER
    reference = SAMPLE/"groups/6068"
    group = package or (WORK/"groups/6068" if which=="land" and archive is None else reference)
    run = RiverRun(group,scratch/"states"/which/kernel_sha)
    if archive:
        # A complete weather archive from the same CLI can be measured before
        # its storm checkpoint is finished. Never reuse the cold checkpoint.
        packet = Archive(archive,b"ZWW1",6068,run.signature)
        run.forcing.update(published_weather(packet))
        run.weather_sha = file_sha(archive)
        run.checkpoint_day = -1
    if run.bed_sha != file_sha(reference/"watershed/bed-1.bin"):
        raise ValueError("原位枯期对照的成熟床面不一致")
    original = published_weather(Archive(reference/"watershed/weather.bin",b"ZWW1",6068,run.signature))
    for key,value in original.items():
        np.testing.assert_array_equal(run.forcing[key],value)
    previous = calendar(run,SAMPLE,1)
    year = len(run.forcing["reference_temp_c"])
    history = run.forcing.get("antecedent_rain_mm",[])
    if which=="land":
        for key in ("rain_mm","temp_c"):
            np.testing.assert_array_equal(run.forcing["antecedent_"+key],previous[key][:year])
    elif len(history):
        raise ValueError("空开局对照含有前期天气")
    camera = json.loads(CAMERA.read_bytes())
    cross = ValleySections(run.topo,camera)
    reach = ReachSurvey(run.topo,cross)
    areas,centers,inside = physical_cells(run.topo)
    rain = np.asarray(original["rain_mm"])
    observation = dict(bed_sha256=run.bed_sha,weather_sha256=run.weather_sha,kernel_sha256=kernel_sha,
                       calendar_days_per_year=year,previous_days=len(history),previous_rain_mm=sum(history),
                       area_m2=float(areas[inside].sum()),island_area_m2=float(areas.sum()),
                   sampling="midnight_branches",days={},rain_mm=rain[:year].tolist(),seconds=MORNING)
    target = scratch/(which+".json")
    if target.is_file():
        prior=json.loads(target.read_bytes())
        if (prior["bed_sha256"]==run.bed_sha and prior["weather_sha256"]==run.weather_sha and
                prior.get("kernel_sha256")==kernel_sha and prior.get("sampling")==observation["sampling"]):
            observation["days"].update(prior["days"])
    output.mkdir(parents=True,exist_ok=True)
    for day,frame in run.days(dates,independent_mornings=True):
        surface=run.surface(frame)
        observed=cross.observe(surface,frame)
        row=reach.observe(surface["depth"],frame["moment_flow"],observed)
        row.update(rain_mm=float(rain[day]),days_without_rain=0,
                   wet_area_1cm_m2=observed["wet_m2"]["0.01"])
        for mm in rain[day::-1]:
            if mm>0:break
            row["days_without_rain"]+=1
        if day in (72,79):
            if "step" not in frame:
                raise ValueError("缺少原时刻的完整地表与地下续算状态")
            run.restore(dict(frame,day=day))
            forcing=dict(run.forcing,audit_cells=np.flatnonzero(inside).tolist(),moment_day=day+1,moment_seconds=MORNING)
            day_result=run.mesh.water(forcing,run.config,[],max_step_seconds=run.flat["num"]["local.max_water_step_s"])
            if (day_result["moment_day"],day_result["moment_seconds"])!=(day+1,MORNING):
                raise ValueError("24 小时流量记录提前终止")
            audit=day_result["region_audit"]
            row["budget"]={k:float(audit[k]) for k in ("initial","final","input","surface_in","surface_out",
                                                        "ground_in","ground_out","seep","evap","residual")}
            if abs(audit["residual"])>1e-6 or not np.isclose(day_result["modeled_area_m2"],areas.sum(),rtol=1e-12):
                raise ValueError("水量不闭合或整岛边界不完整")
            row["springs"]=measured_springs(run.topo,day_result,centers,inside,forcing["day_seconds"])
            np.testing.assert_allclose(sum(p["local_recharge_m3"] for p in row["springs"]["receivers"]),
                                       row["budget"]["ground_out"],rtol=1e-10,atol=1e-7)
        if day in MAP_DAYS:
            name=f"{which}-{day}"
            ShoreMaps(output,name,camera,CENTER).add(0,run.topo,surface,views=("frame",),layers=("water",))
            image=output/(name+"-frame-water.png")
            row["map_sha256"]=file_sha(image)
        observation["days"][str(day)]=row
        save_json(target,observation)
        print(which,day,row["sections"]["23900"],row["routes"]["0.01"],flush=True)


def attach_refinement(record,scratch,output):
    path=scratch/"fine-day72.json"
    if not path.is_file():return
    item=json.loads(path.read_bytes())
    candidate=record["land"]
    finer=SAMPLE/"fine/groups/6068/watershed/bed-1.bin"
    if (item["day"]!=72 or item["seconds"]!=MORNING or item["weather_sha256"]!=candidate["weather_sha256"] or
            item["kernel_sha256"]!=candidate["kernel_sha256"] or item["bed_sha256"]!=file_sha(finer) or
            item["map_sha256"]!=file_sha(output/"fine-72-frame-water.png")):
        raise ValueError("加密床面的水情与原样板天气或观测时刻不符")
    if "deep_point" in item:
        from shore_maps import ShoreMaps
        camera=json.loads(CAMERA.read_bytes());x0,y0,x1,y1=camera["rect"]
        p=item["deep_point"];xz=[p["x_m"],p["z_m"]]
        projection=ShoreMaps(output,"",camera,np.asarray(xz))
        for side in (p["coarse"],p["fine"]):
            h=side["bed_m"] if side["stage_m"] is None else side["stage_m"]
            side["screen_fraction"]=(projection.screen(np.array([[xz[0],h,xz[1]]]),False)[0]/[x1-x0,y1-y0]).tolist()
    record["independent_fine"]=item


def physical_receipt(folder,run,cross,reach,reference,year_days,output):
    rows=json.loads((folder/"days.json").read_bytes())
    row=rows["72:27000"]
    from skyisle_gen import _core
    kernel=file_sha(Path(_core.__file__))
    mode=row["initial_condition"]
    if (not (mode=="full" or (mode=="weather" and row["physical_lead_days"]==0)) or
            row["calendar_day"]!=72 or row["seconds"]!=MORNING or row["bed_sha256"]!=run.bed_sha or
            row["weather_sha256"]!=reference["weather_sha256"] or row.get("kernel_sha256")!=kernel or
            not np.isclose(row["island_area_m2"],reference["island_area_m2"],rtol=1e-12)):
        raise ValueError("前期地表及地下库存观测与整岛原机位不符")
    with np.load(folder/"day72.npz",allow_pickle=False) as state:
        if (str(state["bed_id"])!=run.bed_sha or str(state["weather_id"])!=row["weather_sha256"]
                or int(state["day"])!=72 or float(state["seconds"])!=MORNING):
            raise ValueError("前期回放的完整时刻帧与登记不符")
        frame={k:state[k] for k in ("moment_volume","moment_stage","moment_flow")}
    surface=run.surface(frame)
    measured=reach.observe(surface["depth"],frame["moment_flow"],cross.observe(surface,frame))
    if measured["routes"]!=row["reach"]["routes"]:raise ValueError("前期回放的湿带连通与登记不符")
    for x,s in measured["sections"].items():
        old=row["reach"]["sections"][x]
        np.testing.assert_allclose([s["east_m3s"],s["west_m3s"]],[old["east_m3s"],old["west_m3s"]],rtol=1e-12)
    trial=dict(lead_days=row["physical_lead_days"],identity=row["identity"],reach=measured)
    opening=rows.get("85:27000")
    if opening and "wet_area_1cm_m2" in opening:
        if opening["identity"]!=row["identity"] or (opening["calendar_day"],opening["seconds"])!=(85,MORNING):
            raise ValueError("开局观察与同一前史试算不符")
        s=opening["reach"]["sections"]["23900"]
        trial["opening"]=dict(day=85,seconds=MORNING,wet_area_1cm_m2=opening["wet_area_1cm_m2"],net_m3s=s["east_m3s"]-s["west_m3s"])
    tomorrow=rows.get("73:27000")
    if tomorrow and tomorrow["interval_start_day"]==72+MORNING/run.forcing["day_seconds"]:
        budget=tomorrow["ground"]
        if tomorrow["identity"]!=row["identity"] or abs(budget["residual"])>1e-6:
            raise ValueError("隔日水账与前期库存不符")
        trial["next_day_budget"]={k:budget[k] for k in ("initial","final","input","surface_in","surface_out","ground_in","ground_out","evap","seep","residual")}
    if trial["lead_days"]==year_days:
        from shore_maps import ShoreMaps
        from verify_shores import CENTER
        ShoreMaps(output,"year-72",json.loads(CAMERA.read_bytes()),CENTER).add(0,run.topo,surface,views=("frame",),layers=("water",))
        trial["map_sha256"]=file_sha(output/"year-72-frame-water.png")
    return trial


def assemble(output,scratch,physical,daily_pair,dates):
    record={k:json.loads((scratch/(k+".json")).read_bytes()) for k in ("empty","land")}
    a,b=record["empty"],record["land"]
    if a["bed_sha256"]!=b["bed_sha256"] or a["seconds"]!=b["seconds"]:
        raise ValueError("两组对照的测量时刻、天气或床面不匹配")
    selected=set(map(str,dates))
    paired=set(a["days"]).intersection(b["days"])
    if not set(map(str,MAP_DAYS)).issubset(selected) or not selected.issubset(paired):
        raise ValueError("所选历日缺少配对实测或原位对照图")
    for row in (a,b):
        row["days"]={str(d):row["days"][str(d)] for d in sorted(set(dates))}
        if row.get("sampling")!="midnight_branches":
            raise ValueError("正式对照需要使用从游戏源时间取出的早晨观测")
    for kind in ("empty","land"):
        group=(SAMPLE if kind=="empty" else WORK)/"groups/6068"
        folder=group/"watershed";row=record[kind]
        if row["weather_sha256"]!=file_sha(folder/"weather.bin") or row["bed_sha256"]!=file_sha(folder/"bed-1.bin"):
            raise ValueError("水情包不匹配，无法登记对照")
        for day in MAP_DAYS:
            image=output/f"{kind}-{day}-frame-water.png"
            if kind=="empty" and not image.is_file():
                image=ROOT/f"tools/terrain-view/evidence/channel/after-{day}-frame-water.png"
            if file_sha(image)!=row["days"][str(day)]["map_sha256"]:raise ValueError("原机位图与登记的实测帧不符")
        row.update(generator=json.loads((group/"stamp.json").read_bytes())["generator"]["commit"],
                   checkpoint_sha256=file_sha(folder/"state-1.bin"),weather_bytes=(folder/"weather.bin").stat().st_size,
                   package_bytes=sum(p.stat().st_size for p in group.rglob("*") if p.is_file()))
    first=WORK/"first-solve/6068/watershed"
    if first.is_dir():
        witness={k:file_sha(first/k) for k in ("bed-1.bin","weather.bin","state-1.bin")}
        if list(witness.values())!=[b["bed_sha256"],b["weather_sha256"],b["checkpoint_sha256"]]:
            raise ValueError("连续积分留下的检查点与独立重建的床面、天气及库存不符")
        record["checkpoint_reproduction_sha256"]=witness
    views=scratch/"three-d.json"
    if views.is_file():
        witness=json.loads(views.read_bytes())
        if (witness["bed_sha256"]!=b["bed_sha256"] or witness["weather_sha256"]!=b["weather_sha256"]
                or witness["kernel_sha256"]!=b["kernel_sha256"]):
            raise ValueError("三维同源校验与本次采样不符")
        record["three_d"]=witness
    shared=min(len(a["rain_mm"]),len(b["rain_mm"]))
    if shared<=max(map(int,a["days"])) or a["rain_mm"][:shared]!=b["rain_mm"][:shared]:
        raise ValueError("观测日期的天气记录没有逐日对齐")
    for row in (a,b):
        row["rain_mm"]=row["rain_mm"][:max(map(int,a["days"]))+1]
    run,cross=load_sample()
    reach=ReachSurvey(run.topo,cross)
    continuous=scratch/"dry-daily.json"
    if daily_pair:
        series=dict(bed_sha256=a["bed_sha256"],weather_sha256=a["weather_sha256"],days=list(range(49,74)),identities={})
        for key,mode,folder in zip(("empty","land"),("empty","weather"),daily_pair,strict=True):
            rows=list(json.loads((folder/"days.json").read_bytes()).values())
            ids={r["identity"] for r in rows}
            if len(ids)!=1 or any(r["bed_sha256"]!=a["bed_sha256"] or r["weather_sha256"]!=a["weather_sha256"] or
                                 r["initial_condition"]!=mode or r["physical_lead_days"] for r in rows):
                raise ValueError("连续枯期需要配对的同源开局试算")
            series[key]=daily_inflow(rows,73)
            series["identities"][key]=ids.pop()
        save_json(continuous,series)
    if continuous.is_file():
        series=json.loads(continuous.read_bytes())
        if series["bed_sha256"]!=a["bed_sha256"] or series["weather_sha256"]!=a["weather_sha256"] or series["days"]!=list(range(49,74)):
            raise ValueError("连续枯期水账与源包和日期不符")
        for key in ("empty","land"):
            if [r["day"] for r in series[key]]!=series["days"]:raise ValueError("连续枯期水账有缺日")
            for r in series[key]:
                remainder=r["initial"]+r["input"]+r["surface_in"]+r["ground_in"]-r["surface_out"]-r["ground_out"]-r["evap"]-r["seep"]-r["final"]
                if a["rain_mm"][r["day"]]!=0. or abs(remainder)>1e-5:raise ValueError("无雨期逐日水账不闭合")
        record["dry_daily"]=series
    control=scratch/"small-island.json"
    if control.is_file():
        item=json.loads(control.read_bytes())
        bed=ROOT/f"game/planet/seed42/groups/6068/watershed/bed-{item['island']}.bin"
        if (item["day"]!=72 or item["seconds"]!=MORNING or item["bed_sha256"]!=file_sha(bed)
                or item["weather_sha256"]!=file_sha(bed.parent/"weather.bin") or item["history_weather_sha256"]!=b["weather_sha256"]):
            raise ValueError("副岛控制样本与源包不符")
        record["small_island"]=item
    attach_refinement(record,scratch,output)
    record["physical_history"]=[physical_receipt(folder,run,cross,reach,a,b["calendar_days_per_year"],output) for folder in physical]
    record["physical_history"].sort(key=lambda r:r["lead_days"])
    # World Z and camera-space coordinates are linear along each source edge.
    # Divide by camera depth only after locating the measured wet endpoint.
    camera=json.loads(CAMERA.read_bytes())
    yaw,pitch=camera["yaw"],camera["pitch"]
    s,c=np.sin(yaw),np.cos(yaw);t,v=np.sin(pitch),np.cos(pitch)
    axes=np.array([[c,0.,-s],[-s*t,v,-c*t],[-s*v,-t,-c*v]])
    x0,y0,x1,y1=camera["rect"]
    focal=(y1-y0)*.5/np.tan(np.radians(camera["vertical_fov_degrees"]*.5))
    record["projected_cuts"]={}
    for x,(faces,_,_,_) in cross.cuts.items():
        ids=np.unique(run.topo["faces"][faces,2:])
        pts=run.topo["xyz"][ids]
        pts=pts[np.argsort(pts[:,2])]
        u,v,d=((pts-camera["eye"])@axes.T).T
        if np.any(d<=0):raise ValueError("跨谷线经过相机背面")
        record["projected_cuts"][str(x)]=np.column_stack((pts[:,2],focal*u/(x1-x0),-focal*v/(y1-y0),d)).tolist()
    from skyisle_gen.web.water_source import Archive,published_bed
    bed=published_bed(Archive(run.folder/"bed-1.bin",b"ZWB1",6068,run.signature),1,run.flat)
    weather=calendar(run,SAMPLE,3)
    year=len(run.forcing["reference_temp_c"])
    record["island_land_response_day72"]=[]
    for years in range(4):
        chronological=dict(run.forcing,**{k:v[(3-years)*year:].tolist() for k,v in weather.items()})
        factors=bed.forming_daily_factors(chronological,run.config)
        record["island_land_response_day72"].append(dict(previous_years=years,relative_to_annual_daily=float(factors[years*year+72])))
    record.update(camera_sha256=file_sha(CAMERA),cut_eastings_m=[23800,23900,24000],z_bounds_m=[-33000,-31800],
                  dates=sorted(map(int,a["days"])),map_days=list(MAP_DAYS))
    save_json(output/"report.json",record)


if __name__=="__main__":
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("case",choices=("empty","land","assemble"))
    ap.add_argument("--weather",type=Path,help="已独立写完的候选天气归档")
    ap.add_argument("--group",type=Path,help="独立生成的完整游戏岛群包")
    ap.add_argument("--days",type=int,nargs="+",default=DATES)
    ap.add_argument("--output",type=Path,default=OUT)
    ap.add_argument("--scratch",type=Path,default=WORK/"source-observations")
    ap.add_argument("--physical",type=Path,action="append",default=[],help="整岛水力预运行输出目录，可登记多个预运行时长")
    ap.add_argument("--daily-pair",type=Path,nargs=2,metavar=("EMPTY","WEATHER"),help="从两份整岛回放重建连续零降水期的逐日水账")
    args=ap.parse_args()
    args.scratch.mkdir(parents=True,exist_ok=True)
    if args.case=="assemble":assemble(args.output,args.scratch,args.physical,args.daily_pair,args.days)
    else:measure(args.case,args.weather,args.days,args.output,args.scratch,args.group)
