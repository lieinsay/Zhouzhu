"""跨真实过水面跟踪主流，在原生三角面内验证连续深水，不跨越干边。"""
from collections import deque
from dataclasses import dataclass,replace
import numpy as np

from channel_sections import interval_above
from lowflow_reach import shared_span


@dataclass
class Leg:
    p: tuple
    q: tuple
    length: float
    layers: tuple
    surveyed: bool
    cell: int
    flow: float
    triangle: int
    faces: tuple


def buckets(owner, ids, count):
    order=np.argsort(owner,kind="stable")
    return ids[order],np.r_[0,np.cumsum(np.bincount(owner,minlength=count))]


class FlowPaths:
    def __init__(self,topo,mesh_surface):
        self.xyz=topo["xyz"];self.tri=topo["triangles"];self.faces=topo["faces"];count=topo["cell_count"]
        self.tris,self.tri_offsets=buckets(self.tri[:,3],np.arange(len(self.tri)),count)
        a,b=self.faces[:,:2].T;second=b>=0
        self.incident,self.face_offsets=buckets(np.r_[a,b[second]],np.r_[np.arange(len(a)),np.flatnonzero(second)],count)
        self.regions=mesh_surface["catchments"];self.members=mesh_surface["vertex_catchment"]
        self.channel={tuple(sorted((int(a),int(b)))) for a,b in mesh_surface["channels"]}
        self.channels=mesh_surface["channels"]
        self.layout={}

    def cell(self,c):
        if c in self.layout:return self.layout[c]
        ts=self.tris[self.tri_offsets[c]:self.tri_offsets[c+1]]
        fs=self.incident[self.face_offsets[c]:self.face_offsets[c+1]]
        sides={}
        for t in ts:
            for j,k in ((0,1),(1,2),(2,0)):
                a,b=self.tri[t,[j,k]]
                if a>b:a,b,j,k=b,a,k,j
                sides.setdefault((int(a),int(b)),[]).append((int(t),j,k))
        boundary={}
        for f in fs:
            u,v=self.faces[f,2:]
            side=sides[tuple(sorted((int(u),int(v))))]
            if len(side)!=1:raise ValueError("水力边与原生面不一致")
            boundary[int(f)]=side[0]
        internal=[(key,pair) for key,pair in sides.items() if len(pair)==2]
        on_channel=any(key in self.channel for key in sides)
        self.layout[c]=(boundary,internal,on_channel)
        return self.layout[c]

    def anchors(self,frames):
        """Register by actual discharge along the two mapped rivers, before examining depth."""
        from survey_island_water import longest_branch
        frames=list(frames)
        rim=np.flatnonzero(self.faces[:,1]<0)
        q=np.array([np.maximum(f["moment_flow"][rim],0.) for f in frames])
        result={}
        for region_id,region in enumerate(self.regions,1):
            if not region["major_scale"] or region["channel_rank"]<=0:continue
            # A single natural valley exit is often a single source vertex.
            # Requiring both ends of a rim face would discard its two halves.
            mask=(self.members[self.faces[rim,2:]]==region_id).any(1)
            choices=np.flatnonzero(mask & (q.max(0)>0.))
            if len(choices):
                idx=max(choices,key=lambda i:(float(np.median(q[:,i])),float(q[:,i].sum()),-int(rim[i])))
                result[f"{region['channel_rank']}-rim"]=int(rim[idx])
            xy=self.xyz[:,[0,2]]
            nodes=longest_branch(xy,self.channels,self.members,region_id,vertex_ids=True)
            lengths=np.r_[0,np.cumsum(np.linalg.norm(np.diff(xy[nodes],axis=0),axis=1))]
            quarters=np.minimum(3,np.floor(4*lengths/lengths[-1]).astype(int))
            for quarter in range(4):
                on=np.zeros(len(xy),dtype=bool);on[nodes[quarters==quarter]]=True
                cells=np.zeros(len(self.tri_offsets)-1,dtype=bool)
                cells[self.tri[on[self.tri[:,:3]].any(1),3]]=True
                a,b=self.faces[:,:2].T
                near=np.flatnonzero((b>=0) & cells[a] & cells[np.maximum(0,b)])
                if not len(near):continue
                magnitude=np.array([np.abs(f["moment_flow"][near]) for f in frames])
                order=np.lexsort((near,-magnitude.sum(0),-np.median(magnitude,axis=0)))
                if magnitude[:,order[0]].max()>0.:
                    result[f"{region['channel_rank']}-quarter{quarter+1}"]=int(near[order[0]])
        return result

    def trace(self,anchor,surface,frame,*,upstream=True):
        q=frame["moment_flow"];depth=surface["depth"]
        seen=set();legs=[];breaks=0;water_faces=0
        f=int(anchor)
        if q[f]==0:return dict(legs=[],gaps=0,water_faces=0)
        def ends(f):
            a,b=map(int,self.faces[f,:2])
            return (a,b) if q[f]>0 else (b,a)
        def interval(side):
            t,j,k=side
            return depth[t,[j,k]]
        def node(key,t):
            a,b=self.xyz[list(key)]
            return a+t*(b-a)
        def edge_point(fid):
            a,b=self.faces[fid,:2]
            key=tuple(sorted(map(int,self.faces[fid,2:])))
            first=self.cell(int(a))[0][fid];v=interval(first);sides=[first]
            if b>=0:
                second=self.cell(int(b))[0][fid];w=interval(second);sides.append(second)
                lo,hi=shared_span(v,w,.01)
            else:lo,hi=interval_above(v[0]-.01,v[1]-.01);w=v
            if hi<=lo:return None
            t=.5*(lo+hi)
            return node(key,t),float(min(v[0]+t*(v[1]-v[0]),w[0]+t*(w[1]-w[0]))),tuple((*s,t) for s in sides)

        while True:
            donor,receiver=ends(f);c=donor if upstream else receiver
            if c<0 or c in seen:break
            seen.add(c)
            external,internal,surveyed=self.cell(c)
            choices=[j for j in external if j!=f and q[j]!=0 and (ends(j)[1] if upstream else ends(j)[0])==c]
            if not choices:break
            choices.sort(key=lambda j:(-abs(q[j]),j))
            first=edge_point(f)
            graph={}
            for key,(l,r) in internal:
                left,right=interval(l),interval(r)
                lo,hi=shared_span(left,right,.01)
                if hi<=lo:continue
                t=.5*(lo+hi);common=float(min(left[0]+t*(left[1]-left[0]),right[0]+t*(right[1]-right[0])))
                p=(node(key,t),common,((*l,t),(*r,t)))
                graph.setdefault(l[0],[]).append((r[0],p));graph.setdefault(r[0],[]).append((l[0],p))
            start=external[f][0]
            back={start:None};queue=deque([start])
            while queue:
                t=queue.popleft()
                for other,point in graph.get(t,()):
                    if other not in back:back[other]=(t,point);queue.append(other)
            chosen=None
            if first is not None:
                for cand in choices:
                    if external[cand][0] not in back:continue
                    last=edge_point(cand)
                    if last is not None:
                        chosen=cand;break
            if chosen is None:
                breaks+=1;legs.append(None);f=choices[0];continue
            t=external[chosen][0];chain=[(t,last)]
            while back[t] is not None:
                t,p=back[t];chain.append((t,p))
            prev=first
            for t,end in reversed(chain):
                length=float(np.linalg.norm((end[0]-prev[0])[[0,2]]))
                if length>1e-9:
                    bid=int(surface["body"][t])
                    large=bid>=0 and surface["lakes"][bid,1]>=surface["lake_area_m2"]
                    layer=(int(surface["kind"][t]),float(surface["spill"][t]),bool(large))
                    legs.append(Leg(prev,end,length,(layer,),surveyed,c,float(min(abs(q[f]),abs(q[chosen]))),t,
                                    ((f,float(np.sign(q[f]))),(chosen,float(np.sign(q[chosen]))))))
                prev=end
            water_faces+=1;f=chosen
        return dict(legs=legs,gaps=breaks,water_faces=water_faces)

    def along(self,anchor,surface,frame):
        up=self.trace(anchor,surface,frame,upstream=True)
        down=self.trace(anchor,surface,frame,upstream=False)
        legs=[None if l is None else replace(l,p=l.q,q=l.p) for l in reversed(up["legs"])]
        return dict(legs=legs+down["legs"],gaps=up["gaps"]+down["gaps"],water_faces=up["water_faces"]+down["water_faces"])


def common_path(path,observations):
    """A fixed physical polyline must still pass water in the same direction on every independently observed date."""
    legs=[]
    for l in path["legs"]:
        if l is None:
            legs.append(None);continue
        least=l.flow;heights=[l.p[1],l.q[1]];layers=list(l.layers)
        for surface,frame in observations:
            least=min(least,*(sign*frame["moment_flow"][f] for f,sign in l.faces))
            if least<=0:break
            t=l.triangle;body=surface["body"][t]
            layers.append((int(surface["kind"][t]),float(surface["spill"][t]),
                           bool(body>=0 and surface["lakes"][body,1]>=surface["lake_area_m2"])))
            for i,point in enumerate((l.p,l.q)):
                for face,a,b,fraction in point[2]:
                    h=surface["depth"][face]
                    heights[i]=min(heights[i],float(h[a]+fraction*(h[b]-h[a])))
        if least<=0 or min(heights)<=.01:
            legs.append(None)
        else:
            legs.append(replace(l,p=(l.p[0],heights[0],l.p[2]),q=(l.q[0],heights[1],l.q[2]),
                                layers=tuple(layers),flow=float(least)))
    return dict(legs=legs)


def water_class(l,bed):
    retained=[kind in (2,4) or bed<sill for kind,sill,_ in l.layers]
    large=any(wet and large for wet,(_,_,large) in zip(retained,l.layers))
    channel=all(kind==1 and not wet for wet,(kind,_,_) in zip(retained,l.layers))
    return any(retained),large,channel


def channel_beyond(legs,index,direction,inside):
    distance=0.
    for i in range(index+direction,len(legs) if direction>0 else -1,direction):
        l=legs[i]
        if l is None:return None
        # Use a whole source leg in the measured channel as the witness.
        low=water_class(l,min(l.p[0][1],l.q[0][1]))
        if low[1]:return None
        if low[2] and l.surveyed and l.cell not in inside:
            return dict(cell=l.cell,distance_m=distance,flow_m3s=l.flow,xz=l.p[0][[0,2]].tolist())
        distance+=l.length
    return None


def deep_segments(path,level):
    """Keep connected in-channel/backwater witnesses separate from independent large lakes."""
    groups=[];current=None
    legs=path["legs"]
    for at,leg in enumerate(legs):
        if leg is None:
            current=None;continue
        p,q=leg.p,leg.q
        lo,hi=interval_above(p[1]-level,q[1]-level)
        if hi<=lo:
            current=None;continue
        breaks=[lo,hi]
        for _,sill,_ in leg.layers:
            if np.isfinite(sill) and p[0][1]!=q[0][1]:
                crossing=(sill-p[0][1])/(q[0][1]-p[0][1])
                if lo<crossing<hi:breaks.append(crossing)
        breaks=sorted(set(breaks))
        for a,b in zip(breaks,breaks[1:]):
            left=p[0]+a*(q[0]-p[0]);right=p[0]+b*(q[0]-p[0])
            retained,in_lake,channel=water_class(leg,.5*(left[1]+right[1]))
            if current is None or not current["open"] or a==lo and lo>0. or current["large_lake"]!=in_lake:
                current=dict(begin_xz=left[[0,2]].tolist(),end_xz=None,length_m=0.,retained_m=0.,surveyed_m=0.,
                                     channel_m=0.,large_lake=in_lake,cells=set(),min_face_flow_m3s=leg.flow,max_depth_m=level,
                                     first=at,last=at,xyz=[left.tolist()])
                groups.append(current)
            span=(b-a)*leg.length
            current["length_m"]+=span;current["end_xz"]=right[[0,2]].tolist();current["cells"].add(leg.cell)
            current["last"]=at;current["xyz"].append(right.tolist())
            current["min_face_flow_m3s"]=min(current["min_face_flow_m3s"],leg.flow)
            current["max_depth_m"]=max(current["max_depth_m"],p[1]+a*(q[1]-p[1]),p[1]+b*(q[1]-p[1]))
            if retained:current["retained_m"]+=span
            if leg.surveyed:current["surveyed_m"]+=span
            if channel:current["channel_m"]+=span
            current["open"]=b<hi or hi==1 and q[1]>level
    for group in groups:
        group.pop("open")
        cells=group["cells"]
        group["upstream"]=channel_beyond(legs,group.pop("first"),-1,cells)
        group["downstream"]=channel_beyond(legs,group.pop("last"),1,cells)
        group["cells"]=len(cells)
        group["river_pool"]=bool(not group["large_lake"] and group["cells"]>=2 and group["surveyed_m"]>0 and
                                group["upstream"] and group["downstream"])
        group["end_to_end_m"]=float(np.linalg.norm(np.asarray(group["begin_xz"])-group["end_xz"]))
    return sorted(groups,key=lambda g:-g["end_to_end_m"])
