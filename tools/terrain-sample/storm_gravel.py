"""在真实开局前后逐水力步积分原断面的砾石输沙能力。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np

from channel_sections import ValleySections
from channel_states import RiverRun
from lowflow_history import CAMERA,save_json
from prepare import GEN


def observe(run,output):
    cuts=ValleySections(run.topo,json.loads(CAMERA.read_bytes())).cuts
    faces,_,directions,_=cuts[23900]
    n=run.flat["num"]["hydro.reach_manning_n"]
    grain=run.flat["vec"]["hydro.reach_lith_grain_mm"][0]*.001
    gauge=dict(bedload_gauge_faces=faces.astype(np.int32),bedload_gauge_signs=directions.astype(np.int32),
               grain_m=grain,skin_fraction=min(1.,(grain**(1/6)/(21.1*n))**2))
    result=dict(grain_m=grain,bed=run.bed_sha,weather=run.weather_sha)
    # Day 85 at 07:30 is the package's actual initial condition. Check the
    # preceding storm hours against it before accumulating the remaining day.
    opening=run.published_state()
    if abs(run.checkpoint_day-85.3125)>1e-10:raise ValueError("源包时刻与暴雨调查开局不符")
    midnight=run.read(85,run.cache/"midnight",0.)
    if midnight is None:
        recent=run.read(79,run.cache/"midnight",0.)
        if recent is None:raise ValueError("缺少暴雨前的实际午夜库存")
        run.restore(recent)
        midnight=dict(run.solve(85,0.),day=85,seconds=0.)
    for name,initial,target,seconds in (("before",midnight,85,27000.),("after",opening,87,0.)):
        run.restore(initial)
        forcing=dict(run.forcing,**gauge,moment_day=target,moment_seconds=seconds)
        state=run.mesh.water(forcing,run.config,[],max_step_seconds=run.flat["num"]["local.max_water_step_s"])
        if (state["moment_day"],state["moment_seconds"])!=(target,seconds):raise ValueError("断面观测未到目标时刻")
        if name=="before":
            fields=("moment_volume","moment_flow","moment_stage")
            result["opening_bitwise"]={k:bool(np.array_equal(opening[k],state[k])) for k in fields}
            if not all(result["opening_bitwise"].values()):raise ValueError("暴雨前的观测未重现真实开局")
        result[name]=dict(days=state["bedload_gauge_days"].tolist(),rows=state["bedload_gauge_totals"],
                          residual_m3=state["residual"])
    save_json(output,result)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ("group","states","native","output"):parser.add_argument("--"+name,type=Path,required=True)
    args=parser.parse_args()
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(args.native.resolve()))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=args.native.resolve():raise ValueError("样板内核不符")
    observe(RiverRun(args.group,args.states),args.output)
