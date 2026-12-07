"""追踪两处主要出口与原断面的实测流量，复查同一位置能否保持连贯深水。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np

from channel_sections import ValleySections
from channel_states import RiverRun
from deep_reach import MainRiverSurvey
from lowflow_history import CAMERA,save_json
from prepare import GEN
from through_flow_paths import FlowPaths,common_path,deep_segments


def summary(segments):
    result={}
    for name,group in (("river_pool",[s for s in segments if s["river_pool"]]),
                       ("large_lake",[s for s in segments if s["large_lake"]]),
                       ("unconfirmed",[s for s in segments if not s["river_pool"] and not s["large_lake"]])):
        result[name]=dict(count=len(group),longest=group[0] if group else None)
    return result


def survey(run,days):
    frames={d:run.read(d) for d in days}
    if any(f is None for f in frames.values()):raise ValueError("缺少对应日期的精确水力帧")
    surfaces={d:run.surface(f) for d,f in frames.items()}
    initial=surfaces[days[0]]
    paths=FlowPaths(run.topo,initial)
    fixed=MainRiverSurvey(run.topo,initial)
    anchors=paths.anchors(frames.values())
    cuts=ValleySections(run.topo,json.loads(CAMERA.read_bytes()))
    ids=cuts.cuts[23900][0]
    typical=np.median([np.abs(f["moment_flow"][ids]) for f in frames.values()],axis=0)
    anchors["original"]=int(ids[typical.argmax()])
    record=dict(bed_sha256=run.bed_sha,weather_sha256=run.weather_sha,dates=days,anchors=anchors,days={},common={})
    for d,frame in frames.items():
        row=dict(bed_axis=fixed.observe(surfaces[d]),flow_paths={})
        for site,anchor in anchors.items():
            actual=paths.along(anchor,surfaces[d],frame)
            totals={str(z):summary(deep_segments(actual,z)) for z in (3.,4.)}
            row["flow_paths"][site]=dict(gaps=actual["gaps"],controls=actual["water_faces"],levels=totals,
                                         anchor_q_m3s=float(abs(frame["moment_flow"][anchor])))
            other=[(surfaces[k],f) for k,f in frames.items() if k!=d]
            shared=common_path(actual,other)
            record["common"][f"{d}-{site}"]={str(z):summary(deep_segments(shared,z)) for z in (3.,4.)}
        record["days"][str(d)]=row
    return record


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for k in ("group","states","native","output"):p.add_argument("--"+k,type=Path,required=True)
    p.add_argument("--days",type=int,nargs="+",default=[72,79,85,94])
    a=p.parse_args()
    sys.path.insert(0,str(GEN));import skyisle_gen
    skyisle_gen.__path__.insert(0,str(a.native.resolve()));from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=a.native.resolve():raise ValueError("样板原生核不匹配")
    run=RiverRun(a.group,a.states)
    report=survey(run,list(dict.fromkeys(a.days)))
    for d,row in report["days"].items():
        print(d,{key:[round((val["levels"][z]["river_pool"]["longest"] or {"end_to_end_m":0})["end_to_end_m"],2)
                     for z in ("3.0","4.0")] for key,val in row["flow_paths"].items()},flush=True)
    for z in ("3.0","4.0"):
        candidates=[(v[z]["river_pool"]["longest"],key) for key,v in report["common"].items() if v[z]["river_pool"]["longest"]]
        best=max(candidates,key=lambda item:item[0]["end_to_end_m"],default=None)
        print("同址共同水深",z, (best[1],best[0]["end_to_end_m"],best[0]["min_face_flow_m3s"]) if best else None,flush=True)
    save_json(a.output,report)


if __name__=="__main__":main()
