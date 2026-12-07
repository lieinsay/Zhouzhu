"""在主流实际穿过的小型蓄水体内搜索偏离流线中点的深水通道。"""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import sys

import numpy as np

from channel_sections import ValleySections,interval_above
from channel_states import RiverRun
from deep_reach import MainRiverSurvey
from lowflow_history import CAMERA,save_json
from lowflow_reach import reachable,shared_span
from prepare import GEN
from through_flow_paths import FlowPaths,channel_beyond,water_class


def traversed_bodies(paths,s,frame,anchors,targets=None):
    bodies=defaultdict(list)
    for label,anchor in anchors.items():
        legs=paths.along(anchor,s,frame)["legs"]
        i=0
        def body(l):
            if l is None:return -1
            retained,large,_=water_class(l,.5*(l.p[0][1]+l.q[0][1]))
            return int(s["body"][l.triangle]) if retained and not large else -1
        while i<len(legs):
            bid=body(legs[i]);start=i;i+=1
            if bid<0:continue
            while i<len(legs) and body(legs[i])==bid:i+=1
            if targets and label in targets and targets[label]!=bid:continue
            section=legs[start:i];cells={l.cell for l in section}
            if len(cells)<2 or not any(l.surveyed for l in section):continue
            before=channel_beyond(legs,start,-1,cells);after=channel_beyond(legs,i-1,1,cells)
            if not before or not after:continue
            gates=(section[0].triangle,section[-1].triangle)
            if not any(row["gates"]==gates for row in bodies[bid]):
                bodies[bid].append(dict(anchor=label,gates=gates,up=before,down=after,
                    min_face_flow_m3s=min(l.flow for l in section)))
    return bodies


def main_pool_anchors(model,axis,s,frame,level):
    """Sample inflow, deep internal exchange and outflow for each mapped trunk pool."""
    body=s["body"];depth=s["depth"]
    deep=set(map(int,np.unique(body[np.max(depth,axis=1)>level])))
    deep.discard(-1)
    deep={bid for bid in deep if s["lakes"][bid,1]<s["lake_area_m2"]}
    trunk={}
    for nodes,_,rank in axis.regions.values():
        for u,v in zip(nodes,nodes[1:]):
            for t,j,k in axis.edges.get((u,v),[]):
                bid=int(body[t])
                if bid not in deep:continue
                left,right=interval_above(*(depth[t,[j,k]]-.01))
                bed=model.xyz[[u,v],1]
                lo,hi=interval_above(*(s["lakes"][bid,3]-bed))
                if min(right,hi)>max(left,lo):trunk[bid]=rank
    choice={}
    visited=set()
    for t in np.flatnonzero(np.isin(body,list(trunk))):
        cell=int(model.tri[t,3])
        for f in model.cell(cell)[0]:
            if f in visited:continue
            visited.add(f)
            a,b=model.faces[f,:2];q=float(frame["moment_flow"][f])
            if b<0 or q==0:continue
            ta,j,k=model.cell(int(a))[0][f]
            tb,m,n=model.cell(int(b))[0][f]
            source,dest=(ta,tb) if q>0 else (tb,ta)
            for bid in {int(body[source]),int(body[dest])} & trunk.keys():
                is_in=int(body[source])==bid;is_out=int(body[dest])==bid
                role="deep" if is_in and is_out else ("out" if is_in else "in")
                threshold=level if role=="deep" else .01
                left,right=shared_span(depth[ta,[j,k]],depth[tb,[m,n]],threshold)
                if right<=left:continue
                key=(bid,role)
                if key not in choice or abs(q)>choice[key][0]:choice[key]=(abs(q),int(f))
    return {f"{trunk[bid]}-pool{bid}-{role}":(f,bid) for (bid,role),(_,f) in choice.items()}


def inventory(run,days,*,all_main=False):
    frames={d:run.read(d) for d in days}
    if any(f is None for f in frames.values()):raise ValueError("缺少已登记天气的实际时刻")
    first=run.surface(next(iter(frames.values())));model=FlowPaths(run.topo,first)
    axis=MainRiverSurvey(run.topo,first) if all_main else None
    del first
    anchors=model.anchors(frames.values())
    cut=ValleySections(run.topo,json.loads(CAMERA.read_bytes())).cuts[23900][0]
    anchors["original"]=int(cut[np.median([np.abs(f["moment_flow"][cut]) for f in frames.values()],axis=0).argmax()])
    xyz=model.xyz;tri=model.tri;nf=len(xyz);fs=model.faces
    keys=np.minimum(fs[:,2],fs[:,3]).astype(np.int64)*nf+np.maximum(fs[:,2],fs[:,3])
    order=np.argsort(keys);edge_keys=keys[order];report={};additional={}
    for d,frame in frames.items():
        s=run.surface(frame);extra=main_pool_anchors(model,axis,s,frame,3.) if axis else {}
        additional[d]={label:f for label,(f,bid) in extra.items()}
        bodies=traversed_bodies(model,s,frame,{**anchors,**additional[d]},{label:bid for label,(f,bid) in extra.items()});out=[]
        present=np.flatnonzero(np.isin(s["body"],list(bodies.keys())))
        for bid,witnesses in bodies.items():
            ids=present[s["body"][present]==bid]
            if not len(ids) or np.max(s["depth"][ids])<=3.:continue
            sides=defaultdict(list)
            for t in ids:
                for j,k in ((0,1),(1,2),(2,0)):
                    u,v=tri[t,[j,k]]
                    if u>v:u,v,j,k=v,u,k,j
                    sides[int(u)*nf+int(v)].append((int(t),j,k))
            pairs=[(key,*pair) for key,pair in sides.items() if len(pair)==2]
            def links(level):
                directed=defaultdict(list);rev=defaultdict(list);crossings=[]
                for key,l,r in pairs:
                    a,b=l[0],r[0]
                    lo,hi=shared_span(s["depth"][a,list(l[1:])],s["depth"][b,list(r[1:])],level)
                    if hi<=lo:continue
                    u,v=divmod(key,nf);bed=xyz[[u,v],1];sill=s["lakes"][bid,3]
                    first,last=interval_above(sill-bed[0],sill-bed[1]);lo=max(lo,first);hi=min(hi,last)
                    if hi<=lo:continue
                    if tri[a,3]==tri[b,3]:
                        directed[a].append(b);directed[b].append(a);rev[a].append(b);rev[b].append(a);continue
                    k=np.searchsorted(edge_keys,key)
                    if k==len(order) or edge_keys[k]!=key:raise ValueError("相邻控制体间缺少物理过水边")
                    f=order[k];q=frame["moment_flow"][f]
                    if q==0:continue
                    if (tri[a,3]==fs[f,0])!=(q>0):a,b=b,a
                    directed[a].append(b);rev[b].append(a)
                    pt=xyz[u]+.5*(lo+hi)*(xyz[v]-xyz[u])
                    crossings.append((a,b,pt[[0,2]],abs(float(q))))
                return directed,rev,crossings
            low,reverse,_=links(.01)
            valid=[]
            for w in witnesses:
                a,b=w["gates"];through=reachable(low,[a])&reachable(reverse,[b])
                if through:valid.append((w,through))
            if not valid:continue
            for level in (3.,4.):
                graph,_,crossings=links(level);best=None
                for witness,through in valid:
                    qualified=[v for v in crossings if v[0] in through and v[1] in through]
                    for _,start_cell,entry,first_q in qualified:
                        # Directional path with a positive-width submerged opening
                        # at both ends. Both ends also lie on this particular
                        # measured inlet-to-outlet path in the shallow-water graph.
                        trunk=reachable(graph,[start_cell])&through
                        for last_cell,_,exit_point,last_q in qualified:
                            if last_cell not in trunk:continue
                            span=float(np.linalg.norm(entry-exit_point))
                            if span<1e-7 or best and span<=best["length_m"]:continue
                            best=dict(length_m=span,entry_xz=entry.tolist(),exit_xz=exit_point.tolist(),
                                      entry_face_q_m3s=first_q,exit_face_q_m3s=last_q,
                                      anchor=witness["anchor"],upstream=witness["up"],downstream=witness["down"])
                if best:
                    # Record actual resolved scales and geographic bounds. This
                    # length is a lower bound along a connected deep path, not
                    # the diameter of all water in this basin.
                    deep=ids[np.max(s["depth"][ids],axis=1)>level]
                    corners=xyz[tri[deep,:3]][:,:,[0,2]]
                    lengths=np.linalg.norm(corners-np.roll(corners,1,axis=1),axis=2).max(1)
                    best.update(body=int(bid),level_m=level,basin_area_m2=float(s["lakes"][bid,1]),
                                basin_volume_m3=float(s["lakes"][bid,2]),mesh_edge_p50_m=float(np.median(lengths)))
                    out.append(best)
        report[d]=sorted(out,key=lambda r:-r["length_m"])
        print(d,[(row["level_m"],round(row["length_m"],1),row["anchor"],np.round(row["entry_xz"],1).tolist())
                 for row in report[d][:6]],flush=True)
    return dict(bed=run.bed_sha,weather=run.weather_sha,anchors=anchors,main_pool_anchors=additional,days=report)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for k in ("group","states","native","output"):p.add_argument("--"+k,type=Path,required=True)
    p.add_argument("--days",nargs="+",type=int,default=[72,79,85,94])
    p.add_argument("--all-main-pools",action="store_true",help="另查沿两条最长主支相交的每处三米小水体的进出水边")
    a=p.parse_args();sys.path.insert(0,str(GEN));import skyisle_gen
    skyisle_gen.__path__.insert(0,str(a.native.resolve()));from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=a.native.resolve():raise ValueError("样板核不匹配")
    save_json(a.output,inventory(RiverRun(a.group,a.states),a.days,all_main=a.all_main_pools))
