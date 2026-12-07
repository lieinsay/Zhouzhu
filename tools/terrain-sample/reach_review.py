"""从正式床面与原生天气回放导出原机位和整岛的主槽验收数据。"""
import argparse
import json
from pathlib import Path
import re
import sys

import numpy as np

from channel_sections import ValleySections
from channel_states import RiverRun,file_sha
from lowflow_history import CAMERA,save_json
from lowflow_reach import ReachSurvey,DEPTHS_M
from prepare import GEN,ROOT
from section_velocity import section_velocity
from shore_maps import ShoreMaps
from survey_island_water import measure
from verify_shores import CENTER,Bed


def measure_bed(group, camera):
    yaw=camera["yaw"];c,s=np.cos(yaw),np.sin(yaw)
    axes=np.array([[c,-s],[-s,-c]])
    bed=Bed(group,axes)
    with np.load(ROOT/"tools/terrain-view/evidence/channel/inherited-bank.npz",allow_pickle=False) as data:
        positions=(data["xz_m"]-CENTER)@axes
    edges=np.array([bed.interp(positions[:,0]+offset,positions[:,1]) for offset in (-3.125,0.,3.125)])
    return dict(stations=len(positions),upper_bank_departure_m=float(np.sqrt(np.mean((edges[1]-(edges[0]+edges[2])*.5)**2))),
                window_relief_m=bed.meta["window_relief_m"],bed_bytes=bed.meta["bed_bytes"])


def export_case(group, states, output, label, source, days):
    group=group.resolve();output.mkdir(parents=True,exist_ok=True)
    run=RiverRun(group,states)
    camera=json.loads(CAMERA.read_bytes())
    cuts=ValleySections(run.topo,camera)
    reach=ReachSurvey(run.topo,cuts,DEPTHS_M+(3.,4.))
    result=dict(label=label,source=source,node=6068,island=1,seconds=27000,bed_sha256=run.bed_sha,
                weather_sha256=run.weather_sha,weather_payload_sha256=run.weather_payload,
                camera_sha256=file_sha(CAMERA),bed=measure_bed(group,camera),days={},assets={})
    for day in days:
        frame=run.read(day)
        if frame is None:
            raise ValueError(f"缺少第 {day} 天 07:30 的同源实际水情")
        surface=run.surface(frame)
        observed=cuts.observe(surface,frame)
        row=reach.observe(surface["depth"],frame["moment_flow"],observed)
        for x,section in observed["sections"].items():
            row["sections"][x].update(velocity=section_velocity(section["profile"]),central_80_m=section["central_80_m"],
                                       profile=section["profile"])
        island=measure(run,frame,water=surface,levels=(.01,1.,3.,4.))
        rim=run.topo["faces"][:,1]<0
        flux=frame["moment_flow"][rim]
        island["rim_surface_out_m3s"]=float(np.maximum(flux,0.).sum())
        island["rim_surface_in_m3s"]=float(np.maximum(-flux,0.).sum())
        row.update(wet_area_m2=observed["wet_m2"],rain_mm=run.forcing["rain_mm"][day],island=island)
        prefix=f"{source}-{day}"
        ShoreMaps(output,prefix,camera,CENTER).add(0,run.topo,surface,layers=("ground","water","classes"))
        for tag in ("frame","bank"):
            for layer in ("ground","water","classes"):
                name=f"{prefix}-{tag}-{layer}.png"
                result["assets"][name]=file_sha(output/name)
        result["days"][str(day)]=row
        print(label,day,"已量取三处断面与两条主河",flush=True)
    save_json(output/(source+".json"),result)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--group",type=Path)
    p.add_argument("--states",type=Path)
    p.add_argument("--native",type=Path)
    p.add_argument("--output",type=Path,required=True)
    p.add_argument("--source")
    p.add_argument("--label")
    p.add_argument("--assemble",nargs="+",help="按顺序组装原样板和对照方案，首项为原样板")
    p.add_argument("--links",type=Path,help="同一床面已发布的本机三维调查点链接")
    p.add_argument("--services",type=Path,help="从已制备的本机整岛水情与第 94 天游戏包核对三维链接")
    p.add_argument("--days",type=int,nargs="+",default=[72,79,85,94])
    a=p.parse_args()
    if a.assemble:
        if len(a.assemble)<2 or len(set(a.assemble))!=len(a.assemble):p.error("主槽对照需要不同的原样板和试算")
        cases=[]
        links=json.loads(a.links.read_bytes()) if a.links else {}
        findings={}
        inventories={}
        if a.services:
            recipe=json.loads(a.services.read_bytes())
            findings=recipe.get("findings",{})
            work=ROOT/recipe["work"]
            inventories={sid:work/(Path(groups).parent.name+"-all-main.json") for sid,groups in recipe["groups"].items()}
            inventories["terrain-sample-v6-history"]=work/"reference-all-main.json"
            for entry in recipe["water"].values():
                name=entry["source"]
                if name not in a.assemble:continue
                pkg=ROOT/recipe["work"]/entry["package"]
                if not (pkg/"review.json").is_file():continue
                registry=json.loads((pkg/"sources.json").read_bytes())["runs"][entry["run"]]
                native=pkg/"native-day94/groups/6068"
                source=(pkg/registry["groups"]/"6068").resolve()
                if (file_sha(source/"watershed/bed-1.bin")!=file_sha(pkg/"game/groups/6068/watershed/bed-1.bin") or
                        file_sha(native/"watershed/weather.bin")!=file_sha(source/"watershed/weather.bin")):
                    raise ValueError("三维水文与同一候选的游戏源包不符")
                from river_pool_site import STATIONS
                positions=[(p["x"],p["z"]) for p in registry["review"]["points"]]
                upstream=STATIONS["upstream"].point
                links[name]=dict(bed_sha256=file_sha(native/"watershed/bed-1.bin"),
                    url=f"http://127.0.0.1:{entry['port']}/water.html?run={entry['run']}&node=6068&island=1&year=0&day=94&seconds=27000&station=8",
                    upstream_station=positions.index(upstream)+1 if upstream in positions else None)
        for name in a.assemble:
            if not re.fullmatch("[a-z0-9-]+",name):p.error("试算名称无效")
            case=json.loads((a.output/(name+".json")).read_bytes())
            if case["source"]!=name:raise ValueError("证据文件与登记名称不同")
            if name in findings:case["finding"]=findings[name]
            survey=inventories.get(name)
            if survey and survey.is_file():
                inventory=json.loads(survey.read_bytes())
                if inventory["bed"]!=case["bed_sha256"] or inventory["weather"]!=case["weather_sha256"]:
                    raise ValueError("主河调查与所选源包不符")
                case["main_pools"]=inventory["days"]
            if name in links:
                from urllib.parse import urlparse
                link=links[name]
                if urlparse(link["url"]).hostname not in ("127.0.0.1","localhost") or link["bed_sha256"]!=case["bed_sha256"]:
                    raise ValueError("三维调查点与同机位床面不符")
                case["pool_web"]=link["url"]
                if link.get("upstream_station"):case["upstream_station"]=link["upstream_station"]
            for suffix,key in (("pool","site"),("upstream","upstream"),("lower","lower")):
                local=a.output/(name+"-"+suffix+".json")
                if local.is_file():
                    pool=json.loads(local.read_bytes())
                    if any(pool[k]!=case[k] for k in ("bed_sha256","weather_sha256")):raise ValueError("河潭调查与原机位源不符")
                    if pool.get("station","original")!=("original" if key=="site" else key):raise ValueError("深水测点错位")
                    case[key]=pool;case["assets"].update(pool["assets"])
            for key in ("geology","underground"):
                file=a.output/(name+"-"+key+".json")
                if file.is_file():
                    observation=json.loads(file.read_bytes())
                    if observation["bed_sha256"]!=case["bed_sha256"]:raise ValueError("地下调查与床面不符")
                    case[key]=observation
            for f,sha in case["assets"].items():
                if not re.fullmatch(r"[a-z0-9-]+\.png",f) or file_sha(a.output/f)!=sha:
                    raise ValueError("画面与登记指纹不同")
            if cases and any(case[k]!=cases[0][k] for k in ("node","island","camera_sha256","seconds","weather_payload_sha256")):
                raise ValueError("对照的岛号、相机、时刻或当地天气不同")
            cases.append(case)
        checks=[]
        if a.services:
            published={c["source"]:c["bed_sha256"] for c in cases}
            for study in recipe.get("footprints",[]):
                if study["source"] not in published:continue
                rows=[]
                for label,trial,file in study["runs"]:
                    if not (work/file).is_file():continue
                    result=json.loads((work/file).read_bytes())
                    bed_path=work/trial/"groups/6068/watershed/bed-1.bin"
                    if result["bed_sha256"]!=file_sha(bed_path) or result["reference_bed_sha256"]!=published[study["source"]]:
                        raise ValueError("原位蓄水空间复测的基准或新床面不符")
                    rows.append(dict(label=label,**result))
                if rows:checks.append(dict(label=study["label"],source=study["source"],windows_m=study["windows_m"],runs=rows))
        save_json(a.output/"report.json",dict(cases=cases,footprint_checks=checks))
        return
    if not (a.group and a.states and a.native and a.source and a.label):
        p.error("导出单个方案需要源包、库存、内核、名称和标签")
    if not re.fullmatch("[a-z0-9-]+",a.source):p.error("数据源名称需要小写字母、数字或连字符")
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(a.native.resolve()))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=a.native.resolve():raise ValueError("验收原生核与指定目录不同")
    export_case(a.group,a.states,a.output,a.label,a.source,a.days)


if __name__=="__main__":main()
