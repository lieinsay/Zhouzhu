"""量测已接受的原生流量和P1地形；不修改生成规则或水面。"""
import heapq
from collections import deque
import numpy as np


def upstream_links(daily,faces,targets,include_underground):
    """时均净流量图上的反向可达性，保留每一步的实际源面。"""
    reverse={};mean=daily['mean_transfer_m3s'];source=daily['face_from'];target=daily['face_to']
    for fi,q in enumerate(mean):
        a,b=int(source[fi]),int(target[fi]);q=float(q)
        if q<0:a,b,q=b,a,-q
        if q<=1e-12 or a<0 or b<0:continue
        underground=set(map(int,faces[fi,:2]))!={a,b}
        if include_underground or not underground:reverse.setdefault(b,[]).append((a,fi,underground))
    links={int(k):(-1,-1,0,False) for k in targets};queue=deque(sorted(links))
    while queue:
        k=queue.popleft()
        for before,fi,underground in reverse.get(k,[]):
            if before not in links:links[before]=(k,fi,links[k][2]+1,underground);queue.append(before)
    return links


def measured_connection(members,links,daily):
    candidates=[int(k) for k in members if int(k) in links]
    if not candidates:return dict(reachable=False)
    k=min(candidates,key=lambda cell:(links[cell][2],cell));path=[k];faces=[];underground=0
    while links[k][0]>=0:
        after,fi,_,below=links[k];faces.append(int(fi));underground+=int(below);path.append(int(after));k=after
    mean=daily['mean_transfer_m3s']
    return dict(reachable=True,cells=path,faces=faces,underground_transfers=underground,minimum_mean_flow_m3s=float(min(abs(mean[fi]) for fi in faces)) if faces else None,definition='fewest-face path with nonzero evaluation-mean net flow; not instantaneous passage or biological connectivity')


def gauge_and_stem(daily,faces):
    mean=daily['mean_transfer_m3s'];source=daily['face_from'];target=daily['face_to'];physical=[];exits=[];incoming={};outgoing={}
    for k,q in enumerate(mean):
        a,b=int(source[k]),int(target[k]);q=float(q)
        if q<0:a,b,q=b,a,-q
        if q<=1e-12 or a<0:continue
        outgoing.setdefault(a,[]).append((q,b,k))
        if b>=0:incoming.setdefault(b,[]).append((q,a,k))
        else:exits.append((q,a,b,k))
        if b>=0 and int(source[k])==int(faces[k,0]) and int(target[k])==int(faces[k,1]):physical.append((q,a,b,k))
    surface_exits=[entry for entry in exits if faces[entry[3],1]<0]
    if not (physical or exits):raise ValueError('no measured hydraulic flow face')
    q,up,down,face=max(physical or surface_exits or exits)
    kind='interior' if physical else ('surface_exit' if surface_exits else 'underground_exit')
    count=len(daily['exit_m3']);curve=np.zeros(count)
    offset=daily['outlet_offsets'];mask=daily['outlet_faces']==face
    for day in range(count):curve[day]=np.sum(daily['outlet_m3'][offset[day]:offset[day+1]][mask[offset[day]:offset[day+1]]])/86400.
    path=[up];links=[];seen={up,down};termination='source'
    while incoming.get(path[-1]):
        _,before,fi=max(incoming[path[-1]])
        if before in seen:termination='cycle in time-mean flow';break
        if set(map(int,faces[fi,:2]))!={before,path[-1]}:termination='underground transfer';break
        path.append(before);links.append(fi);seen.add(before)
    path=path[::-1];links=links[::-1];end_face=int(face);end_reason='model boundary'
    if down>=0:
        path.append(down);links.append(int(face));seen=set(path);end_face=-1
        while outgoing.get(path[-1]):
            _,after,fi=max(outgoing[path[-1]])
            if after<0:end_face=fi;end_reason='surface boundary' if faces[fi,1]<0 else 'underground exit';break
            if set(map(int,faces[fi,:2]))!={after,path[-1]}:end_face=fi;end_reason='underground transfer';break
            if after in seen:end_reason='cycle in time-mean flow';break
            path.append(after);links.append(fi);seen.add(after)
        else:end_reason='storage or loss'
    return dict(face=int(face),mode=kind,orientation=1 if mean[face]>=0 else -1,mean_m3s=float(q),scope='largest mean physical surface-flow face' if physical else kind,cells=path,links=links,end_face=end_face,upstream_termination=termination,downstream_termination=end_reason),curve


def sample_dates(ledger,curve):
    start=ledger.get('start_day',0);first=ledger['evaluation_start_day'];values=np.abs(curve[first-start:ledger['days']-start])
    if len(values)<30:raise ValueError('need at least 30 evaluated days')
    if not np.all(np.isfinite(values)):raise ValueError('missing gauge states in evaluated time series')
    out={}
    if ledger.get('moment_day',-1)>=0:out['opening']=int(ledger['moment_day'])
    out['normal']=first+int(np.argmin(abs(values-np.median(values))))
    out['dry']=first+int(np.argmin(np.convolve(values,np.ones(30)/30,mode='valid')))+15
    return out


def bed_profile(state,path,links,mouth_face,stage):
    """各控制体内取地形最低通行鞍部路径，固定规则与深度阈值无关。"""
    n=state['nodes'];tri=state['triangles'];faces=state['faces'];bed=n[:,2]+n[:,3]
    by_cell={};path_set=set(path)
    for ti,cell in enumerate(tri[:,3]):
        if int(cell) in path_set:by_cell.setdefault(int(cell),[]).append(ti)
    def port(fi):
        a,b=map(int,faces[fi,2:]);return a if bed[a]<=bed[b] else b
    points=[];depth=[];beds=[]
    for j,cell in enumerate(path):
        local_tri=tri[by_cell[cell],:3];vertices=set(map(int,local_tri.ravel()))
        entry=port(links[j-1]) if j else min(vertices,key=lambda k:bed[k])
        exit_=port(links[j]) if j<len(links) else (port(mouth_face) if mouth_face>=0 else min(vertices,key=lambda k:bed[k]))
        graph={k:{} for k in vertices}
        for a,b,c in local_tri:
            for a,b in ((int(a),int(b)),(int(b),int(c)),(int(c),int(a))):
                length=float(np.linalg.norm(n[a,:2]-n[b,:2]));graph[a][b]=length;graph[b][a]=length
        queue=[(float(bed[entry]),0.,entry)];best={entry:(float(bed[entry]),0.)};previous={}
        while queue:
            peak,length,k=heapq.heappop(queue)
            if (peak,length)!=best[k]:continue
            if k==exit_:break
            for neighbour,dx in graph[k].items():
                candidate=(max(peak,float(bed[neighbour])),length+dx)
                if candidate<best.get(neighbour,(float('inf'),float('inf'))):best[neighbour]=candidate;previous[neighbour]=k;heapq.heappush(queue,(*candidate,neighbour))
        route=[exit_]
        while route[-1]!=entry:route.append(previous[route[-1]])
        for k in route[::-1]:
            eta=float(stage[cell])
            if k==entry and j:eta=min(eta,float(stage[path[j-1]]))
            if k==exit_ and j+1<len(path):eta=min(eta,float(stage[path[j+1]]))
            point=n[k,:2].tolist();d=eta-float(bed[k])
            if points and point==points[-1]:depth[-1]=min(depth[-1],d)
            else:points.append(point);depth.append(d);beds.append(float(bed[k]))
    p=np.asarray(points);distance=np.r_[0,np.cumsum(np.linalg.norm(np.diff(p,axis=0),axis=1))]
    return distance,np.array(depth),p,np.array(beds)


def read_frame(folder,label,day,ledger):
    path=folder/'opening-state.npz' if label=='opening' else folder/'daily'/f'{day:04}.npz'
    with np.load(path) as archive:frame={k:archive[k] for k in archive.files}
    if str(frame['run_id'].item())!=ledger['run_id'] or int(frame['attempt'])!=ledger['attempt']:raise ValueError('snapshot belongs to an earlier run/domain')
    seconds=float(frame['seconds'])
    if label!='opening' and abs(seconds-43200.)>1e-6:raise ValueError('comparison snapshot is not the actual midday state')
    return frame


def instant_gauge_curve(mesh,state,folder,ledger,gauge,daily,fallback):
    if gauge['mode']=='underground_exit':gauge['curve_kind']='daily outward transfer';return fallback
    gauge['curve_kind']='instantaneous physical face flow at 12:00'
    cache=folder/'gauge-curve.npz'
    if cache.exists():
        with np.load(cache) as old:
            if str(old['run_id'].item())==ledger['run_id'] and int(old['attempt'])==ledger['attempt'] and int(old['face'])==gauge['face']:return old['curve'].copy()
    dry=mesh.dry_levels();curve=np.full(len(daily['exit_m3']),np.nan)
    for day in range(ledger['evaluation_start_day'],ledger['days']):
        frame=read_frame(folder,'normal',day,ledger);curve[day-ledger.get('start_day',0)]=frame_gauge_flow(mesh,state,frame,ledger,gauge,dry)
    np.savez_compressed(cache,curve=curve,face=gauge['face'],run_id=ledger['run_id'],attempt=ledger['attempt'])
    return curve


def frame_gauge_flow(mesh,state,frame,ledger,gauge,dry=None):
    if dry is None:dry=mesh.dry_levels()
    a,b=map(int,state['faces'][gauge['face'],:2])
    def head(cell):
        if cell<0:return 0.,0.
        ix=int(np.searchsorted(frame['cells'],cell))
        if ix<len(frame['cells']) and frame['cells'][ix]==cell:return float(frame['stage'][ix]),float(frame['head_lo'][ix])
        return float(dry[cell]),0.
    ah,al=head(a);bh,bl=head(b)
    return float(mesh.face_flux(gauge['face'],ah,al,bh,bl,ledger['manning_n'])[0])*gauge['orientation']
