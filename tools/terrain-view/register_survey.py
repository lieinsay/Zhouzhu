"""从两份独立成形的床面登记同址边、真实中点与覆土。保留空间留出的核对样本。"""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np

from serve import ROOT, HERE, native


def read(group,modules,island):
    _,archive,published=modules
    stamp=json.loads((group/'stamp.json').read_bytes())
    cfg=(group/'watershed/config.tsv').read_text('utf8')
    path=group/f'watershed/bed-{island}.bin'
    with path.open('rb') as stream:
        sha=hashlib.file_digest(stream,'sha256').hexdigest()
    terrain=published(archive(path,b'ZWB1',stamp['node'],stamp['run']['island_sha1']),island,{'num':{},'vec':{}})
    state=terrain.state()
    return stamp,cfg,sha,state['nodes'][:,:4].copy(),state['edges'].copy(),terrain


def sections(core,base,fine,nodes,edges,heights,hold,sha,fine_sha,friction):
    model=core.TerrainStudy(base,edges[~hold].tolist(),heights[~hold].tolist())
    fine_model=core.TerrainStudy(fine)
    mid=nodes[edges,:2].mean(axis=1)
    reading=model.points(mid.tolist())
    measured=(heights[:,1]-heights[:,0])*.5+(heights[:,1]-heights[:,2])*.5
    d=reading[:,8]
    eligible=(~hold)&(heights[:,3]>0)&(nodes[edges,3].min(axis=1)>0)&(np.abs(measured-d)<np.abs(measured))
    # An illustration selected from the fitted data; all withheld edges
    # are reported separately in the service, including the unsuccessful ones.
    stations=[]
    candidates=np.flatnonzero(eligible)
    if len(candidates):
        xy=nodes[edges[candidates],:2];tangent=xy[:,1]-xy[:,0]
        normal=np.column_stack((-tangent[:,1],tangent[:,0]))*.15
        probes=np.stack((mid[candidates]-normal,mid[candidates],mid[candidates]+normal),axis=1)
        q=model.points(probes.reshape(-1,2).tolist()).reshape(len(probes),3,-1)
        f=fine_model.points(probes.reshape(-1,2).tolist()).reshape(len(probes),3,-1)
        stable=(q[:,:,0].min(axis=1)>=0)&(f[:,:,0].min(axis=1)>=0)
        stable&=(q[:,:,4:6].max(axis=(1,2))<friction)&(f[:,:,4].max(axis=1)<friction)
        stable&=(np.minimum(q[:,:,1],q[:,:,2])-q[:,:,3]).min(axis=1)>0
        stable&=(f[:,:,1]-f[:,:,3]).min(axis=1)>0
        for mask,ident,label in ((stable,'mantle','覆土曲线'),(~stable,'steep-cover','陡坡覆土复查')):
            if not mask.any(): continue
            k=int(np.argmax(np.where(mask,np.abs(d[candidates]),-np.inf)));choice=candidates[k]
            x,z=mid[choice]
            stations.append(dict(id=ident,name=label,x=x,z=z,span=100,line=nodes[edges[choice],:2].tolist(),
                measured_departure_m=measured[choice],trial_departure_m=d[choice],
                largest_reference_slope_deg=float(q[k,:,4].max()),largest_trial_slope_deg=float(q[k,:,5].max()),
                fine_slope_deg=float(f[k,:,4].max()),loose_friction_deg=friction))

    # Find exposed edges with two independent cross-slope observations.
    # Prefer a corroborated change of rock type. Without one, report only
    # the measured exposed crease; its geological origin remains open.
    tri=base.view_mesh()['triangles'][:,:3]
    evidence=ROOT/'docs/water-evidence/20261202-terrain-shapes'
    identity=json.loads((evidence/'measurements.json').read_bytes())['revised']['source']
    if identity['files']['bed-1.bin']['sha256']==sha:
        import sys
        sys.path.insert(0,str(ROOT/'tools/terrain-sample'))
        from audit_shape import footprint
        h=nodes[:,2]+nodes[:,3]
        inside=footprint(np.column_stack((nodes[:,0],h,nodes[:,1])),json.loads((evidence/'registration.json').read_bytes()))
        lowest=np.full(len(nodes),np.inf)
        for i,j in ((0,1),(1,2),(2,0)):
            np.minimum.at(lowest,tri[:,i],h[tri[:,j]])
            np.minimum.at(lowest,tri[:,j],h[tri[:,i]])
        k=int(np.argmax(np.where(inside & np.isfinite(lowest),lowest-h,-np.inf)))
        x,z=nodes[k,:2]
        stations.append(dict(id='depression',name='反馈洼地',x=x,z=z,span=200,
                             line=[[x-45,z],[x+45,z]],node=k,neighbor_rise_m=lowest[k]-h[k]))
    bare=edges[(heights[:,3]==0)&(nodes[edges,3].max(axis=1)==0)]
    adjacent={tuple(sorted((int(u),int(v)))):[] for u,v in bare}
    for a,b,c in tri[nodes[tri,3].max(axis=1)==0]:
        for u,v,w in ((a,b,c),(b,c,a),(c,a,b)):
            pair=tuple(sorted((int(u),int(v))))
            if pair in adjacent:
                adjacent[pair].append(w)
    lines=[]
    for (u,v),opp in adjacent.items():
        if len(opp)!=2: continue
        a,b=nodes[[u,v],:2];center=(a+b)*.5;diff=b-a
        normal=np.array([-diff[1],diff[0]])/np.linalg.norm(diff)
        width=min(np.abs((nodes[opp,:2]-center)@normal).min(),np.linalg.norm(diff))*.25
        lines.append([center-normal*width,center,center+normal*width])
    if not lines:
        return dict(base_sha256=sha,fine_sha256=fine_sha,stations=stations)
    lines=np.array(lines);coords=lines.reshape(-1,2).tolist()
    a=model.points(coords).reshape(len(lines),3,-1);b=fine_model.points(coords).reshape(len(lines),3,-1)
    w=np.linalg.norm(lines[:,1]-lines[:,0],axis=1)
    def turn(q):
        return np.degrees(np.diff(np.arctan(np.diff(q[:,:,1],axis=1)/w[:,None]),axis=1)[:,0])
    ta,tb=turn(a),turn(b)
    good=(ta*tb>0)&(a[:,:,0].min(axis=1)>=0)&(b[:,:,0].min(axis=1)>=0)
    good&=(np.abs(a[:,:,1]-a[:,:,3]).max(axis=1)<1e-8)&(np.abs(b[:,:,1]-b[:,:,3]).max(axis=1)<1e-8)
    contact=(a[:,0,9]!=a[:,2,9])&(a[:,0,9]==b[:,0,9])&(a[:,2,9]==b[:,2,9])
    if np.any(good&contact): good&=contact
    if not good.any():
        return dict(base_sha256=sha,fine_sha256=fine_sha,stations=stations)
    j=int(np.argmax(np.where(good,np.minimum(abs(ta),abs(tb)),-np.inf)))
    x,z=lines[j,1]
    hard=dict(id='rock',name='露岩坡折',x=x,z=z,span=max(70.,w[j]*14),line=lines[j].tolist(),
              coarse_turn_deg=ta[j],fine_turn_deg=tb[j],lith_contact=bool(contact[j]),
              lith_sides=[int(a[j,0,9]),int(a[j,2,9])])
    stations.append(hard)
    return dict(base_sha256=sha,fine_sha256=fine_sha,stations=stations)


def register(reference,trial,output,native_dir,section_file=None,island=1,regions=None):
    modules=native(native_dir)
    base,cfg,base_sha,points,edges,mesh=read(reference,modules,island)
    fine,other,fine_sha,stations,_,fine_mesh=read(trial,modules,island)
    key='island\tnum\twatershed.detail_refinement\t'
    def settings(text):
        lines=text.splitlines()
        return [s for s in lines if not s.startswith(key)],float(next(s[len(key):] for s in lines if s.startswith(key)))
    c,n=settings(cfg);f,m=settings(other)
    if c!=f or m!=2*n or (base['node'],base['run']['seed'])!=(fine['node'],fine['run']['seed']):
        raise ValueError('需要同岛、同规则，且仅最高调查密度加倍的独立成形床面')
    if regions:
        windows=np.asarray(regions,dtype=float)
    else:
        line=next((v for v in c if v.startswith('island\tvec\twatershed.survey_windows_m\t')),None)
        if line is None: raise ValueError('配置缺少调查窗，请用 --bounds 给出要登记的范围')
        windows=np.array(list(map(float,line.split('\t')[3].split(',')))).reshape(-1,4)
    if not np.isfinite(windows).all() or np.any(windows[:,2:]<=windows[:,:2]):
        raise ValueError('调查窗需要有限且递增的 X/Z 边界')
    def included(xy):
        keep=np.zeros(len(xy),bool)
        for x,z,X,Z in windows:
            keep|=(xy[:,0]>=x-1e-7)&(xy[:,0]<=X+1e-7)&(xy[:,1]>=z-1e-7)&(xy[:,1]<=Z+1e-7)
        return keep
    lookup={tuple(np.rint(stations[i,:2]*1e6).astype('int64')):i for i in np.flatnonzero(included(stations[:,:2]))}
    recorded=[];profiles=[];reserved=[]
    for u,v in edges[included(points[:,:2])[edges].all(axis=1)]:
        a,b=points[[u,v],:2];mid=(a+b)*.5
        ids=[lookup.get(tuple(np.rint(p*1e6).astype('int64'))) for p in (a,mid,b)]
        if None in ids: continue
        q=stations[ids]
        if np.max(np.abs(q[:,:2]-[a,mid,b]))>1e-7: continue
        recorded.append((u,v))
        profiles.append([*(q[:,2]+q[:,3]),q[:,3].min()])
        # One in five 100 m strips is withheld across the registered windows.
        # Choose by world position before inspecting any height or shore result.
        reserved.append((int(np.floor((mid[0]+1e-7)/100))+2*int(np.floor((mid[1]+1e-7)/100)))%5==0)
    recorded=np.asarray(recorded,dtype='<i4');profiles=np.asarray(profiles,dtype='<f8');reserved=np.asarray(reserved,dtype=bool)
    if not (reserved.any() and (~reserved).any()):
        raise ValueError('该范围内缺少同时覆盖拟合与留出分区的同址剖面')
    np.savez_compressed(output,edges=recorded,heights=profiles,
                        reserved=reserved,base_sha=base_sha,fine_sha=fine_sha,windows=windows,
                        reference_refinement=n,fine_refinement=m)
    if section_file:
        friction=float(next(v.split('\t')[3] for v in c if v.startswith('island\tnum\tsurface.slide_friction_deg\t')))
        result=sections(modules[0],mesh,fine_mesh,points,recorded,profiles,reserved,base_sha,fine_sha,friction)
        section_file.write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf8')
    print(f'{len(recorded)} 条同址剖面，留出 {sum(reserved)} 条，{output.stat().st_size:,} 字节')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--reference',type=Path,default=ROOT/'game/planet/terrain-sample-v3/groups/6068')
    p.add_argument('--trial',type=Path,required=True)
    p.add_argument('--output',type=Path,default=HERE/'registered-6068.npz')
    p.add_argument('--native-dir',type=Path,default=ROOT/'build/terrain-lab/native-final')
    p.add_argument('--sections',type=Path,help='同时登记有细档复算见证的覆土、露岩断面')
    p.add_argument('--island',type=int,default=1)
    p.add_argument('--bounds',type=float,nargs=4,action='append',metavar=('X','Z','XMAX','ZMAX'))
    a=p.parse_args()
    register(a.reference,a.trial,a.output,a.native_dir,a.sections,a.island,a.bounds)
