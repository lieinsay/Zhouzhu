"""按已登记面积选择同群最小副岛，用同一天气检验枯水补给在另一套地形上的表现。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np

from channel_states import file_sha
from lowflow_history import MORNING, SAMPLE, save_json
from prepare import GEN, ROOT


def measure(archive,output,native):
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(native))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=native.resolve() or getattr(_core,"watershed_weather_archive_version",1)<2:
        raise ValueError("副岛复核的水文核与所选路径不匹配")
    from skyisle_gen.web.water_source import Archive,published_bed,published_weather
    from audit_shape import read_config
    group=ROOT/"game/planet/seed42/groups/6068"
    world=json.loads((group/"world.json").read_bytes())
    ids=world["hydro"]["watershed_source_islands"]
    chosen=min((s for s in world["islands"] if not s["main"] and s["id"] in ids),
               key=lambda s:(s["area_km2"],s["id"]))
    island=chosen["id"]
    folder=group/"watershed"
    signature=json.loads((group/"stamp.json").read_bytes())["run"]["island_sha1"]
    witness=json.loads((SAMPLE/"groups/6068/stamp.json").read_bytes())["run"]["island_sha1"]
    cold=published_weather(Archive(folder/"weather.bin",b"ZWW1",6068,signature))
    warm=published_weather(Archive(archive,b"ZWW1",6068,witness))
    for k,v in cold.items():np.testing.assert_array_equal(warm[k],v)
    out=dict(island=island,area_km2=chosen["area_km2"],bed_sha256=file_sha(folder/f"bed-{island}.bin"),
             weather_sha256=file_sha(folder/"weather.bin"),history_weather_sha256=file_sha(archive),
             source="已发布剧情群，按面积选最小的副岛",day=72,seconds=MORNING,measurements={})
    flat=read_config(folder)
    bed=published_bed(Archive(folder/f"bed-{island}.bin",b"ZWB1",6068,signature),island,flat)
    cfg=_core.make_config(flat); local=flat["num"]
    passages=bed.map_passages(cfg,local["local.specific_yield"],local["local.ground_speed_m_s"])
    mesh=bed.hydraulic_mesh(passages["portal_nodes"]);topo=mesh.view_mesh()
    rim=topo["faces"][:,1]<0
    for key,weather in (("empty",cold),("land",warm)):
        forcing=dict(**weather,evaluation_start_day=0,end_at_moment=True,moment_day=72,moment_seconds=MORNING,
                     seep_m_day=flat["vec"]["local.seep_m_day"],finite_pipes=passages["pipes"],resolve_surface=False,source_passages=True)
        r=mesh.water(forcing,cfg,[],max_step_seconds=local["local.max_water_step_s"])
        if (r["moment_day"],r["moment_seconds"])!=(72,MORNING) or not np.isclose(r["full_domain_area_m2"],r["modeled_area_m2"]):
            raise ValueError("副岛未完整回放到观测时刻")
        out["measurements"][key]=dict(rim_surface_out_m3s=float(np.maximum(0,r["moment_flow"][rim]).sum()),
                                      surface_stock_m3=float(r["moment_volume"].sum()),
                                      mapped_passages=len(passages["pipes"]),budget_residual_m3=r["residual"])
        if abs(r["residual"]) > max(1e-6,r["input"]*1e-9):
            raise ValueError("副岛地表和地下的总账未闭合")
    save_json(output,out)
    print(island,out["measurements"],flush=True)


if __name__=="__main__":
    work=ROOT/"build/dry-season-6068"
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--weather",type=Path,default=work/"groups/6068/watershed/weather.bin")
    ap.add_argument("--output",type=Path,default=work/"verified-observations/small-island.json")
    ap.add_argument("--native",type=Path,default=work/"native")
    opt=ap.parse_args()
    opt.output.parent.mkdir(parents=True,exist_ok=True)
    measure(opt.weather,opt.output,opt.native)
