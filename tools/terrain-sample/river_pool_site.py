"""固定 2 号河潭位置，在每一日独立验证浅滩过流，并求同址深水多边形的交集。"""
import argparse
from collections import defaultdict
from dataclasses import dataclass
import json
from pathlib import Path
import sys

import numpy as np

from channel_sections import interval_above
from channel_states import RiverRun
from formation_figure import positive
from lowflow_history import save_json
from lowflow_reach import reachable
from prepare import GEN


# Registered from the original whole-island survey of the two rivers.
# The additional 100 m source-cell margins allow the shallow arms to move.
SITE=(38010.,-20626.)
BOX=(37750.,-20800.,38350.,-20350.)

@dataclass(frozen=True)
class Registration:
    point: tuple
    banks: tuple
    flow_cuts: tuple
    inlet: tuple
    outlet: tuple
    display: tuple
    box: tuple=BOX


STATIONS={
    "original":Registration(SITE,(37990.,38035.),(37950.,38200.),(37974.83,-20625.17),
                            (38162.42,-20587.42),(37915.,-20730.,38215.,-20510.)),
    # On the 6.25 m bed at day 94 the two independent >3 m flow crossings
    # and the two bounding open-channel witnesses had these world coordinates.
    # The 3.125 m run uses exactly these locations, including on other dates.
    "upstream":Registration((37868.33,-20606.25),(37848.58,37888.08),(37835.9375,37912.5),
                            (37835.9375,-20598.4375),(37912.5,-20612.6373),
                            (37770.,-20680.,37970.,-20533.3333333333)),
    # The coupled-only island survey found this through-flow at the second
    # main outlet. Its local mesh was still 50 m. Keep the same two banks
    # and geographic bounds when testing it on other beds.
    "lower":Registration((41003.33,-19396.33),(40950.,41056.66),(40900.,41075.),
                         (40899.98,-19449.98),(41074.99,-19324.99),
                         (40820.,-19550.,41170.,-19293.3333333333),(40700.,-19700.,41300.,-19050.)),
}


def area(poly):
    x,z=(poly[:,:2]-poly[0,:2]).T
    return abs(x@np.roll(z,-1)-z@np.roll(x,-1))*.5


def site_distance(poly,point):
    a=poly[:,:2];b=np.roll(a,-1,axis=0);d=b-a;r=np.asarray(point)-a
    side=d[:,0]*r[:,1]-d[:,1]*r[:,0]
    if side.min()>=-1e-9 or side.max()<=1e-9:return 0.
    norm=(d*d).sum(1)
    frac=np.divide((r*d).sum(1),norm,out=np.zeros_like(norm),where=norm>0).clip(0,1)
    return float(np.min(np.linalg.norm(r-frac[:,None]*d,axis=1)))


class Site:
    def __init__(self,topo,station=STATIONS["original"]):
        self.station=station
        self.xyz=topo["xyz"];self.tri=topo["triangles"];self.faces=topo["faces"]
        corners=self.xyz[self.tri[:,:3]]
        a,b=corners[:,1]-corners[:,0],corners[:,2]-corners[:,0]
        weights=abs(a[:,0]*b[:,2]-a[:,2]*b[:,0])*.5
        centers=corners.mean(1);owner=self.tri[:,3]
        area_sum=np.bincount(owner,weights)
        self.cell_x=np.bincount(owner,weights*centers[:,0])/area_sum
        self.cell_z=np.bincount(owner,weights*centers[:,2])/area_sum
        x0,z0,x1,z1=station.box
        self.inside=(self.cell_x>=x0)&(self.cell_x<=x1)&(self.cell_z>=z0)&(self.cell_z<=z1)
        self.ids=np.flatnonzero(self.inside[owner])
        extended=self.inside.copy()
        a,b=self.faces[:,:2].T
        cross=(b>=0)&(self.inside[a]!=self.inside[np.maximum(b,0)])
        extended[a[cross]]=True;extended[b[cross]]=True
        sides=defaultdict(list)
        for t in np.flatnonzero(extended[owner]):
            for j,k in ((0,1),(1,2),(2,0)):
                a,b=self.tri[t,[j,k]]
                if a>b:a,b,j,k=b,a,k,j
                sides[int(a),int(b)].append((int(t),j,k))
        face_xy=self.xyz[self.faces[:,2:]].mean(1)
        keep=(face_xy[:,0]>x0-200)&(face_xy[:,0]<x1+200)&(face_xy[:,2]>z0-200)&(face_xy[:,2]<z1+200)
        physical={tuple(sorted(map(int,self.faces[f,2:]))):int(f) for f in np.flatnonzero(keep)}
        self.links=[]
        for key,pair in sides.items():
            if len(pair)!=2:continue
            l,r=pair;f=physical.get(key,-1)
            if self.tri[l[0],3]!=self.tri[r[0],3]:
                if f<0:raise ValueError("调查范围内缺少原生过水边")
                if self.tri[l[0],3]!=self.faces[f,0]:l,r=r,l
            else:f=-1
            self.links.append((l,r,f,self.xyz[list(key),1]))

    def map_image(self,surface,target):
        from matplotlib.tri import Triangulation
        from PIL import Image,ImageDraw
        ids,inv=np.unique(self.tri[self.ids,:3],return_inverse=True)
        mesh=Triangulation(self.xyz[ids,0],self.xyz[ids,2],inv.reshape(-1,3))
        width,height=900,660;x0,z0,x1,z1=self.station.display
        xx,zz=np.meshgrid(x0+(np.arange(width)+.5)*(x1-x0)/width,z1-(np.arange(height)+.5)*(z1-z0)/height)
        found=mesh.get_trifinder()(xx,zz);inside=found>=0
        faces=self.ids[found[inside]];xyz=self.xyz[self.tri[faces,:3]]
        u,v=xyz[:,1]-xyz[:,0],xyz[:,2]-xyz[:,0]
        dx=xx[inside]-xyz[:,0,0];dz=zz[inside]-xyz[:,0,2];det=u[:,0]*v[:,2]-u[:,2]*v[:,0]
        b=(dx*v[:,2]-dz*v[:,0])/det;c=(u[:,0]*dz-u[:,2]*dx)/det
        weights=np.column_stack((1-b-c,b,c));depth=(weights*surface["depth"][faces]).sum(1)
        normals=np.cross(u,v);normals*=np.where(normals[:,1]<0,-1.,1.)[:,None]
        normals/=np.linalg.norm(normals,axis=1)[:,None]
        shade=np.clip(.68+.24*(normals@np.array([-.45,.75,-.48])),.38,1.)
        rgb=(shade[:,None]*np.array([221,210,174])).astype("u1")
        for threshold,color in ((0.,[156,197,191]),(.3,[103,169,174]),(1.,[62,135,155]),(3.,[35,83,137]),(4.,[37,49,100])):
            rgb[depth>threshold]=color
        whole=np.full((height,width,3),[239,237,225],dtype="u1");whole[inside]=rgb
        image=Image.fromarray(whole);draw=ImageDraw.Draw(image)
        # The scale and registration symbol are at fixed world coordinates.
        px=(self.station.point[0]-x0)*width/(x1-x0);py=(z1-self.station.point[1])*height/(z1-z0)
        draw.ellipse((px-5,py-5,px+5,py+5),outline=(255,231,154),width=2)
        draw.line((18,height-20,18+50*width/(x1-x0),height-20),fill=(41,56,48),width=4)
        image.save(target,optimize=True)

    def large(self,s,t):
        body=s["body"][t]
        return body>=0 and s["lakes"][body,1]>=s["lake_area_m2"]

    def span(self,link,states,level):
        l,r,_,bed=link;lo,hi=0.,1.
        for s in states:
            for t,j,k in (l,r):
                if s["kind"][t]==2:return 0.,0.
                a,b=s["depth"][t,[j,k]]
                first,last=interval_above(a-level,b-level);lo=max(lo,first);hi=min(hi,last)
                if self.large(s,t) and np.isfinite(s["spill"][t]):
                    first,last=interval_above(*(bed-s["spill"][t]));lo=max(lo,first);hi=min(hi,last)
                if hi<=lo:return 0.,0.
        return lo,hi

    def through(self,s,frame):
        upper,lower=self.station.banks
        graph=defaultdict(list);reverse=defaultdict(list);up=set();down=set();gate=np.zeros((2,2))
        entrances=set();exits=set();moving_channel=set()
        def edge(a,b):graph[a].append(b);reverse[b].append(a)
        def channel_side(side,bed,lo,hi):
            t=side[0]
            if s["kind"][t]!=1:return False
            a=bed[0]+lo*(bed[1]-bed[0]);b=bed[0]+hi*(bed[1]-bed[0])
            return max(a,b)>s["spill"][t]
        for link in self.links:
            l,r,f,bed=link
            lo,hi=self.span(link,[s],.01)
            if hi<=lo:continue
            a,b=l[0],r[0]
            if f<0:
                if self.inside[self.tri[a,3]]:edge(a,b);edge(b,a)
                continue
            q=frame["moment_flow"][f]
            if q==0:continue
            if q<0:a,b=b,a
            ca,cb=self.tri[[a,b],3];xa,xb=self.cell_x[[ca,cb]]
            if self.inside[ca]!=self.inside[cb]:
                if self.inside[cb]:entrances.add(b)
                else:exits.add(a)
                continue
            if not self.inside[ca]:continue
            edge(a,b)
            if channel_side(l,bed,lo,hi) or channel_side(r,bed,lo,hi):
                moving_channel.update((a,b))
                xyz=self.xyz[np.sort(self.faces[f,2:])]
                pt=(xyz[0]+.5*(hi+lo)*(xyz[1]-xyz[0]))[[0,2]]
                # The two actual open-channel witnesses were recorded before
                # the new bed was formed. Search one 100 m source survey cell
                # around each, on opposite sides of the registered deep reach.
                if pt[0]<upper and np.max(np.abs(pt-self.station.inlet))<=50.:up.add(b)
                if pt[0]>lower and np.max(np.abs(pt-self.station.outlet))<=50.:down.add(a)
            for j,x in enumerate(self.station.flow_cuts):
                if xa<x<=xb:
                    gate[j,0]+=abs(q)
                elif xb<x<=xa:gate[j,1]+=abs(q)
        supported=reachable(graph,up)&reachable(reverse,down)
        valley_flow=reachable(graph,entrances)&reachable(reverse,exits)
        west_arm={t for t in valley_flow&moving_channel if self.cell_x[self.tri[t,3]]<upper}
        east_arm={t for t in valley_flow&moving_channel if self.cell_x[self.tri[t,3]]>lower}
        valley_arms=valley_flow&reachable(graph,west_arm)&reachable(reverse,east_arm)
        return supported,valley_arms,valley_flow,dict(gate_east_m3s=gate[:,0].tolist(),gate_west_m3s=gate[:,1].tolist(),
                              upstream_channel_triangles=len(up),downstream_channel_triangles=len(down),
                              through_triangles=len(supported),boundary_in=len(entrances),boundary_out=len(exits),
                              valley_flow_triangles=len(valley_flow),valley_arms_triangles=len(valley_arms))

    def hydraulic_route(self,s,frame):
        # A real waterfall or a thin receiving shelf can transfer water even
        # when its two plan-view water surfaces do not share a 1 cm opening.
        # This establishes cell exchanges only; deep continuity is tested on
        # the clipped triangles separately.
        a,b=self.faces[:,:2].T
        valid=(b>=0)&(frame["moment_flow"]!=0)&(self.inside[a]|self.inside[np.maximum(b,0)])
        graph=defaultdict(list);reverse=defaultdict(list);entries=set();exits=set()
        for f in np.flatnonzero(valid):
            i,j=int(a[f]),int(b[f])
            if frame["moment_flow"][f]<0:i,j=j,i
            if not self.inside[i]:entries.add(j);continue
            if not self.inside[j]:exits.add(i);continue
            graph[i].append(j);reverse[j].append(i)
        path=reachable(graph,entries)&reachable(reverse,exits)
        source_cells=set()
        for t in self.ids:
            c=int(self.tri[t,3])
            if c in path and s["kind"][t]==1 and s["depth"][t].max()>0. and np.max(self.xyz[self.tri[t,:3],1])>s["spill"][t]:
                source_cells.add(c)
        upper,lower=self.station.banks
        up={c for c in source_cells if self.cell_x[c]<upper};down={c for c in source_cells if self.cell_x[c]>lower}
        through=path&reachable(graph,up)&reachable(reverse,down)
        return {int(t) for t in self.ids if self.tri[t,3] in through}

    def components(self,states,allowed,level,frames=()):
        polygons={}
        for t in allowed:
            xyz=self.xyz[self.tri[t,:3]]
            if any(s["kind"][t]==2 or s["depth"][t].max()<=level for s in states):continue
            poly=np.column_stack((xyz[:,0],xyz[:,2],xyz[:,1],*[s["depth"][t]-level for s in states]))
            for i,s in enumerate(states):
                poly=positive(poly,i+3)
                if not len(poly):break
                if self.large(s,t) and np.isfinite(s["spill"][t]):
                    poly=positive(np.column_stack((poly,poly[:,2]-s["spill"][t])),poly.shape[1])[:,:-1]
                    if not len(poly):break
            if len(poly)>=3 and area(poly)>0.:polygons[t]=poly
        graph=defaultdict(list);wet_faces=defaultdict(list)
        for link in self.links:
            l,r=link[0][0],link[1][0]
            if l not in polygons or r not in polygons:continue
            lo,hi=self.span(link,states,level)
            if hi>lo:
                graph[l].append(r);graph[r].append(l)
                f=link[2]
                if f>=0 and frames:
                    flows=[fr["moment_flow"][f] for fr in frames]
                    if all(q>0 for q in flows) or all(q<0 for q in flows):
                        xyz=self.xyz[np.sort(self.faces[f,2:])]
                        center=xyz[0]+.5*(lo+hi)*(xyz[1]-xyz[0])
                        wet_faces[l].append((center[[0,2]],min(abs(q) for q in flows)))
        seen=set();results=[]
        for t in sorted(polygons):
            if t in seen:continue
            ids=sorted(reachable(graph,[t]));seen.update(ids)
            parts=[polygons[i] for i in ids];points=np.concatenate(parts)
            left=points[points[:,0].argmin(),:2];right=points[points[:,0].argmax(),:2]
            x0,x1=left[0],right[0]
            upper,lower=self.station.banks
            if x1<upper or x0>lower or points[:,1].min()>self.station.point[1]+40 or points[:,1].max()<self.station.point[1]-40:continue
            widths=[]
            for frac in (.25,.5,.75):
                x=x0+frac*(x1-x0);slices=[]
                for poly in parts:
                    z=[]
                    for a,b in zip(poly,np.roll(poly,-1,axis=0)):
                        if (a[0]<x)!=(b[0]<x):z.append(a[1]+(b[1]-a[1])*(x-a[0])/(b[0]-a[0]))
                    if len(z)>1:slices.append((min(z),max(z)))
                merged=[]
                for lo,hi in sorted(slices):
                    if merged and lo<=merged[-1][1]+1e-7:merged[-1][1]=max(hi,merged[-1][1])
                    else:merged.append([lo,hi])
                widths.append(max((hi-lo for lo,hi in merged),default=0.))
            corners=self.xyz[self.tri[ids,:3]][:,:,[0,2]]
            lengths=np.linalg.norm(corners-np.roll(corners,1,axis=1),axis=2).max(1)
            crossed=[p for i in ids for p in wet_faces[i]]
            results.append(dict(x_span_m=float(x1-x0),end_to_end_m=float(np.linalg.norm(right-left)),area_m2=sum(map(area,parts)),
                     site_distance_m=min(site_distance(poly,self.station.point) for poly in parts),
                     deep_flow_faces=len(crossed),deep_face_x_span_m=float(np.ptp([p[0][0] for p in crossed])) if crossed else 0.,
                     min_deep_face_m3s=float(min(p[1] for p in crossed)) if crossed else None,
                     west_xz=left.tolist(),east_xz=right.tolist(),width_quartiles_m=widths,
                     triangle_count=len(ids),cell_count=len(np.unique(self.tri[ids,3])),
                     mesh_edge_p50_m=float(np.median(lengths)),polygons=[p[:,:2].tolist() for p in parts]))
        return sorted(results,key=lambda p:-p["x_span_m"])


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for n in ("group","states","native","output"):p.add_argument("--"+n,type=Path,required=True)
    p.add_argument("--days",type=int,nargs="+",default=(72,79,85,94))
    p.add_argument("--map-dir",type=Path)
    p.add_argument("--source",default="pool")
    p.add_argument("--station",choices=STATIONS,default="original")
    a=p.parse_args();sys.path.insert(0,str(GEN));import skyisle_gen
    skyisle_gen.__path__.insert(0,str(a.native.resolve()));from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent!=a.native.resolve():raise ValueError("样板核不匹配")
    from channel_states import file_sha
    import re
    if not re.fullmatch("[a-z0-9-]+",a.source):p.error("数据源名称无效")
    if a.map_dir:a.map_dir.mkdir(parents=True,exist_ok=True)
    run=RiverRun(a.group,a.states);station=STATIONS[a.station];site=Site(run.topo,station)
    rows={};scenes=[];all_supported=set(map(int,site.ids));assets={}
    all_arms=all_supported.copy();all_flow=all_supported.copy();all_cells=all_supported.copy();frames=[]
    for d in a.days:
        frame=run.read(d)
        if frame is None:raise ValueError(f"缺少第 {d} 天实测")
        s=run.surface(frame);scenes.append(s);support,arms,flow,gates=site.through(s,frame)
        cells=site.hydraulic_route(s,frame);all_cells&=cells;frames.append(frame)
        all_supported&=support;all_arms&=arms;all_flow&=flow
        rows[d]=dict(gates=gates,levels={str(z):site.components([s],support,z) for z in (3.,4.)},
                     valley_arms={str(z):site.components([s],arms,z) for z in (3.,4.)},
                     valley_flow={str(z):site.components([s],flow,z) for z in (3.,4.)},
                     cell_route={str(z):site.components([s],cells,z,[frame]) for z in (3.,4.)},
                     water_only={str(z):site.components([s],set(map(int,site.ids)),z) for z in (3.,4.)})
        if a.map_dir:
            layer="pool" if a.station=="original" else a.station
            name=f"{a.source}-{d}-{layer}.png";site.map_image(s,a.map_dir/name)
            assets[name]=file_sha(a.map_dir/name);rows[d]["map"]=name
        print(d,gates,[[(round(b["x_span_m"],1),b["cell_count"]) for b in g[:2]] for g in rows[d]["levels"].values()],flush=True)
    common={str(z):site.components(scenes,all_supported,z) for z in (3.,4.)}
    retained={str(z):site.components(scenes,set(map(int,site.ids)),z) for z in (3.,4.)}
    print("同址通流",[(z,[(round(b["x_span_m"],1),b["cell_count"]) for b in v[:2]]) for z,v in common.items()],flush=True)
    save_json(a.output,dict(station=a.station,site_xz=station.point,box=station.box,display=station.display,
                           gate_x=station.flow_cuts,entry=station.inlet,exit=station.outlet,
                           bed_sha256=run.bed_sha,weather_sha256=run.weather_sha,assets=assets,
                           common_valley_arms={str(z):site.components(scenes,all_arms,z) for z in (3.,4.)},
                           common_valley_flow={str(z):site.components(scenes,all_flow,z) for z in (3.,4.)},
                           common_cell_route={str(z):site.components(scenes,all_cells,z,frames) for z in (3.,4.)},
                           days=rows,common=common,common_water_without_flow_test=retained))


if __name__=="__main__":main()
