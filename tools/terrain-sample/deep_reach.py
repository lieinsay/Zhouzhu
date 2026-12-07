"""沿事先按河网长度选定的两条主支，逐段核对原生三角边上真实共湿的深水。"""
import numpy as np

from lowflow_reach import shared_span
from survey_island_water import longest_branch


class MainRiverSurvey:
    def __init__(self,topo,surface):
        self.xyz=topo["xyz"]
        self.regions={}
        self.edges={}
        n=len(self.xyz)
        xy=self.xyz[:,[0,2]]
        wanted={}
        for rid,region in enumerate(surface["catchments"],1):
            if not region["major_scale"] or region["channel_rank"]<=0:continue
            nodes=longest_branch(xy,surface["channels"],surface["vertex_catchment"],rid,vertex_ids=True)
            s=np.r_[0,np.cumsum(np.linalg.norm(np.diff(xy[nodes],axis=0),axis=1))]
            self.regions[rid]=(nodes,s,region["channel_rank"])
            for a,b in zip(nodes[:-1].tolist(),nodes[1:].tolist()):
                wanted[min(a,b)*n+max(a,b)]=(a,b)
        keys=np.array(sorted(wanted),dtype=np.int64)
        if not len(keys):return
        tri=topo["triangles"][:,:3]
        for j,l in ((0,1),(1,2),(2,0)):
            lo=np.minimum(tri[:,j],tri[:,l]).astype(np.int64)
            hi=np.maximum(tri[:,j],tri[:,l]);values=lo*n+hi
            at=np.searchsorted(keys,values).clip(0,len(keys)-1)
            for t in np.flatnonzero(keys[at]==values):
                a,b=wanted[int(values[t])]
                self.edges.setdefault((a,b),[]).append((int(t),j,l) if tri[t,j]==a else (int(t),l,j))

    def observe(self,surface):
        result=[]
        for rid,(nodes,station,rank) in self.regions.items():
            row=dict(rank=rank,length_m=float(station[-1]),levels={})
            for level in (1.,3.,4.):
                reaches=[]
                for i,(a,b) in enumerate(zip(nodes[:-1],nodes[1:])):
                    pair=self.edges.get((a,b),[])
                    if len(pair)!=2:continue
                    da,db=(surface["depth"][t,[j,k]] for t,j,k in pair)
                    lo,hi=shared_span(da,db,level)
                    if hi<=lo:continue
                    h=self.xyz[[a,b],1];breaks=[lo,hi]
                    for t,_,_ in pair:
                        sill=surface["spill"][t]
                        if np.isfinite(sill) and h[0]!=h[1]:
                            crossing=(sill-h[0])/(h[1]-h[0])
                            if lo<crossing<hi:breaks.append(crossing)
                    breaks=sorted(set(breaks))
                    for left,right in zip(breaks,breaks[1:]):
                        mid=(left+right)*.5;bed=h[0]+mid*(h[1]-h[0])
                        bodies=[surface["body"][t] for t,_,_ in pair if surface["body"][t]>=0 and
                                (surface["kind"][t] in (2,4) or bed<surface["spill"][t])]
                        large=any(surface["lakes"][q,1]>=surface["lake_area_m2"] for q in bodies)
                        begin=station[i]+left*(station[i+1]-station[i]);end=station[i]+right*(station[i+1]-station[i])
                        xz=self.xyz[[a,b]][:,[0,2]]
                        def point(t):return (xz[0]+t*(xz[1]-xz[0])).tolist()
                        if reaches and reaches[-1]["large_lake"]==large and abs(reaches[-1]["end_m"]-begin)<1e-8 and (
                                left>0 or min(da[0],db[0])>level and reaches[-1]["open_end"]):
                            rec=reaches[-1];rec["end_m"]=float(end);rec["end_xz"]=point(right)
                        else:
                            rec=dict(begin_m=float(begin),end_m=float(end),begin_xz=point(left),end_xz=point(right),
                                     large_lake=large,retained_length_m=0.)
                            reaches.append(rec)
                        rec["end_xz"]=point(right);rec["open_end"]=bool(right<1 or min(da[1],db[1])>level)
                        if bodies:rec["retained_length_m"]+=float(end-begin)
                for segment in reaches:
                    del segment["open_end"]
                    segment["length_m"]=segment["end_m"]-segment["begin_m"]
                row["levels"][str(level)]=sorted(reaches,key=lambda v:-v["length_m"])
            result.append(row)
        return sorted(result,key=lambda v:v["rank"])
