"""量测已接受的原生流量和P1地形；不修改生成规则或水面。"""
import heapq
from collections import deque
import numpy as np


def connected_level_region(faces,face_lo,volume,stage,anchor,tolerance):
    """实际湿面连接且贴近锚点水位的区域；用于量测，不改任何源状态。"""
    if anchor is None or volume[anchor]<=0:return np.empty(0,dtype=np.int32)
    selected=(volume>0)&(np.abs(stage-stage[anchor])<=tolerance)
    a,b=faces[:,0],faces[:,1];safe_b=np.maximum(0,b)
    connected=(b>=0)&selected[a]&selected[safe_b]&(np.minimum(stage[a],stage[safe_b])>face_lo+1e-9)
    adjacent={}
    for u,v in faces[connected,:2]:
        u,v=int(u),int(v);adjacent.setdefault(u,[]).append(v);adjacent.setdefault(v,[]).append(u)
    seen={int(anchor)};queue=deque(seen)
    while queue:
        for neighbour in adjacent.get(queue.popleft(),[]):
            if neighbour not in seen:seen.add(neighbour);queue.append(neighbour)
    return np.array(sorted(seen),dtype=np.int32)


def directed_transfers(daily,faces):
    mean=daily['mean_transfer_m3s'];source=daily['face_from'];target=daily['face_to']
    for fi,q in enumerate(mean):
        a,b=int(source[fi]),int(target[fi]);q=float(q)
        if q<0:a,b,q=b,a,-q
        if q<=1e-12 or a<0:continue
        yield a,b,fi,set(map(int,faces[fi,:2]))!={a,b},q
    if 'ground_from' in daily:
        source=daily['ground_from'];target=daily['ground_to'];mean=daily['mean_ground_transfer_m3s']
        for gi,q in enumerate(mean):
            a,b=int(source[gi]),int(target[gi]);q=float(q)
            if q<0:a,b,q=b,a,-q
            if q>1e-12 and a>=0:yield a,b,-gi-1,True,q


def upstream_links(daily,faces,targets,include_underground):
    """时均净流量图上的反向可达性，保留每一步的实际源面。"""
    reverse={}
    for a,b,fi,underground,q in directed_transfers(daily,faces):
        if b>=0 and (include_underground or not underground):reverse.setdefault(b,[]).append((a,fi,underground,q))
    links={int(k):(-1,-1,0,False,0.) for k in targets};queue=deque(sorted(links))
    while queue:
        k=queue.popleft()
        for before,fi,underground,q in reverse.get(k,[]):
            if before not in links:links[before]=(k,fi,links[k][2]+1,underground,q);queue.append(before)
    return links


def measured_connection(members,links,daily):
    candidates=[int(k) for k in members if int(k) in links]
    if not candidates:return dict(reachable=False)
    k=min(candidates,key=lambda cell:(links[cell][2],cell));path=[k];faces=[];ground=[];rates=[];underground=0
    while links[k][0]>=0:
        after,fi,_,below,q=links[k]
        if fi>=0:faces.append(int(fi))
        else:ground.append(-int(fi)-1)
        rates.append(q);underground+=int(below);path.append(int(after));k=after
    return dict(reachable=True,cells=path,faces=faces,ground_edges=ground,underground_transfers=underground,minimum_mean_flow_m3s=float(min(rates)) if rates else None,definition='fewest-edge path with nonzero evaluation-mean net flow; conduit junction IDs may exceed the physical-cell count; not instantaneous or biological passage')


def gauge_section(state,gauge,stage,head_lo,oriented_flow):
    a,b,u,v=map(int,state['faces'][gauge['face']]);raw_flow=oriented_flow*gauge['orientation'];up=a if raw_flow>=0 or b<0 else b
    bed=state['nodes'][:,2]+state['nodes'][:,3];low,high=sorted((float(bed[u]),float(bed[v])));length=float(state['face_metrics'][gauge['face'],0]);depth=max(0.,float(stage[up]-low+head_lo[up]));span=high-low
    width=length*min(1.,depth/span) if span>0 else (length if depth>0 else 0.)
    area=.5*width*depth if span>0 and depth<span else length*max(0.,depth-span*.5)
    mean_depth=area/width if width>0 else 0.;velocity=abs(oriented_flow)/area if area>0 else None
    return dict(wet_width_m=width,area_m2=area,maximum_depth_m=depth,mean_depth_m=mean_depth,normal_velocity_ms=velocity,froude=velocity/(9.81*mean_depth)**.5 if mean_depth>0 and velocity is not None else None,definition='actual PL face section at the model upwind head; one grid flow face, not a full bank-to-bank river transect')


def outlet_partition(daily,faces,first,last):
    offsets=daily['outlet_offsets'];indices=daily['outlet_faces'][offsets[first]:offsets[last]];values=daily['outlet_m3'][offsets[first]:offsets[last]];surface=faces[indices,1]<0
    actual_surface=float(np.sum(values[surface]));underground=float(np.sum(values[~surface]));total=float(np.sum(daily['exit_m3'][first:last]))
    if 'ground_external_m3' in daily:
        underground=float(np.sum(daily['ground_external_m3'][first:last]));direct=float(np.sum(daily['direct_runoff_outlet_m3'][first:last]));reconciliation=total-actual_surface-underground-direct
        return dict(resolved_surface_outlet_m3=actual_surface,resolved_conceptual_underground_outlet_m3=underground,direct_unmodeled_runoff_m3=direct,arithmetic_reconciliation_m3=reconciliation,conceptual_bypass_or_roundoff_m3=direct+reconciliation,total_outlet_m3=total,definition='surface coast faces, explicit conduit export, and unmodeled coastal runoff are disjoint; matrix seep is separate')
    return dict(resolved_surface_outlet_m3=actual_surface,resolved_conceptual_underground_outlet_m3=underground,conceptual_bypass_or_roundoff_m3=total-actual_surface-underground,total_outlet_m3=total,definition='bypass is explicit zero-stock source-to-exterior transfer without a resolved hydraulic face; residual differences also include summation roundoff; wet-bed seep is recorded separately')


def surface_outlet_stem(daily,faces):
    """最大已解析地表出口的上游主支；地下入流处中断几何路径。"""
    incoming={};exits=[]
    for a,b,fi,below,q in directed_transfers(daily,faces):
        if b>=0:incoming.setdefault(b,[]).append((q,a,fi,below))
        elif not below and fi>=0 and int(faces[fi,1])<0:exits.append((q,a,fi))
    if not exits:return None
    q,cell,face=max(exits);path=[int(cell)];links=[];seen=set(path);termination='source or loss'
    while incoming.get(path[-1]):
        _,before,fi,below=max(incoming[path[-1]])
        if below:termination='dominant conceptual underground inflow';break
        if before in seen:termination='cycle in evaluation-mean flow';break
        path.append(int(before));links.append(int(fi));seen.add(int(before))
    return dict(face=int(face),orientation=1 if daily['mean_transfer_m3s'][face]>=0 else -1,mean_m3s=float(q),cells=path[::-1],links=links[::-1],end_face=int(face),upstream_termination=termination,downstream_termination='resolved surface coast outlet',definition='largest evaluation-mean resolved surface outlet, traced through dominant incoming transfers; stops at dominant underground supply; selection is independent of depth')


def surface_witness_at_time(mesh,state,connection,stage,head_low,manning_n,coast_faces):
    """核对已找到的平均地表路径在此刻是否同向通流；失败不排除其他路径。"""
    if not connection.get('reachable') or connection['underground_transfers']:
        return dict(available=False,definition='no entirely surface evaluation-mean witness found; not a proof that all instantaneous alternatives are disconnected')
    cells=connection['cells'];faces=connection['faces'];flows=[];free_faces=0
    if len(faces)!=len(cells)-1:raise ValueError('surface witness has inconsistent edges')
    bed=state['nodes'][:,2]+state['nodes'][:,3]
    for before,after,fi in zip(cells[:-1],cells[1:],faces):
        a,b,u,v=map(int,state['faces'][fi])
        if (a,b)==(before,after):orientation=1
        elif (b,a)==(before,after):orientation=-1
        else:raise ValueError('witness does not follow its physical face')
        q=float(mesh.face_flux(fi,float(stage[a]),float(head_low[a]),float(stage[b]),float(head_low[b]),manning_n)[0])*orientation;flows.append(q)
        if q>1e-12 and stage[after]+head_low[after]<=min(bed[u],bed[v])+1e-9:free_faces+=1
    target=cells[-1];exits=[]
    for fi in coast_faces.get(target,[]):
        q=float(mesh.face_flux(int(fi),float(stage[target]),float(head_low[target]),0.,0.,manning_n)[0]);exits.append((q,int(fi)))
    if not exits:return dict(available=False,definition='mean witness target has no recorded physical coast outlet')
    exit_flow,exit_face=max(exits);flows.append(exit_flow)
    return dict(available=True,same_direction_flow_at_this_time=all(q>1e-12 for q in flows),minimum_path_flow_m3s=float(min(flows)),coast_outlet_face=exit_face,coast_outlet_m3s=exit_flow,free_outflow_interfaces=free_faces,definition='actual constitutive surface flow along this one mean witness at the recorded instant; free-outflow faces do not provide a continuous submerged surface or biological passage; a failed witness does not rule out alternatives')


def region_boundary_transfers(daily,faces,mask):
    values=dict(surface_in_m3s=0.,surface_out_m3s=0.,ground_in_m3s=0.,ground_out_m3s=0.);strongest_in=None;strongest_out=None
    for a,b,fi,below,q in directed_transfers(daily,faces):
        inside_a=0<=a<len(mask) and bool(mask[a]);inside_b=0<=b<len(mask) and bool(mask[b])
        if inside_a==inside_b:continue
        direction='out' if inside_a else 'in';values[('ground_' if below else 'surface_')+direction+'_m3s']+=q
        if not below:
            item=dict(face=int(fi),source_cell=a,target_cell=b,mean_m3s=float(q),orientation=1 if int(faces[fi,0])==a else -1)
            if direction=='in' and (strongest_in is None or q>strongest_in['mean_m3s']):strongest_in=item
            if direction=='out' and (strongest_out is None or q>strongest_out['mean_m3s']):strongest_out=item
    values.update(strongest_surface_inlet=strongest_in,strongest_surface_outlet=strongest_out,net_outward_m3s=values['surface_out_m3s']+values['ground_out_m3s']-values['surface_in_m3s']-values['ground_in_m3s'],definition='evaluation-mean directed crossings of a fixed geographic footprint; groundwater may leave and re-enter; direct rain and unresolved hillslope supply are excluded, so these are not total water-source fractions or a complete lake budget')
    return values


def gauge_and_stem(daily,faces,face_metrics=None):
    mean=daily['mean_transfer_m3s'];source=daily['face_from'];target=daily['face_to'];physical=[];exits=[];incoming={};outgoing={}
    physical_ids=set()
    for a,b,k,underground,q in directed_transfers(daily,faces):
        outgoing.setdefault(a,[]).append((q,b,k))
        if b>=0:incoming.setdefault(b,[]).append((q,a,k))
        else:exits.append((q,a,b,k))
        if not underground:
            physical_ids.add(k)
            if b>=0:physical.append((q,a,b,k))
    surface_exits=[entry for entry in exits if entry[3]>=0 and faces[entry[3],1]<0]
    if not (physical or exits):raise ValueError('no measured hydraulic flow face')
    if face_metrics is not None and physical_ids:
        successor={k:max(entry for entry in choices if entry[2] in physical_ids) for k,choices in outgoing.items() if any(entry[2] in physical_ids for entry in choices)}
        score={};cycles=set()
        for start in successor:
            route=[];position={};k=start
            while k in successor and k not in score and k not in position:
                position[k]=len(route);route.append(k);k=successor[k][1]
            if k in position:
                for node in route[position[k]:]:cycles.add(node);score[node]=0.
            for node in reversed(route):
                if node in cycles:continue
                q,after,fi=successor[node];score[node]=q*max(1e-3,float(face_metrics[fi,1]))+score.get(after,0.)
        start=max(score,key=lambda k:(score[k],k))
        if score[start]>0:
            path=[start];links=[];end_face=-1;end_reason='storage or loss';k=start
            while k in successor and k not in cycles:
                q,after,fi=successor[k]
                if after<0:end_face=int(fi);end_reason='surface boundary';break
                links.append(int(fi));path.append(int(after));k=after
            else:
                if k in cycles:end_reason='mean-flow cycle'
                elif outgoing.get(k):
                    _,_,fi=max(outgoing[k]);end_face=int(fi) if fi>=0 else -1;end_reason='conceptual underground transfer'
            candidates=links+([end_face] if end_face>=0 and end_face in physical_ids else [])
            face=max(candidates,key=lambda fi:abs(mean[fi]));kind='surface_exit' if faces[face,1]<0 else 'interior'
            largest=max(physical+surface_exits,key=lambda entry:entry[0])
            return dict(face=int(face),mode=kind,orientation=1 if mean[face]>=0 else -1,mean_m3s=float(abs(mean[face])),scope='maximum evaluation-mean transport-distance path along dominant physical surface outflows',transport_m4s=float(score[start]),largest_single_face=int(largest[-1]),largest_single_face_mean_m3s=float(largest[0]),cells=path,links=links,end_face=end_face,upstream_termination='selected transport-distance head or branch',downstream_termination=end_reason),np.zeros(len(daily['exit_m3']))
    q,up,down,face=max(physical or surface_exits or exits)
    kind='interior' if physical else ('surface_exit' if surface_exits else 'underground_exit')
    count=len(daily['exit_m3']);curve=np.zeros(count)
    offset=daily['outlet_offsets'];mask=daily['outlet_faces']==face
    for day in range(count):curve[day]=np.sum(daily['outlet_m3'][offset[day]:offset[day+1]][mask[offset[day]:offset[day+1]]])/86400.
    path=[up];links=[];seen={up,down};termination='source'
    while incoming.get(path[-1]):
        _,before,fi=max(incoming[path[-1]])
        if before in seen:termination='cycle in time-mean flow';break
        if fi<0 or set(map(int,faces[fi,:2]))!={before,path[-1]}:termination='underground transfer';break
        path.append(before);links.append(fi);seen.add(before)
    path=path[::-1];links=links[::-1];end_face=int(face);end_reason='model boundary'
    if down>=0:
        path.append(down);links.append(int(face));seen=set(path);end_face=-1
        while outgoing.get(path[-1]):
            _,after,fi=max(outgoing[path[-1]])
            if after<0:end_face=fi if fi>=0 else -1;end_reason='surface boundary' if fi>=0 and faces[fi,1]<0 else 'underground exit';break
            if fi<0 or set(map(int,faces[fi,:2]))!={after,path[-1]}:end_face=fi if fi>=0 else -1;end_reason='underground transfer';break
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


def bed_profile(state,path,links,mouth_face,stage,with_support=False):
    """各控制体内取地形最低通行鞍部路径，固定规则与深度阈值无关。"""
    n=state['nodes'];tri=state['triangles'];faces=state['faces'];bed=n[:,2]+n[:,3]
    by_cell={};path_set=set(path)
    for ti,cell in enumerate(tri[:,3]):
        if int(cell) in path_set:by_cell.setdefault(int(cell),[]).append(ti)
    def port(fi):
        a,b=map(int,faces[fi,2:]);return a if bed[a]<=bed[b] else b
    points=[];depth=[];beds=[];support=[]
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
            owners=[cell] if with_support else None
            if k==entry and j:eta=min(eta,float(stage[path[j-1]]))
            if k==exit_ and j+1<len(path):eta=min(eta,float(stage[path[j+1]]))
            if with_support:
                if k==entry and j:owners.append(path[j-1])
                if k==exit_ and j+1<len(path):owners.append(path[j+1])
            point=n[k,:2].tolist();d=eta-float(bed[k])
            if points and point==points[-1]:
                depth[-1]=min(depth[-1],d)
                if with_support:support[-1].update(owners)
            else:
                points.append(point);depth.append(d);beds.append(float(bed[k]))
                if with_support:support.append(set(owners))
    p=np.asarray(points);distance=np.r_[0,np.cumsum(np.linalg.norm(np.diff(p,axis=0),axis=1))]
    profile=distance,np.array(depth),p,np.array(beds)
    return (*profile,support) if with_support else profile


def read_frame(folder,label,day,ledger):
    path=folder/'opening-state.npz' if label=='opening' else folder/'daily'/f'{day:04}.npz'
    with np.load(path) as archive:frame={k:archive[k] for k in archive.files}
    if str(frame['run_id'].item())!=ledger['run_id'] or int(frame['attempt'])!=ledger['attempt']:raise ValueError('snapshot belongs to an earlier run/domain')
    seconds=float(frame['seconds'])
    if label!='opening' and abs(seconds-43200.)>1e-6:raise ValueError('comparison snapshot is not the actual midday state')
    return frame


def select_case_gauge(transport,outlet,preference):
    if preference not in ('transport','surface-outlet'):raise ValueError('unknown representative gauge preference')
    available=preference!='surface-outlet' or outlet is not None
    gauge=dict(outlet,mode='surface_outlet') if preference=='surface-outlet' and outlet else transport
    selection=dict(requested=preference,requested_gauge_available=available,actual='surface-outlet' if preference=='surface-outlet' and outlet else 'transport',face=int(gauge['face']),sampling='daily outward transfer' if gauge['mode']=='underground_exit' else 'instantaneous physical face flow at noon',normal='closest evaluated magnitude to its median',dry='center of the lowest30 evaluated-sample mean magnitudes',selection_independent_of_depth=True)
    if not available:selection['fallback_reason']='no resolved surface coast outlet; dates describe transport/waterbody states only, not a main river'
    return gauge,selection


def instant_gauge_curve(mesh,state,folder,ledger,gauge,daily,fallback,cache_name='gauge-curve.npz'):
    if gauge['mode']=='underground_exit':gauge['curve_kind']='daily outward transfer';return fallback
    gauge['curve_kind']='instantaneous physical face flow at 12:00'
    cache=folder/cache_name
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
