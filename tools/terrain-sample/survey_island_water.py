"""在整岛的实测河道流水中量深度，并沿两条最长的连续主支取三个横断面。"""
from collections import deque
import json
from pathlib import Path

import numpy as np

from audit_shape import wet_triangle
from channel_states import RiverRun,file_sha
from prepare_island_review import WORK,RUN,DATES
from prepare import ROOT,GEN


def clip(poly, column):
    out = []
    for a,b in zip(poly,poly[1:]+poly[:1]):
        if a[column]>0:
            out.append(a)
        if (a[column]>0) != (b[column]>0):
            out.append(a+(b-a)*(a[column]/(a[column]-b[column])))
    return out


def open_area(points, depth, spill, threshold):
    xyz = points
    a,b = xyz[:,1]-xyz[:,0],xyz[:,2]-xyz[:,0]
    area = abs(a[:,0]*b[:,2]-a[:,2]*b[:,0])*.5
    complete = ~np.isfinite(spill) | (xyz[:,:,1].min(1) >= spill)
    fraction,_ = wet_triangle(depth[complete]-threshold)
    result = float(area[complete]@fraction)
    for i in np.flatnonzero(~complete & (xyz[:,:,1].max(1)>spill)):
        # A lake outlet can cross a single face. Clip the same two
        # half-planes as the viewer before integrating its channel portion.
        poly = list(np.column_stack([xyz[i,:,0],xyz[i,:,2],depth[i]-threshold,xyz[i,:,1]-spill[i]]))
        poly = clip(clip(poly,2),3)
        if len(poly)>2:
            x,z = (np.asarray(poly)[:,:2]-poly[0][:2]).T
            result += abs(x@np.roll(z,-1)-z@np.roll(x,-1))*.5
    return result


def longest_branch(xz, edges, membership, region, *, vertex_ids=False):
    selected=edges[(membership[edges]==region).all(1)]
    parents={};down={};indegree={};length={}
    for u,v in selected.tolist():
        if u in down:raise ValueError("验收主支需要唯一的地形下游")
        down[u]=v;indegree[v]=indegree.get(v,0)+1
    queue=deque(u for u in down if u not in indegree)
    while queue:
        u=queue.popleft()
        if u not in down:continue
        v=down[u]
        distance=length.get(u,0.)+np.linalg.norm(xz[u]-xz[v])
        if distance>length.get(v,0.):length[v]=distance;parents[v]=u
        indegree[v]-=1
        if indegree[v]==0:queue.append(v)
    end=max(length,key=length.get)
    line=[end]
    while line[-1] in parents:line.append(parents[line[-1]])
    ids=np.asarray(line[::-1],dtype=np.int32)
    return ids if vertex_ids else xz[ids]


def transect(points, depth, spill, origin, tangent):
    positions=points[:,:,[0,2]]-origin
    along=positions@tangent
    cross=positions@np.array([-tangent[1],tangent[0]])
    pieces=[]
    for i in np.flatnonzero((along.min(1)<0)&(along.max(1)>=0)):
        cuts=[]
        for j,k in ((0,1),(1,2),(2,0)):
            if (along[i,j]<0)==(along[i,k]<0):continue
            t=along[i,j]/(along[i,j]-along[i,k])
            cuts.append(np.array([(1-t)*c[j]+t*c[k] for c in (cross[i],depth[i],points[i,:,1])]))
        if len(cuts)!=2:continue
        a,b=sorted(cuts,key=lambda p:p[0])
        lo,hi=0.,1.
        for d,e in ((a[1]-.01,b[1]-.01),(a[2]-spill[i],b[2]-spill[i])):
            if not np.isfinite(d):continue
            if max(d,e)<=0.:hi=0.;break
            if min(d,e)<=0.:
                t=d/(d-e)
                if d<=0.:lo=max(lo,t)
                else:hi=min(hi,t)
        if hi<=lo:continue
        l=a+lo*(b-a);h=a+hi*(b-a)
        if h[0]>l[0]:pieces.append((l[0],h[0],max(l[1],h[1])))
    spans=[]
    for l,h,peak in sorted(pieces):
        if spans and l<=spans[-1][1]+1e-7:
            spans[-1][1]=max(spans[-1][1],h);spans[-1][2]=max(spans[-1][2],peak)
        else:spans.append([l,h,peak])
    hit=next((s for s in spans if s[0]<=0<=s[1]),None)
    return dict(xz_m=origin.tolist(),width_m=hit[1]-hit[0] if hit else 0.,
                max_depth_m=hit[2] if hit else None)


def measure(run, frame, *, water=None, levels=(.01,1.)):
    if water is None:
        water=run.surface(frame)
    xyz=run.topo["xyz"];xz=xyz[:,[0,2]]
    indices=run.topo["triangles"][:,:3]
    river=(water["kind"]==1)&(water["depth"].max(1)>0)
    points=xyz[indices[river]];depth=water["depth"][river];spill=water["spill"][river]
    result=dict(river_area_m2={str(k):open_area(points,depth,spill,k) for k in levels},rivers=[])
    for rid,region in enumerate(water["catchments"],1):
        if not region["major_scale"] or region["channel_rank"]<=0:continue
        line=longest_branch(xz,water["channels"],water["vertex_catchment"],rid)
        segments=np.diff(line,axis=0);length=np.linalg.norm(segments,axis=1);chain=np.r_[0,np.cumsum(length)]
        stations=[]
        for f in (.25,.5,.75):
            i=min(len(segments)-1,int(np.searchsorted(chain,chain[-1]*f,side="right")-1))
            tangent=segments[i]/length[i];origin=line[i]+tangent*(chain[-1]*f-chain[i])
            stations.append(transect(points,depth,spill,origin,tangent))
        result["rivers"].append(dict(rank=region["channel_rank"],length_m=chain[-1],area_km2=region["area_m2"]/1e6,stations=stations))
    return result


if __name__=="__main__":
    import sys
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(WORK/"native"))
    from skyisle_gen import _core
    native=file_sha(Path(_core.__file__))
    run=RiverRun(WORK/"groups/6068",WORK/"source-observations/states/land"/native)
    report=dict(run=RUN,node=6068,island=1,bed=run.bed_sha,weather=run.weather_sha,native=native,seconds=27000,
                method="河道流水扣除湖口以下、坡面和洼地。按水平湿面积计深度。两大流域取最长连续地形河支上游至下游四分位横断面，读穿过该中心线且深过 1 厘米的连续河水。",days={})
    for day in DATES:
        frame=run.read(day)
        if frame is None:raise ValueError(f"缺少第 {day} 天的精确原生水情")
        report["days"][day]=measure(run,frame)
        print(day,report["days"][day],flush=True)
    dest=ROOT/"tools/terrain-view/evidence/lowflow/island-water.json"
    dest.write_text(json.dumps(report,ensure_ascii=False,indent=2,allow_nan=False)+"\n","utf8")
