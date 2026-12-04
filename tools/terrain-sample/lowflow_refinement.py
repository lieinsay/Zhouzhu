"""在独立加密的成熟床面按相同的前期雨温、测线和采样时刻复查枯水精度。"""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import sys

import numpy as np

from channel_sections import ValleySections
from channel_states import RiverRun,file_sha
from lowflow_history import CAMERA,SAMPLE,MORNING,save_json
from lowflow_reach import ReachSurvey,reachable,shared_span
from prepare import GEN,ROOT


def on_edge(row,t):
    z0,z1,h0,h1,a,b,c,d,_=row
    bed=h0+t*(h1-h0)
    depth=max(0.,min(a+t*(b-a),c+t*(d-c)))
    return dict(z_m=z0+t*(z1-z0),bed_m=bed,depth_m=depth,stage_m=bed+depth if depth>0 else None)


def deepest_point(profile):
    # The lower of the two actual water depths can peak at a crossing inside the face.
    candidates=[]
    for i,row in enumerate(profile):
        a,b,c,d=row[4:8]
        offsets=[0.,1.]
        if (a-c)*(b-d)<0:offsets.append((a-c)/(a-c-b+d))
        candidates.extend((on_edge(row,t),i) for t in offsets)
    return max(candidates,key=lambda pair:pair[0]["depth_m"])


def at_same_coordinate(profile,peak,side):
    # At an edge end, approach from the same physical side on both meshes.
    z=peak["z_m"];sample=np.nextafter(z,side)
    row=next(r for r in profile if r[0]<=sample<r[1])
    return on_edge(row,(z-row[0])/(row[1]-row[0]))


def cover_in_hectare(tri,nodes,alluvium,center):
    """Integrate the two PL thicknesses over the same 100 m square in both beds."""
    from formation_figure import positive
    values=np.column_stack((nodes[:,:2]-center,nodes[:,3],alluvium))
    total=np.zeros(3)
    for first in range(0,len(tri),65536):
        ids=tri[first:first+65536]
        geometry=values[ids,:2]
        use=((geometry.max(axis=1)>=-50)&(geometry.min(axis=1)<=50)).all(axis=1)
        for t in ids[use]:
            poly=values[t]
            for axis,sign in ((0,1),(0,-1),(1,1),(1,-1)):
                if not len(poly):break
                clipped=positive(np.column_stack((poly,50+sign*poly[:,axis])),4)
                poly=clipped[:,:4] if len(clipped) else clipped
            for j in range(1,len(poly)-1):
                patch=poly[[0,j,j+1]]
                u,v=patch[1,:2]-patch[0,:2],patch[2,:2]-patch[0,:2]
                area=.5*abs(u[0]*v[1]-u[1]*v[0])
                total+=area*np.r_[1.,patch[:,2:].mean(axis=0)]
    np.testing.assert_allclose(total[0],10000.,rtol=0.,atol=1e-5)
    return dict(area_m2=total[0],cover_bulk_m3=total[1],alluvium_bulk_m3=total[2])


def shared_column(run,z):
    from skyisle_gen.web.water_source import Archive
    source=Archive(run.folder/"bed-1.bin",b"ZWB1",6068,run.signature)
    source.take("iiddB");source.take("9d")
    source.array();source.array()
    nodes=source.array(np.dtype([("columns","<f8",(10,)),("source","<i4")]))["columns"]
    material=source.array()
    ids=np.flatnonzero((abs(nodes[:,0]-23900.)<1e-7)&(abs(nodes[:,1]-z)<1e-7))
    if len(ids)!=1:return None
    k=int(ids[0]);v=nodes[k]
    np.testing.assert_allclose(run.topo["xyz"][k],[v[0],v[2]+v[3],v[1]],atol=1e-7,rtol=0.)
    result=dict(rock_m=float(v[2]),soil_m=float(v[3]),alluvium_m=float(material[k]) if len(material) else None,
                lithology=int(run.mesh.node_lith()[k]))
    if len(material)==len(nodes):
        np.testing.assert_array_equal(run.topo["xyz"][:,(0,2)],nodes[:,:2])
        result["hectare"]=cover_in_hectare(run.topo["triangles"][:,:3],nodes,material,[23900.,z])
    return result


def deep_patch(run,cross,reach,surface,face,level):
    from audit_shape import wet_triangle
    from formation_figure import positive
    depth=surface["depth"]
    graph=defaultdict(list)
    for group in (reach.internal,reach.contacts):
        for item in group:
            (t,j,k),(s,u,v)=item[:2]
            lo,hi=shared_span(depth[t,[j,k]],depth[s,[u,v]],level)
            if hi>lo:
                graph[t].append(s);graph[s].append(t)
    pair=cross.cuts[23900][3][face]
    lo,hi=shared_span(*(depth[t,[j,k]] for t,j,k in pair),level)
    if hi<=lo:return dict(depth_m=level,area_m2=0.)
    ids=np.array(sorted(reachable(graph,[t for t,_,_ in pair])),dtype=int)
    xyz=run.topo["xyz"][run.topo["triangles"][ids,:3]]
    vertices=[positive(np.column_stack((p[:,(0,2)],h-level)),2)[:,:2] for p,h in zip(xyz,depth[ids],strict=True)]
    points=np.concatenate(vertices)
    bounds=np.stack((points.min(axis=0),points.max(axis=0)))
    clipped=bool(np.any(np.isclose(bounds,[[23800.,-33000.],[24000.,-31800.]],rtol=0.,atol=1e-7)))
    wet_nodes=np.unique(run.topo["triangles"][ids,:3][depth[ids]>level])
    return dict(depth_m=level,area_m2=float(cross.area[ids]@wet_triangle(depth[ids]-level)[0]),triangles=len(ids),wet_source_vertices=len(wet_nodes),
                xz_bounds_m=bounds.tolist(),touches_study_boundary=clipped)


def formation_column(stages,group,expected_bed,peak,side,refinement):
    if file_sha(group/"watershed/bed-1.bin")!=expected_bed:
        raise ValueError("阶段复算没有重现已登记的完整成熟床面")
    starts=list(stages.glob(f"*-{refinement}-0-registered.bin"))
    if len(starts)!=1:raise ValueError("阶段观测缺少唯一的初态记录")
    meta=stages/"format.json"
    compact=meta.exists()
    if compact:
        provenance=json.loads(meta.read_bytes())
        if (provenance.get("format")!="rock-soil-alluvium-proposal-v1" or
                provenance.get("source_sha256")!=file_sha(GEN/"core/src/island/watershed_direct.cpp")):
            raise ValueError("单点岩土观测的格式或成形原核不匹配")
    fields=7 if compact else 13
    def table(path):
        size=path.stat().st_size
        if size%(fields*8):raise ValueError("岩土阶段记录被截断")
        return np.memmap(path,mode="r",dtype="<f8",shape=(size//(fields*8),fields))
    initial=table(starts[0])
    ids=np.flatnonzero((abs(initial[:,1]-peak["x_m"])<1e-7)&(abs(initial[:,2]-peak["z_m"])<1e-7))
    if len(ids)!=1:raise ValueError("阶段窗口没有这根共享岩土柱")
    i=int(ids[0]);key=initial[i,:3].copy();prefix=starts[0].name.removesuffix("0-registered.bin")
    phases=["initial","earlycreep","weather","incision","bankwork","dryload"]
    if compact:phases.extend(("basin_candidate","basin_routed","basin_fill","point_bar"))
    phases.extend(("lakefill","latecreep","repose"))
    tags=[(0,"registered")]+[(epoch,tag) for epoch in range(len(list(stages.glob(prefix+"*-repose.bin")))) for tag in phases]
    values=[]
    for epoch,tag in tags:
        v=table(stages/f"{prefix}{epoch}-{tag}.bin")[i]
        np.testing.assert_array_equal(v[:3],key)
        row=dict(epoch=epoch,phase=tag,rock_m=float(v[3]),soil_m=float(v[4]))
        if compact:
            row["alluvium_m"]=float(v[5])
            if np.isfinite(v[6]):row["proposed_deposit_m"]=float(v[6])
            supply=stages/f"{prefix}{epoch}-sediment.supply"
            if tag=="basin_candidate" and supply.is_file():
                keys=("area_m2","solid_fraction","years","bed_m","spill_m","mean_wet_column_m","incoming_solid_m3",
                      "tube_fill_m","placed_m","net_neighbour_bulk_m3","receiver_length_m","tube_width_m","annual_surface_m3")
                raw=np.fromfile(supply,"<f8")
                if len(raw)!=len(keys) or not np.isfinite(raw).all():raise ValueError("原生输沙输入记录不完整")
                row["supply"]=dict(zip(keys,raw.tolist(),strict=True))
                np.testing.assert_allclose(row["supply"]["placed_m"],row["proposed_deposit_m"],atol=1e-12)
        values.append(row)
    column=peak[side]["column"]
    np.testing.assert_allclose([values[-1]["rock_m"],values[-1]["soil_m"]],[column["rock_m"],column["soil_m"]],atol=1e-9,rtol=0.)
    if compact:np.testing.assert_allclose(values[-1]["alluvium_m"],column["alluvium_m"],atol=1e-9,rtol=0.)
    return values


def main(output,images,traces):
    work=ROOT/"build/dry-season-6068"
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(work/"native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive,published_weather
    from shore_maps import ShoreMaps
    from verify_shores import CENTER
    native=Path(_core.__file__).resolve()
    if native.parent!=(work/"native").resolve() or getattr(_core,"watershed_weather_archive_version",1)<2:
        raise ValueError("枯水加密试算需要配套的原生核")
    fine=SAMPLE/"fine/groups/6068"
    base=work/"groups/6068"
    def config(p):return (p/"watershed/config.tsv").read_text("utf8")
    if config(fine).replace("watershed.detail_refinement\t16.0","watershed.detail_refinement\t8.0")!=config(base):
        raise ValueError("粗、细床面的制包配置另有变化")
    kernel_sha=file_sha(native)
    run=RiverRun(fine,work/"fine-states"/kernel_sha)
    sig=json.loads((base/"stamp.json").read_bytes())["run"]["island_sha1"]
    archive=base/"watershed/weather.bin"
    warm=published_weather(Archive(archive,b"ZWW1",6068,sig))
    for key in ("day_seconds","reference_height_m","climate_rain_mm","lapse_c_km","rain_mm","temp_c","reference_temp_c"):
        np.testing.assert_array_equal(run.forcing[key],warm[key])
    run.forcing.update(warm)
    run.weather_sha=file_sha(archive)
    run.checkpoint_day=-1
    camera=json.loads(CAMERA.read_bytes())
    cross=ValleySections(run.topo,camera)
    reach=ReachSurvey(run.topo,cross)
    # Match the accepted stops of the primary candidate before measuring day 72.
    for day,frame in run.days((69,70,71,72)):
        print("加密床面到达",day,flush=True)
        if day!=72:continue
        surface=run.surface(frame)
        observed=cross.observe(surface,frame)
        record=reach.observe(surface["depth"],frame["moment_flow"],observed)
        profile=observed["sections"]["23900"]["profile"]
        peak,face=deepest_point(profile)
        if not np.isclose(peak["depth_m"],record["sections"]["23900"]["through"]["east"]["max_depth_m"]):
            raise ValueError("细档最深处与贯通水带没有对应")
        side=.5*(profile[face][0]+profile[face][1])
        record["deep_point"]=dict(x_m=23900.,z_m=peak["z_m"],fine=peak|{"column":shared_column(run,peak["z_m"])},
                                  deep_patch=deep_patch(run,cross,reach,surface,face,.5))
        source=Archive(run.folder/"bed-1.bin",b"ZWB1",6068,run.signature)
        island,refinement,res,_,_=source.take("iiddB")
        record.update(day=day,seconds=MORNING,island=int(island),survey_spacing_m=res/refinement,
                      weather_sha256=run.weather_sha,bed_sha256=run.bed_sha,kernel_sha256=kernel_sha,
                      bed_bytes=(run.folder/"bed-1.bin").stat().st_size,wet_area_1cm_m2=observed["wet_m2"]["0.01"])
        record["coarse_bed_bytes"]=(base/"watershed/bed-1.bin").stat().st_size
        record["morning_stops"]=[69,70,71,72]
        images.mkdir(parents=True,exist_ok=True)
        ShoreMaps(images,"fine-72",camera,CENTER).add(0,run.topo,surface,views=("frame",),layers=("water",))
        record["map_sha256"]=file_sha(images/"fine-72-frame-water.png")
    del surface,run,reach,cross,frame
    coarse=RiverRun(base,work/"fine-reference-states"/kernel_sha)
    start=coarse.read(69,work/"source-observations/states/land"/kernel_sha)
    if start is not None:coarse.restore(start)
    dates=(70,71,72) if start is not None else (69,70,71,72)
    state=next(frame for day,frame in coarse.days(dates) if day==72)
    cross=ValleySections(coarse.topo,camera)
    coarse_surface=coarse.surface(state)
    measured=cross.observe(coarse_surface,state)
    obs=measured["sections"]["23900"]
    moving=ReachSurvey(coarse.topo,cross).observe(coarse_surface["depth"],state["moment_flow"],measured)["sections"]["23900"]["through"]
    coarse_peak,_=deepest_point(obs["profile"])
    at=at_same_coordinate(obs["profile"],peak,side)
    record["deep_point"]["coarse"]=at|{"column":shared_column(coarse,peak["z_m"])}
    record["paired_coarse"]=dict(bed_sha256=coarse.bed_sha,peak=coarse_peak,net_m3s=obs["net_m3s"],
                                 through_1cm_m=max(side["longest_wet_m"]["0.01"] for side in moving.values()))
    if traces:
        if sorted(t[0] for t in traces)!=["coarse","fine"]:raise ValueError("需要一份粗档与一份细档的阶段数据")
        record["formation_stages"]={}
        record["formation_beds"]={}
        for side,stages,group in traces:
            sha,ref=(coarse.bed_sha,8) if side=="coarse" else (record["bed_sha256"],16)
            record["formation_stages"][side]=formation_column(Path(stages),Path(group),sha,record["deep_point"],side,ref)
            record["formation_beds"][side]=sha
        record["formation_source_sha256"]=file_sha(GEN/"core/src/island/watershed_direct.cpp")
    output.parent.mkdir(parents=True,exist_ok=True)
    save_json(output,record)
    print("配对中段",record["deep_point"],flush=True)


if __name__=="__main__":
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--output",type=Path,default=ROOT/"build/dry-season-6068/source-observations/fine-day72.json")
    ap.add_argument("--images",type=Path,default=ROOT/"tools/terrain-view/evidence/lowflow")
    ap.add_argument("--stage-source",nargs=3,action="append",metavar=("档位","阶段目录","同次群包"),help="核对 coarse / fine 两套原生中间阶段")
    args=ap.parse_args()
    main(args.output,args.images,args.stage_source)
