"""复查固定上岸的生成阶段、两档网距、独立河湖岸作用及同日水面。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np
from matplotlib.tri import LinearTriInterpolator, Triangulation

from prepare import ROOT, REFORMED_PROFILE, sample_config, shore_config, verify_package
from verify_creep import read_opening, sha, shoreline

VIEW=ROOT/"tools/terrain-view/evidence/shore"
CENTER=np.array([23950.,-32350.])
PHASES=("0-registered","1-earlycreep","1-weather","1-incision","1-dryload","1-lakefill","1-repose")


def collect_trace(folder, refinement, axes, output):
    """Input is the read-only native stage dump. Nodes are keyed by their source IDs."""
    prefix=folder/("stages"+str(refinement))/("2-"+str(refinement)+"-")
    def read(stage):
        return np.fromfile(str(prefix)+stage+".bin","<f8").reshape(-1,13)
    first=read(PHASES[0])
    xy=(first[:,1:3]-CENTER)@axes
    tri=np.searchsorted(first[:,0],np.fromfile(str(prefix)+PHASES[0]+".tri","<i4").reshape(-1,3))
    tri=tri[(abs(xy)<[88.,62.]).all(axis=1)[tri].all(axis=1)]
    ids,inverse=np.unique(tri,return_inverse=True)
    height=[]
    for stage in PHASES:
        rows=read(stage)
        np.testing.assert_array_equal(rows[ids,:3],first[ids,:3])
        height.append(rows[ids,3:5])
    np.savez_compressed(output,xz=first[ids,1:3],tri=inverse.reshape(-1,3).astype("<i4"),
                        top_floor=read("1-earlycreep")[ids,5:7],
                        phases=PHASES,rock_soil=np.stack(height))


def departure(interpolate):
    x,y=np.meshgrid(np.arange(-58.,2.,.5),np.arange(10.,29.,.5))
    values=[interpolate(x+dx,y) for dx in (-3.125,0.,3.125)]
    if any(np.ma.getmaskarray(a).any() for a in values):
        raise ValueError("固定锯齿窗口缺少源数据")
    d=values[1]-(values[0]+values[2])*.5
    return float(np.sqrt(np.mean(d*d)))


def window_relief(xy,tri,height):
    """Exact PL extrema inside the displayed 120 × 58.8 m rectangle."""
    from formation_figure import positive
    half=np.array([60.,29.4])
    faces=xy[tri]
    overlap=((faces.min(axis=1)<half)&(faces.max(axis=1)>-half)).all(axis=1)
    lo,hi=np.inf,-np.inf
    for ids in tri[overlap]:
        p=np.column_stack((xy[ids],height[ids]))
        for axis,limit in enumerate(half):
            for sign in (-1.,1.):
                if not len(p):break
                clipped=positive(np.column_stack((p,limit+sign*p[:,axis])),3)
                p=clipped[:,:3] if len(clipped) else clipped
        if len(p)>=3:
            lo=min(lo,float(p[:,2].min()))
            hi=max(hi,float(p[:,2].max()))
    return hi-lo


class Bed:
    def __init__(self,group,axes,lake_anchor=None):
        from audit_shape import read_config
        from skyisle_gen.web.water_source import Archive,published_bed
        self.folder=group/"watershed"
        self.stamp=json.loads((group/"stamp.json").read_bytes())
        f=self.folder/"bed-1.bin"
        mesh=published_bed(Archive(f,b"ZWB1",6068,self.stamp["run"]["island_sha1"]),1,read_config(self.folder))
        s=mesh.view_mesh()
        xy=(s["xyz"][:,[0,2]]-CENTER)@axes
        tri=s["triangles"][:,:3]
        tri=tri[(abs(xy)<[1200.,1000.]).all(axis=1)[tri].all(axis=1)]
        ids,indices=np.unique(tri,return_inverse=True)
        local_xy=xy[ids];local_tri=indices.reshape(-1,3);heights=s["xyz"][ids,1]
        triangles=Triangulation(*local_xy.T,local_tri)
        self.interp=LinearTriInterpolator(triangles,heights)
        self.meta=dict(bed_sha256=sha(f),bed_bytes=f.stat().st_size,
                       generator=self.stamp["generator"]["commit"],config_sha1=self.stamp["run"]["config_sha1"],
                       departure_m=departure(self.interp),site_height_m=float(self.interp(-30.,20.)),
                       window_relief_m=window_relief(local_xy,local_tri,heights))
        if lake_anchor is not None:
            xyz=s["xyz"];all_tri=s["triangles"][:,:3]
            candidates=[]
            for face,weights in containing(xyz[:,[0,2]],all_tri,np.asarray(lake_anchor)):
                corners=all_tri[face];h=xyz[corners,1]
                lowest=int(corners[h.argmin()])
                pool=mesh.depression_at(lowest)
                candidates.append(max(0.,float(pool["spill_level_m"]-h@weights)) if len(pool["nodes"]) else 0.)
            self.meta["old_lake_anchor_storage_depth_m"]=max(candidates)


def legacy_stages(trace, axes, old):
    with np.load(trace,allow_pickle=False) as data:
        np.testing.assert_array_equal(data["phases"],PHASES)
        xy=(data["xz"]-CENTER)@axes
        t=Triangulation(*xy.T,data["tri"])
        phases=data["rock_soil"]
        # The final local stage is required to reproduce the published bed.
        np.testing.assert_allclose(phases[-1].sum(axis=1),old.interp(*xy.T),rtol=0.,atol=1e-7)
        return [departure(LinearTriInterpolator(t,p.sum(axis=1))) for p in phases]


def two_columns(trace):
    with np.load(trace,allow_pickle=False) as data:
        rows=[]
        for point in ([23900.,-32350.],[23912.5,-32350.]):
            i=np.argmin(np.linalg.norm(data["xz"]-point,axis=1))
            np.testing.assert_allclose(data["xz"][i],point,rtol=0.,atol=1e-7)
            pre,post=data["rock_soil"][1:3,i]
            rows.append(dict(xz_m=point,rock_change_m=float(post[0]-pre[0]),
                             soil_change_m=float(post[1]-pre[1]),rock_below_strat_top_m=float(data["top_floor"][i,0]-pre[0])))
        return rows


def tips(interp,level):
    # Same 0.5 m transects in the western comb; find its ascending equal-height crossing.
    x=np.arange(-57.75,.01,.5)
    y=np.arange(0.,29.401,.05)
    h=interp(*np.meshgrid(x,y))-level
    bank=np.full(len(x),np.nan)
    for i in range(len(x)):
        k=np.flatnonzero((h[:-1,i]<0)&(h[1:,i]>=0))
        if len(k)==1:
            j=k[0];bank[i]=y[j]-.05*h[j,i]/(h[j+1,i]-h[j,i])
    peaks=np.flatnonzero((bank[1:-1]<bank[:-2])&(bank[1:-1]<bank[2:]))+1
    return dict(crossings=int(np.isfinite(bank).sum()),tips_m=x[peaks].tolist(),pitch_m=np.diff(x[peaks]).tolist())


def containing(xy,tri,site):
    points=xy[tri]
    ids=np.flatnonzero(((points.min(axis=1)<=site+1e-8)&(points.max(axis=1)>=site-1e-8)).all(axis=1))
    for k in ids:
        a,b,c=points[k]
        uv=np.linalg.solve(np.column_stack((b-a,c-a)),site-a)
        weights=np.r_[1-uv.sum(),uv]
        if weights.min()>=-1e-8:
            yield k,weights


def wet_transects(topo,surface,camera):
    """Intersect the actual positive-depth polygons with the 240 original cross-bank lines."""
    from formation_figure import positive
    s,c=np.sin(camera["yaw"]),np.cos(camera["yaw"])
    xy=(topo["xyz"][:,[0,2]]-CENTER)@np.array([[c,-s],[-s,-c]])
    tri=topo["triangles"][:,:3]
    keep=(abs(xy)<[135.,100.]).all(axis=1)
    xs=np.arange(-59.75,60.,.5);height=29.4
    intervals=[[] for _ in xs]
    for k in np.flatnonzero(keep[tri].all(axis=1)&(surface["depth"].max(axis=1)>0)):
        p=positive(np.column_stack((xy[tri[k]],surface["depth"][k])),2)
        if len(p)<3:continue
        edges=np.roll(p,-1,axis=0)
        for j in np.flatnonzero((xs>=p[:,0].min())&(xs<p[:,0].max())):
            cut=(p[:,0]<=xs[j])!=(edges[:,0]<=xs[j])
            a,b=p[cut],edges[cut]
            y=a[:,1]+(b[:,1]-a[:,1])*(xs[j]-a[:,0])/(b[:,0]-a[:,0])
            if len(y)>=2 and min(y.max(),height)>max(0.,y.min()):
                intervals[j].append((max(0.,y.min()),min(y.max(),height)))
    dry=full=0;upper=np.full(len(xs),np.nan)
    for j,spans in enumerate(intervals):
        merged=[]
        for a,b in sorted(spans):
            if merged and a<=merged[-1][1]+1e-7:
                merged[-1][1]=max(merged[-1][1],b)
            else:merged.append([a,b])
        if not merged:dry+=1
        elif len(merged)==1 and merged[0][0]<=1e-7:
            if merged[0][1]>=height-1e-7:full+=1
            else:upper[j]=merged[0][1]
    return dict(count=len(xs),entirely_wet=full,entirely_dry=dry,mixed=len(xs)-full-dry,
                single_upper_water_exit=int(np.isfinite(upper).sum()))


def opening_sites(topo,surface,camera,interior):
    from audit_shape import footprint
    xyz=topo["xyz"];xy=xyz[:,[0,2]];tri=topo["triangles"][:,:3]
    rows={"upper_wet_transects":wet_transects(topo,surface,camera)}
    for name,site in (("upper_bank",CENTER),("old_lake_interior",np.asarray(interior))):
        reads=[]
        for k,w in containing(xy,tri,site):
            reads.append(max(0.,float(surface["depth"][k]@w)))
        rows[name]=dict(xz_m=site.tolist(),depth_range_m=[min(reads),max(reads)])
    face=np.flatnonzero(footprint(xyz,camera)[tri].all(axis=1)&(surface["body"]>=0))
    body=surface["body"][face]
    head=surface["lakes"][body,3]-xyz[tri[face],1].mean(axis=1)
    depth=np.minimum(head,surface["depth"][face].mean(axis=1))
    eligible=(surface["lakes"][body,1]>=surface["lake_area_m2"])&(depth>0)
    if not eligible.any():
        rows["nearest_lake"]=None
        return rows
    face,body,depth=face[eligible],body[eligible],depth[eligible]
    centers=xy[tri[face]].mean(axis=1)
    nearest=body[np.argmin(np.linalg.norm(centers-CENTER,axis=1))]
    interior=centers[np.argmax(np.where(body==nearest,depth,-np.inf))]
    rows["nearest_lake"]=shoreline(topo,surface,camera,CENTER,interior)
    return rows


def independent_basin(group,site):
    from audit_shape import read_config
    from skyisle_gen.web.water_source import Archive,published_bed
    sig=json.loads((group/"stamp.json").read_bytes())["run"]["island_sha1"]
    folder=group/"watershed"
    mesh=published_bed(Archive(folder/"bed-1.bin",b"ZWB1",6068,sig),1,read_config(folder))
    topo=mesh.view_mesh();xyz=topo["xyz"];xy=xyz[:,[0,2]];tri=topo["triangles"][:,:3]
    for k,w in containing(xy,tri,np.asarray(site)):
        nodes=tri[k];low=nodes[xyz[nodes,1].argmin()]
        pool=mesh.depression_at(int(low));level=pool["spill_level_m"]
        if xyz[nodes,1]@w>=level or not len(pool["nodes"]):
            continue
        member=np.zeros(len(xyz),dtype=bool);member[pool["nodes"]]=True
        z=xyz[tri,1]
        cut=tri[(member[tri].any(axis=1))&(z.min(axis=1)<level)&(z.max(axis=1)>=level)]
        gap=np.inf;vertex=None
        for f in cut:
            end=[]
            for u,v in zip(f,np.roll(f,-1)):
                if (xyz[u,1]<level)!=(xyz[v,1]<level):
                    end.append(xy[u]+(xy[v]-xy[u])*((level-xyz[u,1])/(xyz[v,1]-xyz[u,1])))
            if len(end)!=2:
                continue
            a,b=end;d=b-a
            p=a+np.clip((CENTER-a)@d/(d@d),0.,1.)*d if d@d else a
            dist=np.linalg.norm(p-CENTER)
            if dist<gap:
                gap=dist;vertex=p
        return dict(present=True,spill_m=level,nearest_xz_m=vertex.tolist() if vertex is not None else None)
    return dict(present=False)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root",type=Path,default=ROOT/"build/terrain-sample-v5")
    p.add_argument("--old",type=Path,default=ROOT/"build/terrain-sample-v4")
    p.add_argument("--output",type=Path,default=VIEW)
    p.add_argument("--cold",type=Path,help="核对从空库存重放到同一时刻的独立群目录")
    p.add_argument("--replay-stages",type=Path,help="从原生生成阶段观测更新登记的锯齿窗口")
    args=p.parse_args()
    out=args.output;out.mkdir(exist_ok=True,parents=True)
    sys.path.insert(0,str(ROOT/"extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str((args.root/"native").resolve()))
    from skyisle_gen import _core
    from audit_shape import EVIDENCE
    from shore_maps import ShoreMaps,change_map,section_comparison
    camera=json.loads((EVIDENCE/"registration.json").read_bytes())
    yaw=camera["yaw"];s,c=np.sin(yaw),np.cos(yaw)
    axes=np.array([[c,-s],[-s,-c]])
    report=dict(seed=42,group=6068,island=1,day=85,seconds=27000,camera=camera,
                site_xz_m=CENTER.tolist(),stencil_length_m=6.25,stencil_samples=4560,
                phases=PHASES,stages={},beds={},opening={},controls={})
    previous=json.loads((VIEW.parent/"formation-6068.json").read_bytes())["after"]
    fixed=previous["opening"]["fixed_lake"]
    old_profile=sample_config(REFORMED_PROFILE).encode()
    groups={"before":args.old/"groups/6068","before-fine":args.old/"fine/groups/6068","after":args.root/"groups/6068"}
    for key in ("weather","weather-fine","river","lake","fine"):
        groups[key]=args.root/"controls"/key/"groups/6068"
    beds={}
    for key,group in groups.items():
        bed=Bed(group,axes,fixed["seed_xz_m"]);beds[key]=bed;report["beds"][key]=bed.meta
        cfg=old_profile if key.startswith("before") else shore_config("full" if key=="after" else key)
        if key=="before-fine":
            cfg=cfg.replace(b"watershed.detail_refinement\t8.0",b"watershed.detail_refinement\t16.0")
        if (bed.folder/"config.tsv").read_text("utf8")!=cfg.decode():
            raise ValueError(f"{key} 的岩土、气候或调查设置与登记配置不同")
        bed.meta["old_level"]=tips(bed.interp,fixed["spill_m"])
        bed.meta["local_level"]=tips(bed.interp,bed.meta["site_height_m"])
        if key in ("river","lake","after","fine"):
            record=bed.stamp["direct_formation"][0]
            for kind in ("river","lake"):
                hits=record.get(kind+"_banks")
                if hits:
                    flux=hits["eroded_rock_m3"]+hits["eroded_loose_solid_m3"]
                    if flux<=0 or abs(flux-hits["settled_solid_m3"]-hits["exported_solid_m3"])>1e-6+1e-9*flux:
                        raise ValueError("岸边泥沙账不守恒")
                    assert (hits["inner_bar_solid_m3"]>0 if kind=="river" else hits["eroded_rock_m3"]==0.)
                    bed.meta[kind]=hits
                elif key in (kind,"after","fine"):
                    raise ValueError(f"{key} 缺少 {kind} 的原生交换记录")
            bed.meta["weather_substeps"]=record["shore_weather_substeps"]
    assert beds["before"].meta["bed_sha256"]==previous["bed_sha256"]
    assert len({beds[k].meta["generator"] for k in ("after","river","fine")})==1
    for n,key in ((8,"before"),(16,"before-fine")):
        trace=out/f"native-stages-{n}.npz" if args.replay_stages else VIEW/f"native-stages-{n}.npz"
        if args.replay_stages:
            collect_trace(args.replay_stages,n,axes,trace)
        report["stages"][str(n)]=legacy_stages(trace,axes,beds[key])
        if n==8:report["weather_columns"]=two_columns(trace)
    for key in ("before","after"):
        group=groups[key]
        verify_package(group,old_profile if key=="before" else shore_config("full"))
        class Frame:
            def add(self,unused,topo,surface):
                ShoreMaps(out,key,camera,CENTER).add(unused,topo,surface)
                self.sites=opening_sites(topo,surface,camera,fixed["seed_xz_m"])
        frame=Frame()
        opening=read_opening(group,camera,CENTER,fixed["seed_xz_m"],frame)
        opening["sites"]=frame.sites
        witness=frame.sites["nearest_lake"]
        if witness and witness["present"]:
            survey_key="before-fine" if key=="before" else "fine"
            opening["fine_basin_at_same_interior"]=independent_basin(groups[survey_key],witness["seed_xz_m"])
        report["opening"][key]=opening
        report["beds"][key]["package_bytes"]=sum(i.stat().st_size for i in group.rglob("*") if i.is_file())
    assert report["opening"]["before"]["weather_payload_sha256"]==report["opening"]["after"]["weather_payload_sha256"]
    assert report["opening"]["before"]["fixed_lake"]["present"]
    cold=args.cold or args.root/"weather-replay/groups/6068"
    if args.cold or (cold/"stamp.json").exists():
        verify_package(cold,shore_config("full"))
        report["cold_reproduction"]={}
        for file in ("bed-1.bin","weather.bin","state-1.bin"):
            fingerprint=sha(groups["after"]/"watershed"/file)
            assert sha(cold/"watershed"/file)==fingerprint
            report["cold_reproduction"][file]=fingerprint
    for n,key,control in ((8,"after","weather"),(16,"fine","weather-fine")):
        before_weather=report["stages"][str(n)][PHASES.index("1-earlycreep")]
        assert max(beds[k].meta["departure_m"] for k in (key,control))<before_weather
    old_pitch=beds["before"].meta["old_level"]["pitch_m"]
    fine_pitch=beds["before-fine"].meta["old_level"]["pitch_m"]
    assert old_pitch==[28.] and fine_pitch==[14.,14.]
    section_comparison(beds,out/"section.png")
    for tag,anchor,w,h in (("frame",(np.array(camera["bed_reference"])[[0,2]]-CENTER)@axes,775.,487.),
                            ("bank",np.zeros(2),120.,58.8)):
        # The controlled difference maps use equal geographic pixels, including
        # when bank retreat has changed the inventory of native triangles.
        nx=960;ny=round(nx*h/w)
        x,y=np.meshgrid(anchor[0]+((np.arange(nx)+.5)/nx-.5)*w,
                        anchor[1]+(.5-(np.arange(ny)+.5)/ny)*h)
        base=beds["weather"].interp(x,y)
        variants={k:beds[k].interp(x,y) for k in ("river","lake")}
        limit=max(.01,max(float(np.ma.abs(a-base).max()) for a in variants.values()))
        report["controls"][tag]=dict(limit_m=limit)
        for key,a in variants.items():
            report["controls"][tag][key]=change_map(base,a,out/f"{key}-{tag}.png",(w,h),limit)
    (out/"report.json").write_text(json.dumps(report,indent=2,ensure_ascii=False,allow_nan=False)+"\n",encoding="utf8")
    print(out/"report.json",flush=True)


if __name__=="__main__":
    main()
