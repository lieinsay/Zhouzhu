"""汇总同机位样板的可复核读数，保留每份证据对应的床面和天气指纹。"""
import argparse
import json
from pathlib import Path
import re

import numpy as np

from channel_states import file_sha
from lowflow_history import save_json


def read(path):
    return json.loads(path.read_bytes())


def measured_sites(case):
    result={}
    for key in ("site","upstream","lower"):
        if key not in case:continue
        site=case[key]
        def dimensions(wet):
            fields=("x_span_m","width_quartiles_m","area_m2","site_distance_m","cell_count","mesh_edge_p50_m")
            return {level:[{k:p[k] for k in fields} for p in parts[:1]] for level,parts in wet.items()}
        result[key]=dict(point=site["site_xz"],inlet=site["entry"],outlet=site["exit"],
                         common=dimensions(site["common"]),dates={day:dict(
            with_two_open_channels=dimensions(record["levels"]),water_alone=dimensions(record["water_only"]),
            east_m3s=record["gates"]["gate_east_m3s"]) for day,record in site["days"].items()})
    return result


def incision(work):
    cases={}
    for grid,refinement in (("12m",8),("6m",16)):
        for variant in ("pool","receiver"):
            name=f"{variant}-{grid}";folder=work/("incision-"+name)
            stem=f"2-{refinement}-0-"
            before,after=(np.fromfile(folder/(stem+n+".bin"),"<f8") for n in ("weather","incision"))
            params=np.fromfile(folder/(stem+"incision.request"),"<f8")
            if not np.allclose(before[1:3],[38000,-20625]) or not np.array_equal(before[:3],after[:3]):
                raise ValueError("下切观测不在同一岩土柱")
            expected=file_sha(work/name/"groups/6068/watershed/bed-1.bin")
            candidates=list((work/("logged-"+name)).rglob("bed-1.bin"))
            if len(candidates)!=1 or file_sha(candidates[0])!=expected:raise ValueError("单柱观测改变了原生床面")
            cases[name]=dict(bed_sha256=expected,receiver_start_m=params[1],receiver_end_m=params[2],
                             route_m=params[3],runoff_m3_year=params[4],years=params[8],
                             rock_before_m=before[3],rock_after_m=after[3],rock_cut_m=before[3]-after[3])
    return dict(xz=[38000,-20625],cases=cases)


def outlet(work):
    records={}
    for name,source,level in (("pool-6m","pool6",16),("pool-3m","pool3",32)):
        geo=read(work/"review"/f"terrain-sample-{source}-geology.json")
        duplicate=work/("logged-spill-"+name)/"groups/6068/watershed/bed-1.bin"
        if file_sha(duplicate)!=geo["bed_sha256"]:raise ValueError("溢口观测改变了已登记的床面")
        stages={}
        folder=work/("spill-"+name)
        for epoch in range(2):
            rows={}
            for stage in ("initial","earlycreep","weather","incision","bankwork","basin_fill","lakefill","latecreep","repose"):
                path=folder/f"2-{level}-{epoch}-{stage}.bin"
                row=np.fromfile(path,"<f8")
                if not np.allclose(row[1:3],[37912.5,-20612.5]):raise ValueError("溢口岩土柱坐标不一致")
                rows[stage]=dict(rock_m=row[3],soil_m=row[4],alluvium_m=row[5])
            stages[epoch]=rows
        point=geo["sections"]["upstream"]["point"]
        records[name]=dict(bed_sha256=geo["bed_sha256"],point_bed_m=point["bed_m"],point_rock_m=point["rock_m"],
                           point_escape_level_m=point["spill_m"],point_retention_depth_m=point["storage_depth_m"],
                           rock_only_spill_m=point["rock_only_spill_m"],
                           retained_above_bed_without_loose_barriers_m=point["retention_above_present_bed_without_cover_m"],
                           spill_exits=point["spill_exits"],stages_at_original_sill=stages)
    for source in ("paired6","paired3","both6","both3"):
        geo=read(work/"review"/f"terrain-sample-{source}-geology.json")
        info=geo["sections"]["upstream"]
        records[source]=dict(bed_sha256=geo["bed_sha256"],point_bed_m=info["point"]["bed_m"],
            point_retention_depth_m=info["point"]["storage_depth_m"],original_sill_bed_m=info["original_sill"]["bed_m"],
            original_sill_rock_m=info["original_sill"]["rock_m"],original_sill_soil_m=info["original_sill"]["soil_m"])
        if source in ("both6","both3"):
            label,level=("both-6m",16) if source=="both6" else ("both-3m",32)
            duplicate=work/("logged-spill-"+label)/"groups/6068/watershed/bed-1.bin"
            if file_sha(duplicate)!=geo["bed_sha256"]:raise ValueError("交替搬运观测改变了已登记床面")
            series=[]
            for epoch in range(2):
                for interval,suffix in ((1,""),(2,"-2")):
                    row={}
                    for stage in ("initial","incision","lakefill","latecreep","repose"):
                        data=np.fromfile(work/("spill-"+label)/f"2-{level}-{epoch}-{stage}{suffix}.bin","<f8")
                        if not np.allclose(data[1:3],[37912.5,-20612.5]):raise ValueError("小段出口记录与实测鞍点不符")
                        row[stage]=dict(rock_m=data[3],soil_m=data[4])
                    series.append(dict(epoch=epoch+1,interval=interval,stages=row))
            if abs(series[-1]["stages"]["repose"]["soil_m"]-records[source]["original_sill_soil_m"])>1e-6:
                raise ValueError("最后一个小段与制包的出口覆土不同")
            records[source]["stages_at_original_sill"]=series
    return dict(point=[37868.33,-20606.25],original_sill=[37912.5,-20612.5],cases=records)


def game_observations(work):
    out={}
    for name,folder,log in (("coarse","playable-verified","river-game94-8.log"),
                            ("fine","review-fine-island","fine-game94-9.log"),
                            ("receiver","review-receiver-island","receiver-game94-9.log"),
                            ("revised","review-coupled-island","revised-game94-9.log")):
        raw=(work/log).read_text("utf8")
        if "TERRAIN_SAMPLE_RESULT errors=0" not in raw or "ERROR:" in raw:raise ValueError("游戏验收失败")
        seen=[json.loads(s) for s in re.findall(r"TERRAIN_SAMPLE_POINT (\{[^\r\n]+\})",raw)]
        reference=read(work/folder/"reference-94.json")["review_points"]
        if [p["name"] for p in reference]!=[p["name"] for p in seen]:raise ValueError("网页和游戏调查点不一致")
        errors={key:max(abs(source[field]-point[result]) for source,point in zip(reference,seen,strict=True))
                for key,field,result in (("bed_m","bed_m","bed"),("depth_m","depth_m","depth"),("collision_m","bed_m","collision"))}
        if max(errors.values())>.002:raise ValueError("游戏与网页的同一测点读数超过 2 毫米容差")
        out[name]=dict(group=read(work/folder/"compact-day94.json"),max_differences=errors,points=seen)
    return out


def collect(work):
    review=read(work/"review/report.json");cases={}
    for case in review["cases"]:
        by_day={}
        for day,date in case["days"].items():
            section=date["sections"]["23900"];v=section["velocity"]["east"]
            by_day[day]=dict(depth_m=section["max_depth_m"],q_m3s=v["joined_q_m3s"],
                             area_m2=v["shared_area_m2"],mean_velocity_m_s=v["normal_velocity_m_s"])
            if "rim_surface_out_m3s" in date["island"]:
                by_day[day]["island_surface_out_m3s"]=date["island"]["rim_surface_out_m3s"]
        cases[case["source"]]=dict(label=case["label"],bed_sha256=case["bed_sha256"],weather_sha256=case["weather_sha256"],
            original_bank=case["bed"],original_section=by_day,river_pools=measured_sites(case))
        if "main_pools" in case:
            cases[case["source"]]["main_pools"]=case["main_pools"]
        if "main_rock_storage" in case.get("geology",{}):
            cases[case["source"]]["rock_controls_on_main_axes"]=case["geology"]["main_rock_storage"]
    storm=read(work/"storm-gravel.json")
    intervals=[row for key in ("before","after") for row in storm[key]["rows"]]
    if not all(storm["opening_bitwise"].values()) or sum(row[0] for row in intervals)!=172800.:
        raise ValueError("暴雨砾石观测缺少实际时段")
    delta=read(work/"delta/groups/6068/stamp.json")["direct_formation"][0]
    solid=read(work/"solid-A.json")
    column={path:entry["point"] for path,entry in solid.items()}
    http=read(work/"verified-http.json")
    timing={name:{field:r[field] for field in ("stations","exact_cached_s","year37_s","analogue")} for name,r in http.items()}
    timing["seed42-river-revised"]["dates"]=http["seed42-river-revised"]["dates"]
    return dict(seed=42,node=6068,island=1,seconds=27000,camera_sha256=review["cases"][0]["camera_sha256"],web=timing,
        independent_storage_checks=review.get("footprint_checks",[]),
        identical_weather_payload_sha256=review["cases"][0]["weather_payload_sha256"],cases=cases,
        incision=incision(work),outlet=outlet(work),storm_gravel=dict(bed_sha256=storm["bed"],weather_sha256=storm["weather"],
            grain_m=storm["grain_m"],days=[85,86],seconds=sum(row[0] for row in intervals),
            signed_water_m3=sum(row[1] for row in intervals),east_solid_m3=sum(row[2] for row in intervals),
            west_solid_m3=sum(row[3] for row in intervals),opening_bitwise=storm["opening_bitwise"]),
        sediment=dict(original_column_xz=[23900,-32312.5],actual_columns=column,delta={k:delta[k] for k in
            ("delta_basin_updates","delta_inlet_groups","delta_retained_solid_m3","solid_residual_m3")}),
        game=game_observations(work))


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--work",type=Path,required=True);p.add_argument("--output",type=Path,required=True)
    args=p.parse_args();save_json(args.output,collect(args.work))
