"""在同一条主河横断面上读回原生岩土柱、地层接触和最低溢口。"""
from collections import deque
from pathlib import Path
import json
import numpy as np
from matplotlib.tri import Triangulation

from audit_shape import read_config
from channel_states import RiverRun,file_sha
from river_pool_site import SITE,STATIONS


DEEP_POINT=(38010.,-20625.)
UPSTREAM_SILL=(37912.5,-20612.5)  # Measured outlet of the 6.25 m reference survey.
ROCK_NAMES=("未识别","石灰岩","泥灰岩","辉长岩","蛇纹岩","浮石骨架")


def layers(rock,top,floor,strat):
    from skyisle_gen import _core
    remaining=rock;result=[]
    while remaining>floor+1e-7:
        probe=remaining-1e-7
        observed=_core.channel_rock_source(probe,probe,top,floor,strat)
        bottom=observed["minimum_rock_z"]
        if not floor-1e-7<=bottom<remaining:raise ValueError("岩层调查未抵达下一处接触")
        result.append(dict(material=ROCK_NAMES[observed["lith"]],roof_m=remaining,floor_m=bottom))
        remaining=bottom
    return result


def spill_exits(cluster,level,ground,edges,boundary):
    """Find real passes with a route to the rim without crossing back through the pool."""
    if not len(cluster):return []
    enclosed=np.zeros(len(ground),dtype=bool);enclosed[cluster]=True
    a,b=edges.T
    contacts=np.unique(np.r_[b[enclosed[a]&~enclosed[b]],a[enclosed[b]&~enclosed[a]]])
    contacts=contacts[ground[contacts]==level]
    if not len(contacts):raise ValueError("洼地的原生溢流水平缺少相邻鞍点")
    accessible=(ground<=level)&~enclosed
    keep=accessible[a]&accessible[b]
    origins=np.r_[a[keep],b[keep]];order=np.argsort(origins)
    dest=np.r_[b[keep],a[keep]][order]
    starts=np.r_[0,np.cumsum(np.bincount(origins,minlength=len(ground)))]
    seen=np.zeros(len(ground),dtype=bool);seen[accessible&boundary]=True
    queue=deque(np.flatnonzero(seen))
    while queue:
        i=queue.popleft()
        for j in dest[starts[i]:starts[i+1]]:
            if not seen[j]:seen[j]=True;queue.append(j)
    return contacts[seen[contacts]].tolist()


def main_rock_storage(run):
    """Maximum bedrock-supported retention above the existing bed on each mapped main axis."""
    from skyisle_gen import _core
    from survey_island_water import longest_branch
    frame=run.read(72)
    if frame is None:raise ValueError("缺少登记主河所用的第 72 天水系")
    surface=run.surface(frame);xyz=run.topo["xyz"];mesh=run.mesh.state();nodes=mesh["nodes"].copy()
    if not np.array_equal(nodes[:,:2],xyz[:,[0,2]]):raise ValueError("水系顶点与岩面调查不一致")
    rock=nodes[:,2].copy();nodes[:,3]=0.;mesh["nodes"]=nodes
    bare=_core.local_mesh_restore(mesh);del mesh,nodes
    # The routed surface adds a tiny positive slope along a valid exit path.
    # It gives an upper bound for screening. All reported maxima use the
    # native exact minimum escape level, without the added routing slope.
    upper=bare.routing()["filled"];known=np.full(len(rock),np.nan)
    report=[]
    for rid,catchment in enumerate(surface["catchments"],1):
        if not catchment["major_scale"] or catchment["channel_rank"]<=0:continue
        ids=longest_branch(xyz[:,[0,2]],surface["channels"],surface["vertex_catchment"],rid,vertex_ids=True)
        a,b=ids[:-1],ids[1:]
        lowest=np.where(rock[a]<=rock[b],a,b)
        bed_vertex=np.where(xyz[a,1]<=xyz[b,1],a,b)
        possible=upper[lowest]-xyz[bed_vertex,1]
        largest=0.;best=None
        for index in np.argsort(-possible):
            if possible[index]<=largest:break
            node=lowest[index]
            if not np.isfinite(known[node]):
                depression=bare.depression_at(int(node));level=depression["spill_level_m"]
                known[node]=level;known[depression["nodes"]]=level
            depth=known[node]-xyz[bed_vertex[index],1]
            if depth>largest:
                largest=float(depth);best=xyz[bed_vertex[index],[0,2]].tolist()
        start=xyz[a][:,[0,2]];direction=xyz[b][:,[0,2]]-start;norm2=(direction*direction).sum(1)
        stations={}
        for key,registration in STATIONS.items():
            delta=registration.point-start
            fraction=np.divide((delta*direction).sum(1),norm2,out=np.zeros_like(norm2),where=norm2>0).clip(0.,1.)
            probes=start+fraction[:,None]*direction
            distances=np.linalg.norm(probes-registration.point,axis=1);index=int(distances.argmin())
            stations[key]=dict(distance_m=float(distances[index]),nearest_xz=probes[index].tolist())
        report.append(dict(rank=catchment["channel_rank"],edges=len(a),length_m=float(np.sqrt(norm2).sum()),
                           max_retained_above_present_bed_m=largest,peak_xz=best,registered_stations=stations))
    return report


def sample(group):
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive,published_bed
    folder=group/"watershed";path=folder/"bed-1.bin"
    sig=json.loads((group/"stamp.json").read_bytes())["run"]["island_sha1"]
    raw=Archive(path,b"ZWB1",6068,sig)
    bed=published_bed(raw,1,read_config(folder));raw.offset=0
    raw.take("iiddB");raw.take("9d");raw.array();raw.array()
    nodes=raw.array(np.dtype([("values","<f8",10),("source","<i4")]))["values"];alluv=raw.array()
    topo=bed.view_mesh();tri=topo["triangles"][:,:3];mesh=bed.state();s=mesh["strat"]
    edges=mesh["edges"];boundary=mesh["nodes"][:,12].astype(bool)
    # Only the mobile cover changes in this copy. Rock elevations, edges
    # and the open boundary are identical to the real terrain.
    bare=mesh["nodes"].copy();bare[:,3]=0.;mesh["nodes"]=bare
    rock_only=_core.local_mesh_restore(mesh);del mesh,bare
    rock_spills={}
    ground=nodes[:,2]+nodes[:,3]
    records={}
    for label,center in (("original",(23900.,-32312.5)),("pool",SITE),("upstream",STATIONS["upstream"].point),
                         ("lower",STATIONS["lower"].point)):
        xy=nodes[:,:2];near=(np.abs(xy-center)<[400.,400.]).all(1)
        parent=np.flatnonzero(near[tri].all(1));ids,rev=np.unique(tri[parent],return_inverse=True)
        grid=Triangulation(*xy[ids].T,rev.reshape(-1,3));find=grid.get_trifinder()
        cache={}
        def at(x,z,section):
            local=int(find(x,z))
            if local<0:raise ValueError("登记点离开真实调查网格")
            v=tri[parent[local]];p=xy[v]
            u,w=np.linalg.solve(np.column_stack((p[1]-p[0],p[2]-p[0])),np.array([x,z])-p[0])
            weights=np.array([1.-u-w,u,w]);rock,soil,top,floor=weights@nodes[v,2:6]
            row=dict(x_m=x,z_m=z,bed_m=rock+soil,rock_m=rock,soil_m=soil,alluvium_m=weights@alluv[v])
            if section:
                k=int(v[(nodes[v,2]+nodes[v,3]).argmin()])
                if k not in cache:
                    depression=bed.depression_at(k);spill=float(depression["spill_level_m"])
                    exits=spill_exits(depression["nodes"],spill,ground,edges,boundary)
                    cache[k]=(spill,[dict(x_m=nodes[i,0],z_m=nodes[i,1],bed_m=ground[i],rock_m=nodes[i,2],
                                          soil_m=nodes[i,3],alluvium_m=alluv[i]) for i in exits])
                spill,exits=cache[k]
                lowest_rock=int(v[nodes[v,2].argmin()])
                if lowest_rock not in rock_spills:
                    rock_spills[lowest_rock]=float(rock_only.depression_at(lowest_rock)["spill_level_m"])
                rock_spill=rock_spills[lowest_rock]
                row.update(rock_only_spill_m=rock_spill,retention_above_present_bed_without_cover_m=max(0.,rock_spill-rock-soil))
                row.update(spill_m=spill,spill_exits=exits,storage_depth_m=max(0.,spill-rock-soil),layers=layers(rock,top,floor,s),
                           longest_edge_m=float(np.linalg.norm(p-np.roll(p,1,axis=0),axis=1).max()))
            return row
        x,z=center
        detail=dict(point=at(x,z,True),cross_section=[at(x,z+offset,False) for offset in np.arange(-60.,60.1,1.)])
        if label=="pool":detail["surveyed_midline"]=at(*DEEP_POINT,True)
        if label=="upstream":detail["original_sill"]=at(*UPSTREAM_SILL,True)
        records[label]=detail
    return dict(bed_sha256=file_sha(path),sections=records)


if __name__=="__main__":
    import argparse,sys
    from prepare import GEN
    p=argparse.ArgumentParser(description=__doc__)
    for n in ("native","group","output"):p.add_argument("--"+n,type=Path,required=True)
    p.add_argument("--states",type=Path,help="用已测的主支调查岩面自身能在当前床面以上留多深的水")
    a=p.parse_args();sys.path.insert(0,str(GEN));import skyisle_gen
    skyisle_gen.__path__.insert(0,str(a.native.resolve()));from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=a.native.resolve():raise ValueError("样板核不匹配")
    result=sample(a.group)
    if a.states:result["main_rock_storage"]=main_rock_storage(RiverRun(a.group,a.states))
    a.output.write_text(json.dumps(result,ensure_ascii=False,allow_nan=False,indent=2)+"\n","utf8")
    for name,info in result["sections"].items():
        s=info["point"];print(name,s["bed_m"],s["storage_depth_m"],s["longest_edge_m"])
