"""在旧河段实测的深水原位，量另一份源地形的自然蓄水空间。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np

from audit_shape import read_config
from channel_states import RiverRun,file_sha
from formation_figure import positive
from lowflow_history import save_json
from prepare import GEN
from river_pool_site import area


def register(group,states,inventory,day,body):
    """The full deep part of a surveyed pool bounds any narrower through-flow path."""
    run=RiverRun(group,states);frame=run.read(day)
    if frame is None or (inventory["bed"],inventory["weather"])!=(run.bed_sha,run.weather_sha):
        raise ValueError("主河清单与登记时刻或源包不符")
    surface=run.surface(frame);levels={};witness={}
    ids=np.flatnonzero(surface["body"]==body)
    for reach in inventory["days"][str(day)]:
        if reach["body"]!=body:continue
        value=reach["level_m"]
        parts=[]
        for t in ids:
            xyz=run.topo["xyz"][run.topo["triangles"][t,:3]]
            p=np.column_stack((xyz[:,0],xyz[:,2],surface["depth"][t]-value,surface["lakes"][body,3]-xyz[:,1]))
            p=positive(p,2)
            if len(p)>=3:p=positive(p,3)
            if len(p)>=3 and area(p)>0.:parts.append(p[:,:2])
        if not parts:raise ValueError("实测过流边缺少对应的深水面积")
        levels[str(value)]=[dict(area_m2=sum(map(area,parts)),polygons=[p.tolist() for p in parts])]
        witness[str(value)]=reach
    if not levels:raise ValueError("该小潭在所选日期没有通过深水过流检查")
    return dict(bed_sha256=run.bed_sha,weather_sha256=run.weather_sha,station=f"main-pool-{body}",
                days={str(day):{}},common=levels,witness=witness)


def intersection(subject,convex):
    # Keep subject's extra columns (including the local depth to the outlet).
    x,z=(convex-convex[0]).T
    orientation=np.sign(x@np.roll(z,-1)-z@np.roll(x,-1))
    for p,q in zip(convex,np.roll(convex,-1,axis=0)):
        dx,dz=q-p
        if dx==0 and dz==0:continue
        signed=orientation*(dx*(subject[:,1]-p[1])-dz*(subject[:,0]-p[0]))
        subject=positive(np.column_stack((subject,signed)),subject.shape[1])
        if len(subject)<3:return None
        subject=subject[:,:-1]
    return subject


def observe(group,site):
    from skyisle_gen.web.water_source import Archive,published_bed
    path=group/"watershed/bed-1.bin"
    signature=json.loads((group/"stamp.json").read_bytes())["run"]["island_sha1"]
    bed=published_bed(Archive(path,b"ZWB1",6068,signature),1,read_config(path.parent))
    mesh=bed.view_mesh();xyz=mesh["xyz"];tri=mesh["triangles"][:,:3];height=xyz[:,1]
    xz=xyz[:,[0,2]][tri];low=xz.min(1);high=xz.max(1)
    approximate=bed.routing()["filled"];exact=np.full(len(xyz),np.nan)
    result={}
    for key,regions in site["common"].items():
        if not regions:continue
        level=float(key);covered=retained=maximum=0.;resolution=[]
        for component in regions:
            for footprint in component["polygons"]:
                clip=np.asarray(footprint)
                selected=np.flatnonzero(((high>clip.min(0))&(low<clip.max(0))).all(1))
                for t in selected:
                    nodes=tri[t];base=nodes[height[nodes].argmin()]
                    poly=intersection(np.column_stack((xz[t],height[nodes])),clip)
                    if poly is None:continue
                    patch_area=area(poly)
                    if patch_area<=0.:continue
                    covered+=patch_area
                    length=np.linalg.norm(xz[t]-np.roll(xz[t],1,axis=0),axis=1).max()
                    resolution.append((float(length),patch_area))
                    # The routing surface is an upper bound. If the entire
                    # triangle holds less than 1 cm, this cannot change either
                    # the 3 m or 4 m test.
                    spill=approximate[base]
                    if spill-height[base]>.01:
                        if not np.isfinite(exact[base]):
                            depression=bed.depression_at(int(base));exact[base]=depression["spill_level_m"]
                            exact[depression["nodes"]]=exact[base]
                        spill=exact[base]
                    depth=spill-poly[:,2];maximum=max(maximum,float(depth.max()))
                    wet=positive(np.column_stack((poly[:,:2],depth-level)),2)
                    if len(wet)>=3:retained+=area(wet)
        original=sum(p["area_m2"] for p in regions)
        if not np.isclose(covered,original,atol=1e-4,rtol=1e-6):
            raise ValueError("原水带的面积未被对照床面完整覆盖")
        sizes,weights=np.asarray(sorted(resolution)).T
        median=float(sizes[np.searchsorted(np.cumsum(weights),covered/2)])
        result[key]=dict(original_wet_area_m2=original,overlapping_storage_m2=retained,
                         maximum_storage_depth_upper_m=maximum,mesh_edge_area_median_m=median)
    return dict(bed_sha256=file_sha(path),reference_bed_sha256=site["bed_sha256"],station=site["station"],
                observed_days=list(site["days"]),levels=result)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("native","group","output"):p.add_argument("--"+name,type=Path,required=True)
    mode=p.add_mutually_exclusive_group(required=True)
    mode.add_argument("--site",type=Path);mode.add_argument("--inventory",type=Path)
    p.add_argument("--states",type=Path);p.add_argument("--body",type=int);p.add_argument("--day",type=int,default=94)
    a=p.parse_args();sys.path.insert(0,str(GEN));import skyisle_gen
    skyisle_gen.__path__.insert(0,str(a.native.resolve()));from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=a.native.resolve():raise ValueError("样板核不符")
    if a.site:
        data=observe(a.group,json.loads(a.site.read_bytes()));print(data["levels"])
    else:
        if a.states is None or a.body is None:p.error("登记实测河潭需要原生时刻库存和该日小潭编号")
        data=register(a.group,a.states,json.loads(a.inventory.read_bytes()),a.day,a.body)
    save_json(a.output,data)
