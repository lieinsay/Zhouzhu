"""沿登记通路的原生平面轨迹读出岩层与覆土，并核对等效长度能否约束岩内路径。"""
import argparse
from pathlib import Path
import sys

import numpy as np

from audit_shape import read_config
from channel_states import RiverRun,file_sha
from lowflow_history import save_json
from prepare import GEN
from river_geology import layers


def shortest_under_roof(station,roof):
    # Lower convex envelope of the ceiling samples in distance/elevation space.
    # Piecewise-linear terrain between stations makes the whole chord admissible.
    hull=[]
    for i in range(len(roof)):
        while len(hull)>1:
            a,b=hull[-2:]
            if (roof[b]-roof[a])*(station[i]-station[b])<(roof[i]-roof[b])*(station[b]-station[a]):break
            hull.pop()
        hull.append(i)
    levels=np.interp(station,station[hull],roof[hull])
    length=float(np.hypot(np.diff(station),np.diff(levels)).sum())
    return levels,length


def observe(group,run):
    from skyisle_gen.web.water_source import Archive,published_bed
    folder=group/"watershed";path=folder/"bed-1.bin"
    mesh=published_bed(Archive(path,b"ZWB1",6068,run.signature),1,read_config(folder))
    data=mesh.state();nodes=data["nodes"];strat=data["strat"]
    route=(mesh.facet_routing() if run.flat["num"].get("local.facet_flow",0.) else mesh.routing())["receiver"]
    rows=[];covered=0
    for i,pipe in enumerate(run.pipes):
        if pipe.get("covered_flux_m_s",0)>0.:
            covered+=1;continue
        inlet,spring=pipe["inlet_node"],pipe["spring_node"]
        ids=[inlet];visited={inlet}
        while ids[-1]!=spring:
            nxt=int(route[ids[-1]])
            if nxt<0 or nxt in visited:raise ValueError("登记通路的地表路线无法到达原泉口")
            ids.append(nxt);visited.add(nxt)
        v=nodes[ids];xy=v[:,:2];surface=v[:,2]+v[:,3];steps=np.linalg.norm(np.diff(xy,axis=0),axis=1)
        distance=np.r_[0,np.cumsum(steps)]
        reference=float(np.hypot(steps,np.diff(surface)).sum())
        if not np.isclose(reference,pipe["mapped_length_m"],rtol=1e-10,atol=1e-7):
            raise ValueError("地表调查轨迹与原生等效长度不匹配")
        roof=v[:,2].copy();roof[0]=surface[0];roof[-1]=surface[-1]
        shortest,lower=shortest_under_roof(distance,roof)
        rows.append(dict(id=i,inlet=inlet,spring=spring,side_m=pipe["side_m"],surface_reference_m=reference,
            minimum_length_m=lower,interior_stations=len(v)-2,stations=[
            dict(distance_m=float(distance[j]),x=p[0],z=p[1],surface=p[2]+p[3],rock=p[2],soil=p[3],
                 skeleton=p[5],roof_bound_m=float(shortest[j]),layers=layers(p[2],p[4],p[5],strat))
            for j,p in enumerate(v)]))
    return dict(bed_sha256=file_sha(path),covered=covered,open=rows)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for k in ("group","native","output"):p.add_argument("--"+k,type=Path,required=True)
    a=p.parse_args();sys.path.insert(0,str(GEN));import skyisle_gen
    skyisle_gen.__path__.insert(0,str(a.native.resolve()));from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=a.native.resolve():raise ValueError("样板核不匹配")
    run=RiverRun(a.group,a.output.parent)
    result=observe(a.group,run);save_json(a.output,result)
    print("覆土蓄水记录",result["covered"],"独立落水口",len(result["open"]))
