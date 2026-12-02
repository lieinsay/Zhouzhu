"""在原画幅、原湖内测点和同一天气下，对照两份正式生成的岩土与水面。"""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

ROOT=Path(__file__).resolve().parents[2]
WITNESSES=ROOT/'tools/terrain-view'


def sha(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()


def paths_from_segments(segments,locations):
    adjacent=defaultdict(list)
    for a,b in segments:
        adjacent[a].append(b);adjacent[b].append(a)
    visited=set()
    starts=[k for k,v in adjacent.items() if len(v)!=2]+list(adjacent)
    for start in starts:
        for following in adjacent[start]:
            route=[start];a,b=start,following
            while tuple(sorted((a,b))) not in visited:
                visited.add(tuple(sorted((a,b))))
                route.append(b)
                if len(adjacent[b])!=2 or b==start: break
                a,b=b,next(v for v in adjacent[b] if v!=a)
            if len(route)>1:
                yield np.array([locations[k] for k in route]),route[0]==route[-1]


def shoreline(topo,surface,camera,corner,interior):
    from audit_shape import EVIDENCE,footprint
    xyz=topo['xyz'];tri=topo['triangles'][:,:3];xy=xyz[:,[0,2]]
    # Select once on the published old frame: the most deeply submerged
    # whole triangle of the specific reported lake, inside the original shot.
    if interior is None:
        old=json.loads((EVIDENCE/'lake.json').read_bytes())[0]
        body=old['body']
        assert abs(surface['lakes'][body,1]-old['whole_area_m2'])<.01
        faces=np.flatnonzero((surface['body']==body)&footprint(xyz,camera)[tri].all(axis=1))
        depth=np.minimum(surface['depth'][faces],old['spill_m']-xyz[tri[faces],1]).min(axis=1)
        k=faces[np.argmax(depth)]
        assert depth.max()>0
        interior=xy[tri[k]].mean(axis=0)
    else:
        interior=np.asarray(interior)
        txy=xy[tri]
        candidates=np.flatnonzero(((txy.min(axis=1)<=interior)&(txy.max(axis=1)>=interior)).all(axis=1))
        body=-1
        for k in candidates:
            a,b,c=txy[k]
            weights=np.linalg.solve(np.stack((b-a,c-a)).T,interior-a)
            bary=np.r_[1-weights.sum(),weights]
            if bary.min()>=-1e-8 and surface['body'][k]>=0 and surface['depth'][k]@bary>0:
                candidate=int(surface['body'][k])
                if xyz[tri[k],1]@bary<surface['lakes'][candidate,3]:
                    body=candidate
                    break
        if body<0:return dict(present=False,seed_xz_m=interior.tolist())
    lake=surface['lakes'][body];level=float(lake[3])
    # Cut the actual triangles of this connected retained body at its own
    # sill. Opposing wet faces sharing an entire level edge cancel.
    locations={};multiplicity=defaultdict(int)
    for i in np.flatnonzero(surface['body']==body):
        nodes=tri[i];end=[]
        for j in range(3):
            u,v=sorted((int(nodes[j]),int(nodes[(j+1)%3])))
            hu,hv=xyz[[u,v],1]
            if (hu<level)==(hv<level): continue
            key=(u,u) if hu==level else (v,v) if hv==level else (u,v)
            locations[key]=xy[u]+((level-hu)/(hv-hu))*(xy[v]-xy[u])
            end.append(key)
        if len(end)==2 and end[0]!=end[1]:
            multiplicity[tuple(sorted(end))]+=1
    segments=[p for p,count in multiplicity.items() if count==1]
    def inside(points):
        return footprint(np.column_stack((points[:,0],np.zeros(len(points)),points[:,1])),camera)
    nearest=None;distance=np.inf;samples={12.5:[],25.:[]};within_length=0.
    for path,closed in paths_from_segments(segments,locations):
        steps=np.diff(path,axis=0);lengths=np.linalg.norm(steps,axis=1)
        valid=lengths>1e-9
        path=path[np.r_[True,valid]];steps=steps[valid];lengths=lengths[valid]
        if not len(lengths): continue
        fraction=np.clip(np.sum((corner-path[:-1])*steps,axis=1)/(lengths**2),0.,1.)
        points=path[:-1]+fraction[:,None]*steps
        loc=np.argmin(np.linalg.norm(points-corner,axis=1));gap=np.linalg.norm(points[loc]-corner)
        if gap<distance: nearest=points[loc];distance=gap
        within_length+=float(lengths[inside((path[:-1]+path[1:])*.5)].sum())
        along=np.r_[0.,np.cumsum(lengths)];total=along[-1]
        for span,turns in samples.items():
            if total<=2*span: continue
            centers=np.arange(.5 if closed else span+.5,total if closed else total-span,1.)
            def at(s):
                if closed:s=s%total
                return np.column_stack([np.interp(s,along,path[:,j]) for j in (0,1)])
            a,b,c=at(centers-span),at(centers),at(centers+span)
            good=inside(a)&inside(b)&inside(c)
            first,second=b[good]-a[good],c[good]-b[good]
            angle=np.degrees(np.arctan2(abs(first[:,0]*second[:,1]-first[:,1]*second[:,0]),(first*second).sum(axis=1)))
            turns.extend(angle.tolist())
    turns={str(k):dict(count=len(v),p90_deg=float(np.percentile(v,90)),
                fraction_45deg_or_more=float(np.mean(np.asarray(v)>=45.))) for k,v in samples.items() if v}
    return dict(present=True,seed_xz_m=interior.tolist(),body=body,area_m2=float(lake[1]),storage_m3=float(lake[2]),spill_m=level,
                nearest_xz_m=nearest.tolist() if nearest is not None else None,
                distance_from_old_corner_m=float(distance) if nearest is not None else None,
                in_frame_segment_length_m=within_length,turns=turns)


def bed_readings(group,controls,line,camera):
    from audit_shape import read_config,footprint
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive,published_bed
    stamp=json.loads((group/'stamp.json').read_bytes());folder=group/'watershed'
    f=folder/'bed-1.bin';signature=stamp['run']['island_sha1']
    bed=published_bed(Archive(f,b'ZWB1',6068,signature),1,read_config(folder))
    model=_core.TerrainStudy(bed)
    edges=np.asarray(controls['edges_xz_m'])
    coords=edges[:,0,None,:]+np.linspace(0,1,7)[None,:,None]*(edges[:,1,None,:]-edges[:,0,None,:])
    h=model.points(coords.reshape(-1,2).tolist())[:,1].reshape(-1,7)
    tolerance=controls['relief_resolution_m']
    flat=np.ptp(h,axis=1)<=tolerance
    adjacent=defaultdict(list)
    for i,(a,b) in enumerate(edges):
        adjacent[tuple(a)].append((b,i));adjacent[tuple(b)].append((a,i))
    angles=[]
    for point,branches in adjacent.items():
        if len(branches)!=2:continue
        (a,i),(b,j)=branches;u=a-point;v=b-point
        if abs(u@v)<=1e-9*np.linalg.norm(u)*np.linalg.norm(v):
            angles.append(dict(xz_m=list(point),range_m=float(np.ptp(h[[i,j]])),flat=bool(np.ptp(h[[i,j]])<=tolerance)))
    points=model.points(line.tolist())
    fixed={s['id']:s for s in json.loads((WITNESSES/'registered-6068.sections.json').read_bytes())['stations']}
    rock_line=np.asarray(fixed['rock']['line'])
    ledge=model.points(rock_line.tolist())
    spans=np.linalg.norm(np.diff(rock_line,axis=0),axis=1)
    grades=np.diff(ledge[:,1])/spans;rock_grades=np.diff(ledge[:,3])/spans
    pit=fixed['depression'];outlet=model.outlet(pit['x'],pit['z'],200.)
    # Compare true surface normals on both sides of covered interior edges
    # throughout the original camera footprint, without selecting by result.
    state=bed.state();nodes=state['nodes'];tri=state['triangles'][:,:3]
    xyz=nodes[:,[0,2,1]].copy();xyz[:,1]+=nodes[:,3]
    tri=tri[footprint(xyz,camera)[tri].all(axis=1)&(nodes[tri,3]>0).all(axis=1)]
    nt=len(tri);p=xyz[tri];norm=np.cross(p[:,1]-p[:,0],p[:,2]-p[:,0])
    norm*=np.sign(norm[:,1,None]);norm/=np.linalg.norm(norm,axis=1)[:,None]
    ends=np.sort(np.vstack([tri[:,[0,1]],tri[:,[1,2]],tri[:,[2,0]]]),axis=1)
    ids=np.lexsort((ends[:,1],ends[:,0]));pairs=np.where((ends[ids[:-1]]==ends[ids[1:]]).all(axis=1))[0]
    n,m=norm[ids[pairs]%nt],norm[ids[pairs+1]%nt]
    turns=np.degrees(np.arctan2(np.linalg.norm(np.cross(n,m),axis=1),(n*m).sum(axis=1)))
    return dict(bed_sha256=sha(f),bed_bytes=f.stat().st_size,formation=stamp['direct_formation'][0],
                section_heights_m=points[:,1].tolist(),section_rock_m=points[:,3].tolist(),
                section_relief_m=float(np.ptp(points[:,1])),flat_original_edges=int(flat.sum()),original_corners=angles,
                ledge_turn_deg=float(abs(np.diff(np.degrees(np.arctan(grades)))[0])),
                ledge_bedrock_turn_deg=float(abs(np.diff(np.degrees(np.arctan(rock_grades)))[0])),
                ledge_cover_m=(ledge[:,1]-ledge[:,3]).tolist(),depression_window_spill_m=outlet[0],
                depression_window_depth_m=outlet[2],
                covered_edges=len(turns),covered_edge_turn_p50_p90_deg=np.percentile(turns,[50,90]).tolist())


def connected_water(topo,depth,camera,minimum):
    """Join actual wet polygons across positive lengths on shared edges, including paths outside the frame."""
    from audit_shape import footprint,wet_triangle
    xyz=topo['xyz'];triangles=topo['triangles'][:,:3]
    active=np.flatnonzero(depth.max(axis=1)>minimum)
    tri=triangles[active];h=depth[active]-minimum
    parent=np.arange(len(tri));sizes=np.ones(len(tri),dtype=int)
    def root(i):
        while parent[i]!=i:
            parent[i]=parent[parent[i]];i=parent[i]
        return i
    keys=[];owners=[];starts=[];ends=[]
    for j,k in ((0,1),(1,2),(2,0)):
        faces=np.flatnonzero(np.maximum(h[:,j],h[:,k])>0)
        a,b=tri[faces,j],tri[faces,k]
        u=np.minimum(a,b);v=np.maximum(a,b)
        du=np.where(a==u,h[faces,j],h[faces,k]);dv=np.where(a==u,h[faces,k],h[faces,j])
        cut=np.divide(du,du-dv,out=np.zeros_like(du),where=(du>0)!=(dv>0))
        keys.append(u.astype('int64')*len(xyz)+v);owners.append(faces)
        starts.append(np.where(du>0,0.,cut));ends.append(np.where(dv>0,1.,cut))
    key=np.concatenate(keys);order=np.argsort(key);owner=np.concatenate(owners)
    start=np.concatenate(starts);end=np.concatenate(ends);a,b=order[:-1],order[1:]
    join=(key[a]==key[b])&(np.maximum(start[a],start[b])<np.minimum(end[a],end[b]))
    for i,j in zip(owner[a[join]],owner[b[join]],strict=True):
        u,v=root(i),root(j)
        if u==v:continue
        if sizes[u]<sizes[v]:u,v=v,u
        parent[v]=u;sizes[u]+=sizes[v]
    view=np.flatnonzero(footprint(xyz,camera)[tri].all(axis=1))
    points=xyz[tri[view]];ab=points[:,1]-points[:,0];ac=points[:,2]-points[:,0]
    area=.5*np.abs(ab[:,0]*ac[:,2]-ab[:,2]*ac[:,0])*wet_triangle(h[view])[0]
    totals=np.bincount([root(i) for i in view],weights=area)
    return dict(minimum_depth_m=minimum,wet_area_in_frame_m2=float(area.sum()),
                components_at_least_25m2=int((totals>=25).sum()),components_at_least_100m2=int((totals>=100).sum()),
                largest_component_in_frame_m2=float(totals.max()) if len(totals) else 0.)


def upper_bank_edges(topo,surface,camera,corner):
    """Measure wet/dry and colour jumps along mesh edges in the upper half of the 120 m close-up."""
    xyz=topo['xyz'];tri=topo['triangles'][:,:3]
    c,s=np.cos(camera['yaw']),np.sin(camera['yaw'])
    xy=(xyz[:,[0,2]]-corner)@np.array([[c,-s],[-s,-c]])
    lo=np.array([-60.,0.]);hi=np.array([60.,29.4])
    window=(xy[tri].max(axis=1)>=lo).all(axis=1)&(xy[tri].min(axis=1)<=hi).all(axis=1)
    def positive(a,b):
        if max(a,b)<=0:return 0.,0.
        if min(a,b)>=0:return 0.,1.
        t=a/(a-b)
        return (0.,t) if a>0 else (t,1.)
    def common(*intervals):
        return max(0.,min(x[1] for x in intervals)-max(x[0] for x in intervals))
    cells={};dry_total=wet_total=0.
    for i in np.flatnonzero(window):
        body=surface['body'][i];depth=surface['depth'][i]
        for j,k in ((0,1),(1,2),(2,0)):
            u,v=int(tri[i,j]),int(tri[i,k])
            if u>v:u,v,j,k=v,u,k,j
            a,b=xy[u],xy[v];delta=b-a
            clipping=[(0.,1.)]
            for axis in (0,1):
                if delta[axis]!=0.:
                    clipping.append(tuple(sorted(((lo[axis]-a[axis])/delta[axis],(hi[axis]-a[axis])/delta[axis]))))
                elif not lo[axis]<=a[axis]<=hi[axis]:
                    clipping.append((0.,0.))
            if not common(*clipping): continue
            wet=positive(depth[j],depth[k]);blue=(0.,0.)
            if body>=0 and surface['lakes'][body,1]>=surface['lake_area_m2']:
                if surface['kind'][i]==2:blue=wet
                elif np.isfinite(surface['spill'][i]):
                    under=positive(surface['spill'][i]-xyz[u,1],surface['spill'][i]-xyz[v,1])
                    blue=(max(wet[0],under[0]),min(wet[1],under[1]))
            if (u,v) not in cells:
                cells[u,v]=(wet,blue);continue
            other,other_blue=cells.pop((u,v))
            length=np.linalg.norm(delta);both=common(blue,other_blue,*clipping)
            for band,across in ((blue,other),(other_blue,wet)):
                overlaps=common(band,across,*clipping)
                wet_total+=length*max(0.,overlaps-both)
                dry_total+=length*max(0.,common(band,*clipping)-overlaps)
    return dict(lake_to_dry_mesh_edge_m=dry_total,lake_to_other_wet_mesh_edge_m=wet_total)


def read_opening(group,camera,corner,interior=None,figure=None):
    from audit_shape import read_config,measure
    from skyisle_gen.web.water_source import Archive,published_frame
    folder=group/'watershed';sig=json.loads((group/'stamp.json').read_bytes())['run']['island_sha1']
    mesh,frame,_,_,cfg=published_frame(folder,sig,read_config(folder),6068,1,85,27000.,lambda _:None,None)
    s=mesh.water_view_surface(cfg,frame['moment_stage'],frame['moment_volume'],frame['moment_flow'])
    counters=measure(mesh,frame,cfg,camera,False,s)
    topo=mesh.view_mesh()
    water=shoreline(topo,s,camera,corner,interior)
    if figure:figure.add(int(interior is not None),topo,s)
    return dict(day=85,seconds=27000.,fixed_lake=water,frame=counters['view'],island=counters['island'],
                connected_surface=[connected_water(topo,s['depth'],camera,d) for d in (0.,.01)],
                upper_120m_bank=upper_bank_edges(topo,s,camera,corner),
                state_sha256=sha(folder/'state-1.bin'),
                weather_payload_sha256=hashlib.sha256(Archive(folder/'weather.bin',b'ZWW1',6068,sig).raw).hexdigest())


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--candidate',type=Path,required=True);p.add_argument('--fine',type=Path,required=True)
    p.add_argument('--reference',type=Path,default=ROOT/'game/planet/terrain-sample-v3/groups/6068')
    p.add_argument('--native-dir',type=Path,required=True);p.add_argument('--output',type=Path,required=True)
    p.add_argument('--figure',type=Path,help='同时生成同一画幅的水域分类图')
    args=p.parse_args()
    sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(args.native_dir.resolve()))
    from skyisle_gen import _core
    from audit_shape import EVIDENCE
    camera=json.loads((EVIDENCE/'registration.json').read_bytes())
    ref=json.loads((EVIDENCE/'measurements.json').read_bytes())['revised']
    controls=json.loads((WITNESSES/'spill-contacts.json').read_bytes())
    a,b,c=np.asarray(ref['view']['full_spill_edge_shape']['nearest_right_angle']['xz_m'])
    line=np.stack((a,(a+b)*.5,b,(b+c)*.5,c))
    figure=None
    if args.figure:
        from formation_figure import FormationFigure
        figure=FormationFigure(camera,b)
    result=dict(seed=42,group=6068,island=1,original_section_xz_m=line.tolist())
    configs=[(g/'watershed/config.tsv').read_text('utf8').splitlines() for g in (args.reference,args.candidate,args.fine)]
    assert configs[0]==[s for s in configs[1] if not s.startswith('island\tnum\twatershed.direct_creep\t')]
    assert [s for s in configs[1] if s.startswith('island\tnum\twatershed.direct_creep\t')]==['island\tnum\twatershed.direct_creep\t1.0']
    assert [s.replace('watershed.detail_refinement\t16.0','watershed.detail_refinement\t8.0') for s in configs[2]]==configs[1]
    for name,g in (('before',args.reference),('after',args.candidate),('fine',args.fine)):
        row=bed_readings(g,controls,line,camera);result[name]=row
        if name!='before':
            assert row['formation']['hillslope_solid_transfer_m3']>0 and row['formation']['hillslope_substeps']>0
        if name=='fine': continue
        row['package_bytes']=sum(f.stat().st_size for f in g.rglob('*') if f.is_file())
        interior=result['before']['opening']['fixed_lake']['seed_xz_m'] if name=='after' else None
        row['opening']=read_opening(g,camera,b,interior,figure)
        lake=row['opening']['fixed_lake'];turns=row['opening']['frame']['full_spill_edge_shape']
        row['view']=dict(note=f"第 85 天 07:30 原画幅内，湖水和相邻湿面沿网格等高共边相接 {turns['full_edges']} 条，其中直角 {turns['right_angle_vertices']} 处。")
        if lake['present']:
            row['view']['spill_m']=lake['spill_m']
            if lake['nearest_xz_m']:
                x,z=lake['nearest_xz_m']
                row['view']['shore']=dict(id='current-shore',name='距原直角最近的湖岸',x=x,z=z,span=115,line=[[x-25,z],[x+25,z]])
    assert result['before']['bed_sha256']==controls['bed_sha256']
    assert result['before']['opening']['frame']['full_spill_edge_shape']['right_angle_vertices']==7
    assert result['before']['opening']['weather_payload_sha256']==result['after']['opening']['weather_payload_sha256']
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_text(json.dumps(result,ensure_ascii=False,indent=2,allow_nan=False)+'\n',encoding='utf8')
    if figure:
        args.figure.parent.mkdir(parents=True,exist_ok=True)
        figure.save(args.figure)
    print(args.output,flush=True)

if __name__=='__main__': main()
