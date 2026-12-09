"""从样板实际高水期登记河心与岸边曲线，在独立目录生成网页床面。"""
import argparse
from copy import copy
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from channel_states import RiverRun,file_sha
from lowflow_history import save_json
from prepare import ROOT,GEN


BASE=ROOT/"build/reach-review-6068/both-6m"
WORK=ROOT/"build/curve-shore-6068"
DAYS=(72,74,79,85,94)
RIVER_BOX=(23790.,-32495.,24100.,-32160.)
ORIGIN=(23950.,-32350.)
KINDS=("地形河心","河岸","湖岸","洼地岸","其他湿边")


def load_core(directory):
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(directory.resolve()))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=directory.resolve():raise ValueError("网页样板内核不符")
    return _core


def survey(run,core,tolerance,ribbons=True):
    frame=run.read(85)
    if frame is None:raise ValueError("缺少真实开局第 85 天 07:30 水情")
    surface=run.surface(frame)
    lakes=run.mesh.retained_lakes(frame["moment_stage"],frame["moment_volume"],frame["moment_flow"])
    candidates=[l for l in lakes if l["area_m2"]>=surface["lake_area_m2"] and l["spill_m"]-l["bottom_m"]>=1.]
    lake=min(candidates,key=lambda l:(l["x"]-ORIGIN[0])**2+(l["z"]-ORIGIN[1])**2)
    x0,x1,z0,z1=lake["bounds"];margin=100.
    windows=[RIVER_BOX,(x0-margin,z0-margin,x1+margin,z1+margin)]
    tri=run.topo["triangles"][:,:3]
    spill=surface["spill"][:,None];ground=run.topo["xyz"][:,1][tri]
    retained=(surface["body"]>=0)&(np.max(surface["depth"],axis=1)>0)&(spill[:,0]-ground.min(1)>run.flat["num"]["surface.lake_tol_m"])
    sills=tri[retained[:,None]&np.isfinite(spill)&(np.abs(ground-spill)<1e-8)]
    portals=[p[key] for p in run.pipes for key in ("inlet_node","spring_node") if p[key]>=0]
    anchors=np.unique(np.r_[sills,np.asarray(portals,dtype=np.int32)]).tolist()
    # Register the closest independently supported exposure on an actual
    # wet/dry edge, including minor water. Do not identify a joint from colour.
    xyz=run.topo["xyz"];wet=np.zeros(len(xyz),dtype=np.uint8);fixed=np.zeros_like(wet);fixed[anchors]=1
    cuts=[];d=surface["depth"]
    for j,k in ((0,1),(1,2),(2,0)):
        select=((d[:,j]>0)!=(d[:,k]>0))&(surface["kind"]!=3)
        u,v=tri[select,j],tri[select,k];wet[u]=1;wet[v]=1
        cuts.append(np.minimum(u,v).astype(np.int64)*len(xyz)+np.maximum(u,v))
    probes=core.bank_rock_profiles(run.mesh,wet,fixed)
    if len(probes):
        ids=probes[:,:2].astype(np.int64)
        crossing=np.isin(ids[:,0]*len(xyz)+ids[:,1],np.concatenate(cuts))
        ids=ids[crossing]
        if len(ids):
            centers=xyz[ids][:,:,[0,2]].mean(1)
            at=np.linalg.norm(centers-np.asarray(ORIGIN),axis=1).argmin();cx,cz=centers[at]
            windows.append((cx-80.,cz-80.,cx+80.,cz+80.))
            print("露岩岸复测窗",cx,cz,"同岩性剖面",len(ids),flush=True)
    plan=core.bank_curve_plan(run.mesh,np.ascontiguousarray(surface["depth"]),surface["kind"],surface["body"],
        np.ascontiguousarray(surface["lakes"][:,1]),surface["channels"],windows,tolerance,anchors)
    if ribbons:
        camera=json.loads((ROOT/"docs/water-evidence/20261202-terrain-shapes/registration.json").read_bytes())
        yaw=camera["yaw"];axes=(float(np.cos(yaw)),float(-np.sin(yaw)))
        # The feedback mark is a native survey vertex. Read each incident
        # positive water column; a dry face does not supply a reference stage.
        node=np.linalg.norm(xyz[:,[0,2]]-ORIGIN,axis=1).argmin()
        if np.linalg.norm(xyz[node,[0,2]]-ORIGIN)>1e-6:raise ValueError("原反馈点与已登记的源地形不符")
        faces,corner=np.nonzero(tri==node)
        depths=surface["depth"][faces,corner];wet=depths[(depths>0)&(surface["kind"][faces]!=3)]
        if not len(wet):raise ValueError("反馈点没有可用于形态调查的水位")
        datum=float(xyz[node,1]+np.median(wet))
        # The bank stations are spaced by the 20 m bar on the player's view;
        # this is a declared survey scale, not a geological erosion length.
        specs=[[*ORIGIN,*axes,80.,20.,20.,23.,13.,1.,datum,4.],
               [*ORIGIN,*axes,80.,20.,12.,25.,-14.,-1.,datum,4.],
               [*ORIGIN,*axes,80.,20.,13.,15.,-29.,1.,datum,3.]]
        paths=plan.guides;controls=plan.controls
        for kind in (1,2):
            choices=[b for b in controls if paths[int(b[0])]["kind"]==kind and b[4]>30000]
            if not choices:continue
            selected=[]
            for b in sorted(choices,key=lambda p:-abs(p[9])):
                v=paths[int(b[0])]["vertices"];j=int(b[1])
                if any(np.linalg.norm(b[4:6]-old)<100. for old in selected):continue
                tangent=b[6:8]-b[2:4];tangent/=np.linalg.norm(tangent)
                scale=max(15.,min(35.,np.linalg.norm(v[(j+1)%len(v),:2]-v[(j-1)%len(v),:2])*.4))
                specs.append([*b[4:6],*tangent,3.*scale,scale,1.25*scale,2.5*scale,0.,0.,float(v[j,2]),float(kind)])
                selected.append(b[4:6])
        if len(windows)>2:
            cx=(windows[2][0]+windows[2][2])*.5;cz=(windows[2][1]+windows[2][3])*.5
            sites=[(np.linalg.norm(p["vertices"][j,:2]-[cx,cz]),p,j) for p in paths if p["kind"]!=0
                   for j in range(1,len(p["vertices"])-1) if p["vertices"][j,3]<.01]
            if sites:
                _,path,j=min(sites,key=lambda item:item[0]);p=path["vertices"];vec=p[j+1,:2]-p[j-1,:2]
                length=np.linalg.norm(vec)
                if length>0:specs.append([*p[j,:2],*(vec/length),60.,20.,15.,35.,0.,0.,float(p[j,2]),float(path["kind"])])
        plan.register_ribbons(run.mesh,specs)
        print("成形断面带",[(round(q["datum"],3),len(q["stations"]),round(q["holdout_max_m"],2)) for q in plan.ribbons],flush=True)
    return plan,windows,lake


def guide_data(plan):
    paths=plan.guides
    counts=np.array([len(p["vertices"]) for p in paths],dtype=np.int32)
    vertices=np.concatenate([p["vertices"] for p in paths]) if len(paths) else np.empty((0,6))
    return dict(offsets=np.r_[0,np.cumsum(counts)].astype(np.int32),vertices=vertices,
                kind=np.array([p["kind"] for p in paths],dtype=np.uint8),closed=np.array([p["closed"] for p in paths],dtype=np.uint8),
                controls=plan.controls,rock_profiles=plan.rock_profiles)


def bed_source(base,work,native,n,tolerance,ribbons=None):
    core=load_core(native);source=RiverRun(base/"groups/6068",base/"states")
    if ribbons is None:ribbons=hasattr(core.BankCurvePlan,"register_ribbons")
    plan,windows,lake=survey(source,core,tolerance,ribbons)
    source.curve_plan=plan;source.curve_resolution=n
    geom=guide_data(plan)
    stored_ribbons=plan.ribbons if ribbons else []
    for i,s in enumerate(stored_ribbons):
        if "profiles" in s:geom[f"ribbon_{i}_profiles"]=s.pop("profiles")
    work.mkdir(parents=True,exist_ok=True)
    kind=geom["kind"][geom["controls"][:,0].astype(int)]
    print("折角登记",[(KINDS[k],int(np.sum(kind==k)),round(float(np.max(np.abs(geom["controls"][kind==k,9]),initial=0))*.5,3))
                       for k in range(5)],flush=True)
    output=plan.realize(source.mesh,n)
    mesh=output.pop("mesh");parents=output.pop("parents")
    geom["transferred"]=output.pop("transferred")
    guide_file=work/"guides.npz"
    if guide_file.exists():
        with np.load(guide_file,allow_pickle=False) as saved:
            if set(saved.files)!=set(geom) or any(not np.array_equal(saved[key],value) for key,value in geom.items()):
                raise ValueError("已有控制线与此次登记不同，请使用独立目录")
    else:np.savez_compressed(guide_file,**geom)
    topo=mesh.view_mesh();digest=hashlib.sha256()
    for name in ("xyz","triangles","faces"):digest.update(memoryview(np.ascontiguousarray(topo[name])).cast("B"))
    strips=[{**s,"stations":s["stations"].tolist()} for s in stored_ribbons]
    physics=dict(bed=source.bed_sha,weather=source.weather_sha,native=file_sha(Path(core.__file__)),
                 topo_sha256=digest.hexdigest(),subdivisions=n,tolerance_m=tolerance,
                 guides_sha256=file_sha(work/"guides.npz"),windows=windows,lake=lake,
                 source_triangles=len(source.topo["triangles"]),triangles=len(parents),cells=topo["cell_count"],
                 hard_knots=plan.hard_knots,**output)
    if ribbons:physics["ribbons"]=strips
    if hasattr(plan,"section_axes"):physics["section_axes"]=plan.section_axes
    print("床面",output,"源面",len(source.topo["triangles"]),"新面",len(parents),flush=True)
    old=work/"source.json"
    if old.exists() and json.loads(old.read_bytes())!=json.loads(json.dumps(physics)):raise ValueError("已有曲线调查的配置或源包不同，请使用独立目录")
    save_json(old,physics)
    return source,mesh,topo,parents,physics


def physical_run(source,mesh,parents,work):
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive,published_bed
    base=published_bed(Archive(source.folder/"bed-1.bin",b"ZWB1",6068,source.signature),1,source.flat)
    cfg=source.flat["num"]
    mapped=mesh.curve_passages(base,parents,source.config,cfg["local.specific_yield"],cfg["local.ground_speed_m_s"])
    result=copy(source)
    # These are already the portal-resolved control cells of the reference
    # island. Subdivision adds bed samples, with no new passage endpoints.
    # The native check still splits any newly disconnected sublevel set.
    result.mesh=(source.curve_plan.hydraulic_mesh(mesh,source.curve_resolution,mapped["portal_nodes"])
                 if hasattr(source.curve_plan,"hydraulic_mesh") else _core.bank_hydraulic_cells(mesh))
    result.topo=result.mesh.view_mesh();result.pipes=mapped["pipes"]
    result.forcing=dict(source.forcing,finite_pipes=result.pipes)
    result.cache=work/"states"
    topo_hash=hashlib.sha256()
    for k in ("xyz","triangles","faces"):topo_hash.update(memoryview(np.ascontiguousarray(result.topo[k])).cast("B"))
    result.bed_sha=topo_hash.hexdigest()
    print("新床面水文",len(result.topo["triangles"]),result.topo["cell_count"],len(result.topo["faces"]),
          "地下通路",len(result.pipes),flush=True)
    return result


def replay(run,days):
    for day in sorted(set(days)|({85} if max(days)>85 else set())):
        state=run.read(day)
        if state is not None:continue
        if day<=85:
            run.midnight(day,run.cache/"midnight")
        else:
            opening=run.read(85)
            if opening is None:raise ValueError("缺少新床面的真实开局水量")
            run.restore(opening)
            for stop in [*range(88,day,3),day]:
                midnight=run.read(stop,run.cache/"after-opening",0.)
                if midnight is None:
                    midnight=run.solve(stop,0.);run.save(stop,midnight,run.cache/"after-opening")
                run.restore(dict(midnight,day=stop,seconds=0.))
        state=run.solve(day,27000.);run.save(day,state)
        print("新床面实际水情",day,"07:30",float(state["moment_volume"].sum()),flush=True)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--base",type=Path,default=BASE);p.add_argument("--work",type=Path,required=True)
    p.add_argument("--native",type=Path,default=WORK/"native-acceptance")
    p.add_argument("--subdivisions",type=int,default=8);p.add_argument("--tolerance",type=float,default=.025)
    p.add_argument("--days",type=int,nargs="+")
    a=p.parse_args()
    source,mesh,topo,parents,meta=bed_source(a.base.resolve(),a.work.resolve(),a.native.resolve(),a.subdivisions,a.tolerance)
    if a.days:replay(physical_run(source,mesh,parents,a.work.resolve()),a.days)
