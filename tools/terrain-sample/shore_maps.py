"""按登记的透视相机投影有限元原面，并在世界坐标中裁出实际水域。"""
import numpy as np
from PIL import Image, ImageColor
from formation_figure import COLORS, positive


class ShoreMaps:
    def __init__(self, output, name, camera, center):
        self.output,self.name,self.camera,self.center=output,name,camera,center
        yaw,pitch=camera["yaw"],camera["pitch"]
        s,c=np.sin(yaw),np.cos(yaw)
        t,v=np.sin(pitch),np.cos(pitch)
        self.axes=np.array([[c,0.,-s],[-s*t,v,-c*t],[-s*v,-t,-c*v]])
        self.horizontal=np.array([[c,-s],[-s,-c]])

    def screen(self, xyz, close):
        if close:
            xy=(xyz[:,[0,2]]-self.center)@self.horizontal
            return (xy/120.*[1.,-1.]+[.5,.245])*1200
        x,y,r,b=self.camera["rect"]
        xyz=(xyz-self.camera["eye"])@self.axes.T
        focal=.5*(b-y)/np.tan(np.radians(self.camera["vertical_fov_degrees"]*.5))
        return [(r-x)*.5,(b-y)*.5]+xyz[:,:2]*[focal,-focal]/xyz[:,2,None]

    def add(self, unused, topo, surface, *, views=("frame","bank"), layers=("ground","water","classes")):
        xyz=topo["xyz"]
        tri=topo["triangles"][:,:3]
        for close,tag in ((False,"frame"),(True,"bank")):
            if tag not in views:continue
            x,y,r,b=self.camera["rect"]
            size=(1200,588) if close else (r-x,b-y)
            projected=self.screen(xyz,close)
            # Restrict to the side of the camera facing the island.
            front=(xyz-self.camera["eye"])@self.axes[2]>0
            near=(abs(xyz[:,[0,2]]-self.center)<1500).all(axis=1)&front
            ids=np.flatnonzero(near[tri].all(axis=1))
            corners=projected[tri[ids]]
            ids=ids[((corners.max(axis=1)>=-2)&(corners.min(axis=1)<=np.asarray(size)+2)).all(axis=1)]
            points=xyz[tri[ids]]
            order=np.argsort(-((points.mean(axis=1)-self.camera["eye"])@self.axes[2]))
            normals=np.cross(points[:,1]-points[:,0],points[:,2]-points[:,0])
            normals*=np.sign(normals[:,1,None])
            normals/=np.linalg.norm(normals,axis=1)[:,None]
            light=normals@[-.36,.78,-.51]
            shades=(np.clip(.43+.48*light,.24,1.)[:,None]*[228,216,177]).astype("uint8")
            bg=np.array(ImageColor.getrgb("#b9b3a1"),"u1")
            ground=np.tile(bg,(size[1],size[0],1))
            classes=ground.copy();depth_rgb=ground.copy()
            rock_z=np.full(size[::-1],-np.inf);wet_z=rock_z.copy()
            elevations=np.full(size[::-1],np.nan)
            palette=np.array([ImageColor.getrgb(k) for k in ("#d1e6df","#a5d9cd","#63bbb9","#298398","#184d6e","#112f51")])
            knots=np.log1p(np.array([0.,.01,.1,1.,10.,100.])/.01)
            def raster(poly,kind=None):
                p=poly[:,:3].copy()
                if kind is not None:
                    p[:,1]+=poly[:,3]
                uv=self.screen(p,close)
                # Use the identical depth test for exposed ground, classified
                # water and the physical depth display. Sample at pixel centres.
                for j in range(1,len(uv)-1):
                    inds=[0,j,j+1];a,b,c=uv[inds]
                    x0,y0=np.maximum(np.floor(np.min([a,b,c],axis=0)).astype(int),0)
                    x1,y1=np.minimum(np.ceil(np.max([a,b,c],axis=0)).astype(int),size)
                    if x1<=x0 or y1<=y0:continue
                    ab,ac=b-a,c-a
                    det=ab[0]*ac[1]-ab[1]*ac[0]
                    if abs(det)<1e-12:continue
                    x=np.arange(x0,x1)[None,:]+.5-a[0];y=np.arange(y0,y1)[:,None]+.5-a[1]
                    u=(x*ac[1]-y*ac[0])/det;v=(ab[0]*y-ab[1]*x)/det
                    w=np.stack((1.-u-v,u,v))
                    hit=w.min(axis=0)>=-1e-9
                    if not hit.any():continue
                    h=p[inds,1]
                    if close:
                        rank=np.einsum('i,ijk->jk',h,w)
                    else:
                        dz=(p[inds]-self.camera["eye"])@self.axes[2]
                        w/=dz[:,None,None];rank=w.sum(axis=0);w/=rank
                    rows=slice(y0,y1);cols=slice(x0,x1)
                    if kind is None:
                        onrock=hit&(rank>=rock_z[rows,cols])
                        ground[rows,cols][onrock]=shades[ix]
                        rock_z[rows,cols][onrock]=rank[onrock]
                        elevations[rows,cols][onrock]=h@w[:,onrock]
                    # A clipped sub-polygon on the same plane can differ by
                    # a few ulps from the full water triangle at the same pixel.
                    tol=8*np.finfo(float).eps*np.maximum(np.abs(rank),1e-8)
                    visible=hit&(rank+tol>=wet_z[rows,cols])
                    if not visible.any():continue
                    wet_z[rows,cols][visible]=rank[visible]
                    if kind is None:
                        classes[rows,cols][visible]=shades[ix];depth_rgb[rows,cols][visible]=shades[ix]
                    else:
                        classes[rows,cols][visible]=ImageColor.getrgb(COLORS[kind])
                        d=np.maximum(0.,poly[inds,3]@w[:,visible])
                        scale=np.log1p(d/.01)
                        depth_rgb[rows,cols][visible]=np.column_stack([np.interp(scale,knots,k) for k in palette.T])
            for ix in order:
                i=ids[ix]
                raster(points[ix])
                d=surface["depth"][i]
                if max(d)<=0:
                    continue
                spill=surface["spill"][i]
                h=spill-points[ix,:,1] if np.isfinite(spill) else np.zeros(3)
                p=positive(np.column_stack((points[ix],d,h)),3)
                if len(p)<3:
                    continue
                kind=int(surface["kind"][i])
                raster(p,kind)
                body=surface["body"][i]
                if body>=0 and kind not in (2,4) and np.isfinite(spill):
                    retained=positive(p,4)
                    if len(retained)>=3:
                        raster(retained,2 if surface["lakes"][body,1]>=surface["lake_area_m2"] else 4)
            levels=np.floor(elevations/(.5 if close else 5.))
            lines=np.zeros(size[::-1],dtype=bool)
            lines[1:]=np.diff(levels,axis=0)!=0
            lines[:,1:]|=np.diff(levels,axis=1)!=0
            lines&=np.isfinite(levels)
            ground[lines]=(ground[lines]*.70).astype("u1")
            for kind,img in (("ground",ground),("water",depth_rgb),("classes",classes)):
                if kind in layers:Image.fromarray(img).save(self.output/f"{self.name}-{tag}-{kind}.png",optimize=True)


def change_map(before, after, path, extent, limit):
    """Matched world-space bed elevations at pixel centres, in metres."""
    from matplotlib.colors import LinearSegmentedColormap, SymLogNorm
    palette=LinearSegmentedColormap.from_list("banks",["#8b352d","#d1865f","#eeebd9","#75aba1","#155b64"])
    diff=np.ma.array(after-before)
    rgba=palette(SymLogNorm(linthresh=.01,vmin=-limit,vmax=limit)(diff),bytes=True)
    rgba[np.ma.getmaskarray(diff)]=[64,68,64,255]
    Image.fromarray(rgba).convert("RGB").save(path,optimize=True)
    good=diff.compressed()
    return dict(min_m=float(good.min()),max_m=float(good.max()),area_m2=extent[0]*extent[1],
                changed_over_1cm_fraction=float(np.mean(np.abs(good)>.01)))


def section_comparison(beds,path):
    from matplotlib import pyplot as plt
    plt.rcParams["font.sans-serif"]=["Microsoft YaHei","DejaVu Sans"]
    plt.rcParams["axes.unicode_minus"]=False
    x=np.arange(-58.,2.01,.25);y=np.full_like(x,20.)
    fig,panels=plt.subplots(1,2,sharex=True,sharey=True,figsize=(10,2.6),layout="constrained")
    for panel,title,coarse,fine in zip(panels,("改前","改后"),("before","after"),("before-fine","fine")):
        for key,name,color,linestyle in ((coarse,"12.5 米网距","#995b37","-"),(fine,"6.25 米网距","#226b72","--")):
            h=beds[key].interp
            offset=100.*(h(x,y)-.5*(h(x-3.125,y)+h(x+3.125,y)))
            panel.plot(x,offset,lw=1.6,label=name,color=color,linestyle=linestyle)
        panel.axhline(0,color="#888d81",lw=.6,zorder=0)
        panel.set(xlim=(x[0],x[-1]),xlabel="沿固定岸坡的距离（米）",title=title)
        panel.grid(axis="y",color="#d2d8d0",lw=.5)
        panel.spines[["right","top"]].set_visible(False)
    panels[0].set_ylabel("中点偏离直尺（厘米）")
    panels[0].legend(frameon=False,fontsize=8,loc="upper left")
    fig.savefig(path,dpi=145,facecolor="#fdfdf8")
    plt.close(fig)
