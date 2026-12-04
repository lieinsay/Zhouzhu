"""在原机位外延的三个真实过水断面上量流量、湿宽与主流位置。"""
import numpy as np


# At v4's registered shot the through-going river crosses these three native
# eastings. The full cut continues beyond the image to catch any new course.
EASTINGS=(23800.,23900.,24000.)
Z_MIN,Z_MAX=-33000.,-31800.


def interval_above(a,b):
    if min(a,b)>=0. and max(a,b)>0.:return 0.,1.
    if max(a,b)<=0.:return 0.,0.
    crossing=a/(a-b)
    return (0.,crossing) if a>0. else (crossing,1.)


class ValleySections:
    def __init__(self,topo,camera):
        from audit_shape import footprint
        self.xyz=topo["xyz"]
        tri=topo["triangles"]
        self.tri=tri[:,:3]
        xy=self.xyz[:,[0,2]]
        p=xy[self.tri]
        ab=p[:,1]-p[:,0];ac=p[:,2]-p[:,0]
        self.area=.5*abs(ab[:,0]*ac[:,1]-ab[:,1]*ac[:,0])
        self.inside=footprint(self.xyz,camera)[self.tri].all(axis=1)
        owners=tri[:,3]
        center_x=np.bincount(owners,weights=self.area*p[:,:,0].mean(axis=1))/np.bincount(owners,weights=self.area)
        a,b,u,v=topo["faces"].T
        middle=(xy[u,1]+xy[v,1])*.5
        self.cuts={}
        # Index only the source triangles that touch one of these lines.
        registry={}
        for x in EASTINGS:
            on=(abs(xy[u,0]-x)<1e-6)&(abs(xy[v,0]-x)<1e-6)&(middle>Z_MIN)&(middle<Z_MAX)&(b>=0)
            face_ids=np.flatnonzero(on)
            face_ids=face_ids[np.argsort(middle[face_ids])]
            spans=[]
            for f in face_ids:
                left,right=int(u[f]),int(v[f])
                if xy[left,1]>xy[right,1]:left,right=right,left
                ends=(float(xy[left,1]),float(xy[right,1]))
                if spans and abs(spans[-1][1]-ends[0])>1e-6:
                    raise ValueError("断面跨过了缺少原生控制面的空隙")
                spans.append(ends);registry[tuple(sorted((left,right)))]=[]
            if not spans or abs(spans[0][0]-Z_MIN)>1e-6 or abs(spans[-1][1]-Z_MAX)>1e-6:
                raise ValueError("原生过水边没有完整覆盖登记的跨谷线")
            direction=np.sign(center_x[b[face_ids]]-center_x[a[face_ids]])
            if not np.all(abs(direction)==1):raise ValueError("断面的过水方向不确定")
            self.cuts[int(x)]=(face_ids,np.asarray(spans),direction,[])
        nearby=(abs(xy[:,0]-23900.)<260)&(xy[:,1]>Z_MIN-160)&(xy[:,1]<Z_MAX+160)
        for t in np.flatnonzero(nearby[self.tri].all(axis=1)):
            ids=self.tri[t]
            for j,k in ((0,1),(1,2),(2,0)):
                key=tuple(sorted((int(ids[j]),int(ids[k]))))
                if key not in registry:continue
                if xy[ids[j],1]>xy[ids[k],1]:j,k=k,j
                registry[key].append((t,j,k))
        for faces,_,_,sides in self.cuts.values():
            for f in faces:
                pair=registry[tuple(sorted((int(u[f]),int(v[f]))))]
                if len(pair)!=2:raise ValueError("断面边缺少两侧的原生水面三角形")
                sides.append(pair)

    def observe(self,surface,frame):
        from audit_shape import wet_triangle
        depth=surface["depth"]
        inside=self.inside;area=self.area[inside]
        water={}
        for d in (0.,.01,.05,.20,.50,1.):
            fraction,_=wet_triangle(depth[inside]-d)
            water[str(d)]=float(area@fraction)
        _,mean=wet_triangle(depth[inside])
        result=dict(area_m2=float(area.sum()),wet_m2=water,volume_m3=float(area@mean),sections={})
        for easting,(faces,spans,direction,sides) in self.cuts.items():
            dz=spans[:,1]-spans[:,0]
            q=frame["moment_flow"][faces]*direction
            west=float(np.maximum(-q,0.).sum());east=float(np.maximum(q,0.).sum())
            downstream=np.maximum(q if east>=west else -q,0.)
            total=float(downstream.sum());acc=np.cumsum(downstream)
            def quantile(p):
                if total<=0:return None
                amount=p*total;i=int(np.searchsorted(acc,amount))
                return float(spans[i,1]-(acc[i]-amount)*dz[i]/downstream[i])
            profile=[];wet_width=0.;deep_width=0.
            for i,((t,j,k),(s,l,m)) in enumerate(sides):
                da,db=depth[t,[j,k]],depth[s,[l,m]]
                for d in (.01,.50):
                    start,end=interval_above(da[0]-d,da[1]-d)
                    a,b=interval_above(db[0]-d,db[1]-d)
                    length=dz[i]*max(0.,min(end,b)-max(start,a))
                    if d==.01:wet_width+=length
                    else:deep_width+=length
                # The transect sees both sides of the same physical edge.
                h=self.xyz[self.tri[t,[j,k]],1]
                profile.append([*spans[i],*h,*da,*db,float(q[i])])
            q10,q50,q90=(quantile(p) for p in (.1,.5,.9))
            bounds=None
            if total>0:
                low,high=np.searchsorted(acc,[.1*total,.9*total])
                bounds=[float(max(0.,spans[high,0]-spans[low,1])),float(spans[high,1]-spans[low,0])]
            result["sections"][str(easting)]=dict(west_m3s=west,east_m3s=east,net_m3s=east-west,
                central_80_m=q90-q10 if total>0 else None,positions_m=[q10,q50,q90],
                central_80_bounds_m=bounds,wet_width_1cm_m=wet_width,wet_width_50cm_m=deep_width,profile=profile)
        return result
