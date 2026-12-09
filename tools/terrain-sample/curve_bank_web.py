"""把网页曲线源的裸床、定高切面和各自原生回放投到相同的相机。"""
import argparse
import json
from pathlib import Path
import re
import tempfile
import time

import numpy as np
from PIL import Image

from channel_states import file_sha
from curve_bank_readings import crossings,edge_steps,profile,ribbon_position,select_ribbon
from curve_bank_trial import BASE,DAYS,KINDS,ORIGIN,WORK,bed_source,physical_run
from lowflow_history import CAMERA,save_json
from shore_maps import ShoreMaps


WIDTH=960
WATER=np.array([[174,211,197],[120,186,183],[64,155,166],[35,121,150],[28,86,131],[34,56,105]])
LEVELS=np.log1p(np.array([0.,.035,.15,.5,1.5,4.])/.02)


def jsonable(a):
    if isinstance(a,np.ndarray):return a.tolist()
    if isinstance(a,np.generic):return a.item()
    raise TypeError(type(a))


def write_image(directory,name,rgb,assets):
    if not re.fullmatch(r"[a-z0-9-]+",name):raise ValueError("无效的验收图名称")
    path=directory/(name+".png")
    with tempfile.NamedTemporaryFile(dir=directory,suffix=".png",delete=False) as f:
        tmp=Path(f.name)
    try:
        Image.fromarray(rgb).save(tmp,compress_level=4)
        tmp.replace(path)
    finally:tmp.unlink(missing_ok=True)
    assets[path.name]=file_sha(path);return path.name


def water_color(d):
    return np.stack([np.interp(np.log1p(np.maximum(0.,d)/.02),LEVELS,c) for c in WATER.T],axis=-1).astype("u1")


class Site:
    def __init__(self,key,label,center,span,datum,orientation="plan",height=576):
        self.key=key;self.label=label;self.center=np.asarray(center);self.span=span;self.datum=datum
        self.orientation=orientation;self.width=WIDTH;self.height=height
        self.camera=json.loads(CAMERA.read_bytes());self.projection=ShoreMaps(None,"",self.camera,np.asarray(ORIGIN))
        if orientation=="camera":
            x,y,r,b=self.camera["rect"];self.height=round(WIDTH*(b-y)/(r-x))
        if orientation in ("bank","bank_mid"):self.height=round(WIDTH*588/1200)

    def project(self,xyz):
        if self.orientation=="camera":
            x,y,r,b=self.camera["rect"];xy=self.projection.screen(xyz,False)*WIDTH/(r-x)
            z=(xyz-self.camera["eye"])@self.projection.axes[2]
            inv=np.divide(1.,z,out=np.full(len(z),-1.),where=z>0.)
            return np.column_stack((xy,inv,inv))
        if self.orientation=="bank":xy=self.projection.screen(xyz,True)*WIDTH/1200.
        elif self.orientation=="bank_mid":
            xy=((xyz[:,[0,2]]-self.center)@self.projection.horizontal)*(self.width/self.span)*[1.,-1.]+[self.width*.5,self.height*.5]
        else:xy=(xyz[:,[0,2]]-self.center)*self.width/self.span+[self.width*.5,self.height*.5]
        return np.column_stack((xy,np.ones(len(xyz)),xyz[:,1]))


def sites(meta,g):
    paths=g["vertices"];bends=g["controls"];kinds=g["kind"][bends[:,0].astype(int)];active=g["transferred"]>0
    lake=meta["lake"];lx,hx,lz,hz=lake["bounds"]
    close=np.linalg.norm(paths[:,:2]-ORIGIN,axis=1)
    # Source stations are selected once, before the candidate weather replay.
    level=float(paths[close.argmin(),2])
    out=[Site("original","原机位",ORIGIN,775,level,"camera"),
         Site("upper","截图上方河岸",ORIGIN,120,level,"bank")]
    if len(meta.get("ribbons",[]))>2:
        r2=meta["ribbons"][2];k2=np.asarray(r2["stations"]);s2=.5*(k2[0,0]+k2[-1,0])
        n2=float(ribbon_position(r2,np.array([s2]))[0]);rx,rz,rdx,rdz=r2["frame"]
        out.append(Site("lower","下缘独立湿边",(rx+s2*rdx+n2*rdz,rz+s2*rdz-n2*rdx),120.,float(r2["datum"]),"bank_mid"))
    out.append(Site("lake","完整湖岸",((lx+hx)/2,(lz+hz)/2),max(hx-lx,(hz-lz)*WIDTH/576)*1.12,min(lake["level_m"],lake["spill_m"])))
    probes={}
    for key,label,mask in (("river","流水河段",(kinds==1)&(bends[:,4]<30000)),
                            ("bend","放大软土弯岸",kinds==1),("lakeshore","放大湖岸",kinds==2),
                            ("axis","地形河心",(kinds==0)&(bends[:,4]<30000))):
        ids=np.flatnonzero(mask&active)
        if not len(ids):continue
        i=int(ids[np.abs(bends[ids,9]).argmax()]);row=bends[i]
        index=int(g["offsets"][int(row[0])])+int(row[1]);site=Site(key,label,row[4:6],max(12.,row[8]*5.),float(paths[index,2]))
        probes[key]=i;out.append(site)
    if len(meta["windows"])>2:
        x,z,hx,hz=meta["windows"][2];center=((x+hx)/2,(z+hz)/2)
        nearest=np.linalg.norm(paths[:,:2]-center,axis=1).argmin()
        out.append(Site("rock","露岩岸",center,85.,float(paths[nearest,2])))
    # Hold these lookouts to the largest turn between measured bank stations,
    # before inspecting the candidate water. The original camera always stays available.
    for key,role in (("bend",1),("lakeshore",2)):
        options=[]
        for r in meta.get("ribbons",[]):
            if r["kind"]!=role:continue
            knots=np.array(r["stations"]);angles=np.arctan(np.diff(knots[:,1])/np.diff(knots[:,0]))
            if len(angles)<2:continue
            j=int(np.abs(np.diff(angles)).argmax());options.append((abs(angles[j+1]-angles[j]),r,j+1))
        if not options:continue
        _,r,j=max(options,key=lambda row:row[0]);s,n=r["stations"][j][:2];x,z,dx,dz=r["frame"]
        selected=Site(key,"放大软土弯岸" if role==1 else "放大湖岸",(x+s*dx+n*dz,z+s*dz-n*dx),
                      max(25.,3.2*r["spacing"]),r["datum"])
        out=[selected if site.key==key else site for site in out]
    return out,probes


class SurveyImage:
    def __init__(self,core,site,topo,nodes):
        self.core=core;self.site=site;self.topo=topo
        xyz=topo["xyz"];tri=topo["triangles"][:,:3]
        distance=1500 if site.orientation=="camera" else site.span*1.5+170.
        near=(np.abs(xyz[:,[0,2]]-site.center)<distance).all(1)
        ids=np.flatnonzero(near[tri].any(1))
        local,rev=np.unique(tri[ids],return_inverse=True);indices=np.ascontiguousarray(rev.reshape(-1,3),dtype="i4")
        coords=site.project(xyz[local])
        bounds=coords[indices,:2]
        keep=((bounds.max(1)>[-2,-2])&(bounds.min(1)<[site.width+2,site.height+2])).all(1)
        self.ids=ids[keep];self.tri=tri[self.ids];self.xyz=xyz;self.nodes=nodes
        self.local=local;self.indices=np.ascontiguousarray(indices[keep])
        idmap,weights,rank=core.bank_survey_raster(np.ascontiguousarray(coords),self.indices,np.empty((0,3)),site.width,site.height)
        self.on=idmap>=0;self.face=idmap[self.on];self.weights=np.column_stack((1.-weights[self.on].sum(1),weights[self.on]))
        self.rank=rank;self.ground_y=np.full(idmap.shape,np.nan)
        self.ground_y[self.on]=self.interp(xyz[:,1]);self.cover=np.full(idmap.shape,np.nan);self.cover[self.on]=self.interp(nodes[:,3])
        p=xyz[self.tri];normals=np.cross(p[:,1]-p[:,0],p[:,2]-p[:,0]);normals*=np.sign(normals[:,1,None])
        normals/=np.linalg.norm(normals,axis=1)[:,None]
        shade=np.clip(.68+.30*(normals@[-.42,.80,-.42]),.35,1.)[self.face]
        bare=np.exp(-np.maximum(0.,self.cover[self.on])/.15)
        earth=np.array([219.,204.,161.])*(1.-bare[:,None])+np.array([185.,182.,158.])*bare[:,None]
        rgb=np.full((*idmap.shape,3),[222,222,208],dtype="u1")
        rgb[self.on]=(earth*shade[:,None]).astype("u1")
        self.ground=rgb

    def interp(self,field):
        return np.einsum("ij,ij->i",field[self.tri[self.face]],self.weights)

    def slice(self):
        d=self.site.datum-self.ground_y
        wet=(d>0)&self.on;rgb=self.ground.copy();rgb[wet]=water_color(d[wet]);return rgb

    def water(self,surface):
        d=surface["depth"][self.ids]
        if self.site.orientation!="camera":
            depths=np.einsum("ij,ij->i",d[self.face],self.weights)
            values=np.full(self.on.shape,np.nan);values[self.on]=depths
        else:
            use=d.max(1)>0;water=self.xyz[self.tri[use]].copy();water[:,:,1]+=d[use]
            coords=np.ascontiguousarray(self.site.project(water.reshape(-1,3)))
            faces=np.arange(len(water)*3,dtype="i4").reshape(-1,3)
            ids,weights,rank=self.core.bank_survey_raster(coords,faces,np.ascontiguousarray(d[use]),self.site.width,self.site.height)
            visible=(ids>=0)&(rank>=self.rank-8*np.finfo(float).eps*np.maximum(1e-8,np.abs(rank)))
            w=np.column_stack((1.-weights[visible].sum(1),weights[visible]))
            values=np.full(self.on.shape,np.nan);values[visible]=np.einsum("ij,ij->i",d[use][ids[visible]],w)
        wet=values>0;rgb=self.ground.copy();rgb[wet]=water_color(values[wet])
        return rgb


def curve_overlay(site,g):
    vertices=g["vertices"];offsets=g["offsets"]
    controls={(int(b[0]),int(b[1])):i for i,b in enumerate(g["controls"])}
    lines=[]
    for i,(lo,hi) in enumerate(zip(offsets,offsets[1:])):
        path=vertices[lo:hi];coords=site.project(path[:,[0,2,1]])[:,:2]
        if (coords.max(0)<0).any() or (coords.min(0)>[site.width,site.height]).any():continue
        original=coords.round(2).tolist();candidate=[];fixed=[];count=len(path)
        for k,v in enumerate(path):
            found=controls.get((i,k))
            if found is None or g["transferred"][found]<=0:
                candidate.append(original[k])
                if found is not None or v[3]<=0:fixed.append(original[k])
                continue
            row=g["controls"][found];a=row[2:4];b=row[6:8];p=path[(k-1)%count];q=path[(k+1)%count]
            fa=np.linalg.norm(a-v[:2])/np.linalg.norm(p[:2]-v[:2]);fb=np.linalg.norm(b-v[:2])/np.linalg.norm(q[:2]-v[:2])
            ya=v[2]+fa*(p[2]-v[2]);yb=v[2]+fb*(q[2]-v[2]);t=np.linspace(0,1,13)
            xy=(1.-t[:,None])**2*a+2*t[:,None]*(1.-t[:,None])*v[:2]+t[:,None]**2*b
            y=np.interp(t,[0,.5,1],[ya,v[2],yb])
            candidate.extend(site.project(np.column_stack((xy[:,0],y,xy[:,1])))[:,:2].round(2).tolist())
        lines.append(dict(kind=int(g["kind"][i]),closed=bool(g["closed"][i]),old=original,new=candidate,unchecked=fixed))
    return lines


def ribbon_overlay(site,ribbons,axes):
    lines=[]
    for r in ribbons:
        x,z,dx,dz=r["frame"];knots=np.array(r["stations"]);s=np.linspace(knots[0,0],knots[-1,0],12*(len(knots)-1)+1)
        def project(at,n):
            return site.project(np.column_stack((x+at*dx+n*dz,np.full(len(at),r["datum"]),z+at*dz-n*dx)))[:,:2]
        curve=project(s,ribbon_position(r,s))
        if (curve.max(0)<0).any() or (curve.min(0)>[site.width,site.height]).any():continue
        lines.append(dict(kind=r["kind"],ribbon=True,closed=False,old=project(knots[:,0],knots[:,1]).round(2).tolist(),
                          new=curve.round(2).tolist(),unchecked=[]))
    for axis in axes:
        l=ribbons[axis["left"]];r=ribbons[axis["right"]];sta=np.array(axis["stations"])
        s=np.linspace(sta[0,0],sta[-1,0],12*(len(sta)-1)+1);x,z,dx,dz=l["frame"]
        frac=ribbon_position(dict(stations=np.column_stack((sta[:,0],sta[:,1],sta[:,1],sta[:,2])).tolist(),spacing=l["spacing"]),s)
        a=ribbon_position(l,s);b=ribbon_position(r,s);n=a+frac*(b-a)
        curve=site.project(np.column_stack((x+s*dx+n*dz,np.full(len(s),l["datum"]),z+s*dz-n*dx)))[:,:2]
        if (curve.max(0)<0).any() or (curve.min(0)>[site.width,site.height]).any():continue
        a=np.asarray(l["stations"])[:,1];b=np.asarray(r["stations"])[:,1];n=a+sta[:,1]*(b-a)
        observed=site.project(np.column_stack((x+sta[:,0]*dx+n*dz,np.full(len(n),l["datum"]),z+sta[:,0]*dz-n*dx)))[:,:2]
        lines.append(dict(kind=0,ribbon=True,closed=False,old=observed.round(2).tolist(),new=curve.round(2).tolist(),unchecked=[]))
    return lines


def publish(args):
    source,mesh,topo,parents,meta=bed_source(args.base,args.work,args.native,args.subdivisions,args.tolerance)
    from skyisle_gen import _core
    with np.load(args.work/"guides.npz",allow_pickle=False) as loaded:g={k:loaded[k] for k in loaded.files}
    dest=args.output;dest.mkdir(parents=True,exist_ok=True)
    candidates,probes=sites(meta,g)
    table=[];assets={};renderers={};profiles={};selected_ribbons={}
    for site in candidates:
        idx=select_ribbon(meta,site)
        if idx is not None:selected_ribbons[site.key]=dict(meta["ribbons"][idx])
    for key,m,t in (("old",source.mesh,source.topo),("new",mesh,topo)):
        nodes=m.state()["nodes"]
        for si,site in enumerate(candidates):
            if key=="old":
                table.append(dict(id=site.key,label=site.label,width=site.width,height=site.height,span=site.span,datum=site.datum,
                    center=site.center.tolist(),lines=curve_overlay(site,g)+ribbon_overlay(site,meta.get("ribbons",[]),meta.get("section_axes",[])),
                    images={},dates={},readings={}))
            draw=SurveyImage(_core,site,t,nodes);row=table[si]
            for variant,image in (("bed",draw.ground),("slice",draw.slice())):
                row["images"][key+"_"+variant]=write_image(dest,f"{site.key}-{key}-{variant}",image,assets)
            renderers[key,site.key]=draw
            ribbon=selected_ribbons.get(site.key)
            if ribbon:
                x,ground,rock,water=profile(_core,draw,ribbon)
                if key=="old":
                    row["section"]=dict(x=x,days={},datum=ribbon["datum"])
                    mid=len(x)//2
                    if not ribbon.get("rise") and ground[mid+3] is not None and ground[mid-3] is not None:
                        ribbon["rise"]=1 if ground[mid+3]>ground[mid-3] else -1
                row["section"][key]=ground;row["section"][key+"_rock"]=rock
                profiles[key,site.key]=water
                row["readings"].setdefault("slice",{})[key]=crossings(draw,ribbon,trace=True,level=site.datum)
                # Same geographical reach for the displayed count, station and survey span.
                row["station_spacing_m"]=ribbon["spacing"];row["withheld_offset_m"]=ribbon["holdout_max_m"]
            print("已投影源床面",key,site.key,flush=True)
    report=dict(version=3,revision=meta["topo_sha256"]+"-4",seed=42,node=6068,island=1,seconds=27000,source=meta,sites=table,assets=assets,days=[],
                camera_sha256=file_sha(CAMERA),guide_labels=KINDS)
    def save():
        # All panels and both source images for a date have been written before
        # readers acquire this immutable publication.
        save_json(dest/"report.json",report)
    save()
    modeled=physical_run(source,mesh,parents,args.work)
    if not np.array_equal(modeled.topo["triangles"][:,:3],topo["triangles"][:,:3]) or not np.array_equal(modeled.topo["xyz"],topo["xyz"]):
        raise ValueError("水量单元改变了岸坡的几何")
    for site in candidates:renderers["new",site.key].topo=modeled.topo
    report["hydraulic"]=dict(reference_bed=source.bed_sha,candidate_bed=modeled.bed_sha,
        reference_cells=source.topo["cell_count"],candidate_cells=modeled.topo["cell_count"],weather=source.weather_sha,days={})
    for day in args.days:
        limit=time.monotonic()+args.wait_seconds
        while not (modeled.cache/f"day{day}.npz").is_file() and time.monotonic()<limit:time.sleep(3)
        frame=modeled.read(day)
        if frame is None:continue
        for key,run,actual in (("old",source,source.read(day)),("new",modeled,frame)):
            if actual is None:raise ValueError("缺少源参考观测")
            report["hydraulic"]["days"].setdefault(str(day),{})[key]=dict(surface_m3=float(actual["moment_volume"].sum()),
                ground_m3=float(actual["stocks"].sum()),seconds=27000,
                snapshot_sha256=file_sha(run.cache/f"day{day}.npz"))
            surface=run.surface(actual)
            for site,row in zip(candidates,table,strict=True):
                draw=renderers[key,site.key];rgb=draw.water(surface)
                row["dates"].setdefault(str(day),{})[key]=write_image(dest,f"{site.key}-{key}-day{day}",rgb,assets)
                ribbon=selected_ribbons.get(site.key)
                if ribbon:
                    row["section"]["days"].setdefault(str(day),{})[key]=profiles[key,site.key](surface)
                    row["readings"].setdefault(str(day),{})[key]=crossings(draw,ribbon,surface,trace=True)
                row.setdefault("edge_steps",{}).setdefault(str(day),{})[key]=edge_steps(draw,surface)
        report["days"].append(day);save();print("网页版真实水情就绪",day,flush=True)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--base",type=Path,default=BASE);p.add_argument("--work",type=Path,required=True)
    p.add_argument("--native",type=Path,required=True);p.add_argument("--output",type=Path,required=True)
    p.add_argument("--subdivisions",type=int,default=8);p.add_argument("--tolerance",type=float,default=.025)
    p.add_argument("--days",nargs="+",type=int,default=list(DAYS));p.add_argument("--wait-seconds",type=int,default=0)
    a=p.parse_args();publish(a)
