"""在相同世界坐标取样。所有水陆交点都来自带符号的原生深度。"""
import numpy as np

def ribbon_position(r,s):
    knots=np.asarray(r["stations"]);spacing=r["spacing"];t=np.clip((s-knots[0,0])/spacing,0,len(knots)-1)
    j=np.minimum(t.astype(int),len(knots)-2);f=t-j;g=1.-f
    return g*g*(1.+2*f)*knots[j,2]+f*f*(3.-2*f)*knots[j+1,2]+f*g*g*knots[j,3]-f*f*g*knots[j+1,3]


def select_ribbon(meta,site):
    choices=[]
    for i,r in enumerate(meta.get("ribbons",[])):
        x,z,dx,dz=r["frame"];px,pz=site.center-[x,z];s=px*dx+pz*dz
        along=np.clip(s,r["stations"][0][0],r["stations"][-1][0]);cross=ribbon_position(r,np.asarray([along]))[0]
        near=np.array([x+along*dx+cross*dz,z+along*dz-cross*dx])
        distance=np.linalg.norm(near-site.center)
        if site.key in ("original","upper") and i==0:return i
        if site.key=="lower" and i==2:return i
        if distance<=site.span/2:choices.append((distance,i))
    return min(choices)[1] if choices else None


def profile(core,draw,r):
    knots=r["stations"];s=.5*(knots[0][0]+knots[-1][0]);n=ribbon_position(r,np.array([s]))[0]
    x,z,dx,dz=r["frame"];center=np.array([x+s*dx+n*dz,z+s*dz-n*dx]);width=301
    step=2*r["width"]/(width-1);physical=np.arange(-(width//2),width//2+1)*step
    xy=draw.xyz[draw.local][:,[0,2]]-center
    projected=np.column_stack((width/2+(xy[:,0]*dz-xy[:,1]*dx)/step,
          .5+(xy[:,0]*dx+xy[:,1]*dz)/step,np.ones(len(xy)),draw.xyz[draw.local,1]))
    ids,w,_=core.bank_survey_raster(np.ascontiguousarray(projected),draw.indices,np.empty((0,3)),width,1)
    mask=ids[0]>=0;owner=draw.ids[ids[0,mask]];b=np.column_stack((1.-w[0,mask].sum(1),w[0,mask]));corners=draw.topo["triangles"][owner,:3]
    def values(v):
        a=np.full(width,np.nan);a[mask]=np.einsum("ij,ij->i",v,b)
        return [round(float(k),5) if np.isfinite(k) else None for k in a]
    ground=values(draw.xyz[corners,1]);rock=values(draw.nodes[corners,2])
    def water(surface):
        depth=values(surface["depth"][owner]);return [g+h if h is not None and h>0 else None for g,h in zip(ground,depth)]
    return physical.round(4).tolist(),ground,rock,water


def crossings(draw,r,surface=None,trace=False,level=None):
    x,z,dx,dz=r["frame"];knots=np.asarray(r["stations"])
    s=np.arange(np.ceil(knots[0,0]+r["spacing"]),np.floor(knots[-1,0]-r["spacing"])+.1,1.)
    if len(s)<5:return None
    tris=draw.tri;xyz=draw.xyz[tris];xx=xyz[:,:,0]-x;zz=xyz[:,:,2]-z
    along=xx*dx+zz*dz;normal=xx*dz-zz*dx
    d=(r["datum"] if level is None else level)-xyz[:,:,1] if surface is None else surface["depth"][draw.ids]
    wet=(d.max(1)>0)&(d.min(1)<=0)
    if not wet.any():return dict(samples=len(s),found=0,turn_p95=None,turn_max=None,guide_max=None)
    depth=d[wet];a=along[wet];n=normal[wet]
    endpoints=np.zeros((len(a),2,2));counts=np.zeros(len(a),dtype="i4")
    slope_n=(a[:,1]-a[:,0])*(depth[:,2]-depth[:,0])-(a[:,2]-a[:,0])*(depth[:,1]-depth[:,0])
    det=(a[:,1]-a[:,0])*(n[:,2]-n[:,0])-(n[:,1]-n[:,0])*(a[:,2]-a[:,0])
    toward=np.sign(slope_n)*np.sign(det)
    for j,k in ((0,1),(1,2),(2,0)):
        ids=np.flatnonzero((depth[:,j]>0)!=(depth[:,k]>0));f=depth[ids,j]/(depth[ids,j]-depth[ids,k])
        endpoints[ids,counts[ids],0]=a[ids,j]+f*(a[ids,k]-a[ids,j])
        endpoints[ids,counts[ids],1]=n[ids,j]+f*(n[ids,k]-n[ids,j]);counts[ids]+=1
    expected=ribbon_position(r,s);measured=np.full(len(s),np.nan);multiple=0
    p,q=endpoints[:,0],endpoints[:,1]
    for i,at in enumerate(s):
        ids=np.flatnonzero((counts==2)&((p[:,0]<=at)!=(q[:,0]<=at)))
        if r.get("rise"):ids=ids[toward[ids]==-r["rise"]]
        values=p[ids,1]+(q[ids,1]-p[ids,1])*(at-p[ids,0])/(q[ids,0]-p[ids,0])
        values=values[np.abs(values-expected[i])<=r["width"]]
        if len(values):measured[i]=values[np.abs(values-expected[i]).argmin()];multiple+=int(len(values)>1)
    # Compare turns over two metres on either side, independently of how
    # many native triangles were needed for that stretch of coast.
    previous=np.degrees(np.arctan2(measured[2:-2]-measured[:-4],2.))
    following=np.degrees(np.arctan2(measured[4:]-measured[2:-2],2.))
    angles=np.abs(following-previous);angles=angles[np.isfinite(angles)]
    finite=np.isfinite(measured)
    result=dict(samples=len(s),found=int(finite.sum()),multiple=multiple,turn_samples=len(angles),
                turn_p95=float(np.percentile(angles,95)) if len(angles) else None,turn_max=float(angles.max()) if len(angles) else None,
                guide_max=float(np.max(np.abs(measured[finite]-expected[finite]))) if finite.any() else None)
    if trace:
        result["s_m"]=s.tolist();result["bank_m"]=[float(v) if np.isfinite(v) else None for v in measured]
    return result


def edge_steps(draw,surface):
    # At an actual physical control edge, one side with >1 cm of water
    # while the opposite side is dry is measurable independently of colour.
    if not hasattr(draw,"edge_sides"):
        tri=draw.tri;size=len(draw.xyz);pieces=[]
        for j,k in ((0,1),(1,2),(2,0)):
            a,b=tri[:,j],tri[:,k];flip=a>b
            pieces.append(np.column_stack((np.minimum(a,b).astype("i8")*size+np.maximum(a,b),
                draw.ids,np.where(flip,k,j),np.where(flip,j,k))))
        all_sides=np.concatenate(pieces);order=np.argsort(all_sides[:,0]);ordered=all_sides[order]
        ix=np.flatnonzero(ordered[:-1,0]==ordered[1:,0]);left,right=ordered[ix],ordered[ix+1]
        keep=draw.topo["triangles"][left[:,1],3]!=draw.topo["triangles"][right[:,1],3]
        left,right=left[keep],right[keep];u=left[:,0]//size;v=left[:,0]%size
        p=draw.site.project(draw.xyz[u]);q=draw.site.project(draw.xyz[v]);change=q[:,:2]-p[:,:2]
        lo=np.zeros(len(p));hi=np.ones(len(p))
        for axis,extent in enumerate((draw.site.width,draw.site.height)):
            finite=np.abs(change[:,axis])>1e-10
            first=np.divide(-p[:,axis],change[:,axis],out=np.zeros(len(p)),where=finite)
            last=np.divide(extent-p[:,axis],change[:,axis],out=np.ones(len(p)),where=finite)
            lo=np.maximum(lo,np.minimum(first,last));hi=np.minimum(hi,np.maximum(first,last))
            hi[(~finite)&((p[:,axis]<0)|(p[:,axis]>extent))]=0.
        # Perspective-correct the clipping fractions in the original camera.
        def phys(f):
            v=np.clip(f,0.,1.);return v*q[:,2]/((1.-v)*p[:,2]+v*q[:,2])
        keep=hi>lo
        draw.edge_sides=left[keep,1:],right[keep,1:],np.linalg.norm(draw.xyz[u][:,[0,2]]-draw.xyz[v][:,[0,2]],axis=1)[keep],phys(lo)[keep],phys(hi)[keep]
    left,right,length,lo,hi=draw.edge_sides
    def span(a,b):
        cross=np.divide(a,a-b,out=np.zeros(len(a)),where=a!=b)
        return np.where(a>0,0.,np.where(b>0,cross,0.)),np.where(b>0,1.,np.where(a>0,cross,0.))
    out=0.
    for l,rgt in ((left,right),(right,left)):
        d=surface["depth"];a,b=span(d[l[:,0],l[:,1]]-.01,d[l[:,0],l[:,2]]-.01)
        c,e=span(-d[rgt[:,0],rgt[:,1]],-d[rgt[:,0],rgt[:,2]])
        # An exactly dry edge has zero stored height along its full length.
        exact=(d[rgt[:,0],rgt[:,1]]==0)&(d[rgt[:,0],rgt[:,2]]==0);c[exact]=0.;e[exact]=1.
        out+=float(length@np.maximum(0.,np.minimum(np.minimum(b,e),hi)-np.maximum(np.maximum(a,c),lo)))
    return out
