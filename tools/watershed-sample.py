"""组织已捕获的原生流域输入；水文、断面与几何由生成器C++计算。"""
from pathlib import Path
import argparse,json,sys,time,hashlib,struct
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
GEN=ROOT/'extern/skyisle-gen'
sys.path.insert(0,str(GEN))
from skyisle_gen import _core
from skyisle_gen.island.engine import flat_config

def write_json(path,value):path.write_text(json.dumps(value,ensure_ascii=False,indent=2),encoding='utf-8')

def continuous(x,y,t):
 best=run=0.
 for k,dx in enumerate(np.diff(x)):
  a,b=y[k:k+2]
  if min(a,b)<0 or max(a,b)<=t:run=0.
  elif min(a,b)>t:run+=dx
  elif a>t:run+=dx*(a-t)/(a-b);best=max(best,run);run=0.
  else:run=dx*(b-t)/(b-a)
  best=max(best,run)
 return float(best)

def main():
 ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--input',type=Path,required=True);ap.add_argument('--node',type=int,required=True);ap.add_argument('--plan',action='store_true');ap.add_argument('--reuse-shapes',action='store_true',help='仅在完整源输入和断面源码摘要一致时复用缓存')
 args=ap.parse_args();d=args.input/str(args.node);node=args.node;island=1 if node==6068 else 0
 g=dict(np.load(d/'fields.npz'));s=json.loads((d/'source.json').read_text(encoding='utf-8'));meta=json.loads((d/'island.json').read_text(encoding='utf-8'))
 net=json.loads((d/'rivers.json').read_text(encoding='utf-8'));season=np.load(d/'seasons-k1-init0.npz')
 sr=json.loads((d/'seasons-k1-init0.json').read_text(encoding='utf-8'));H,W=g['height'].shape
 ids=g['island_id'].ravel();recv=season['flow_receivers'].ravel();mean=season['mean_transfer_m3s'].ravel();basin=season['basin_at'].ravel()
 land=np.flatnonzero(ids==island);sink=g['karst'].ravel()==1
 mouths=land[(recv[land]<0)&~sink[land]];mouths=sorted(mouths,key=lambda k:-mean[k])
 lake_id=13 if node==4398 else 121;lake=next(v for v in sr['lakes'] if v['source_id']==lake_id)
 def trace(k):
  result=[]
  while k>=0:
   result.append(int(k));k=int(recv[k])
   if len(result)>H*W:raise ValueError('source cycle')
  return result
 lake_path=trace(lake['outlet_cell']);exits={int(mouths[0]),int(lake_path[-1])}
 # Keep the previously discussed coastal valley as a named secondary control.
 reference_exit=None
 if (d/'main-shapes.npz').exists():
  with np.load(d/'main-shapes.npz') as reference:reference_exit=int(reference['cells'][-1])
  exits.add(reference_exit)
 endpoint={}
 for k_ in land:
  k=int(k_);path=[]
  while k>=0 and k not in endpoint:path.append(k);k=int(recv[k])
  end=endpoint[k] if k>=0 else path[-1]
  for k in path:endpoint[k]=end
 by={int(k):n for n,k in enumerate(season['station_cells'])}
 cells=np.array([k for k in by if endpoint[k] in exits and basin[k]<0 and not sink[k]],dtype=np.int32)
 cellset=set(map(int,cells));lookup={int(k):n for n,k in enumerate(cells)}
 q=np.ascontiguousarray(season['flow_m3s'][[by[int(k)] for k in cells]],dtype=np.float64)
 slopes={}
 for seg in net['segments']:
  for pt in seg['pts']:slopes[int(pt[0])*W+int(pt[1])]=float(pt[net['cols'].index('slope')])
 missing=[int(k) for k in cells if int(k) not in slopes]
 if missing:raise ValueError(f'missing native slopes: {missing[:10]}')
 origin=dict(res_m=100.,x0_km=meta['raster']['origin_km'][0],y0_km=meta['raster']['origin_km'][1])
 print(node,'selected stations',len(cells),'exits',sorted(exits),'flat slopes',sum(slopes[int(k)]==0 for k in cells),flush=True)
 if args.plan:return
 x0=origin['x0_km']*1000+50;z0=-origin['y0_km']*1000+50
 shape_path=d/'watershed-shapes.npz';status_path=d/'watershed-shapes.json'
 kernel=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest()
 def digest(paths):
  h=hashlib.sha256()
  for f in paths:
   with f.open('rb') as stream:h.update(hashlib.file_digest(stream,'sha256').digest())
  return h.hexdigest()
 input_digest=digest([d/name for name in ('fields.npz','source.json','island.json','rivers.json','seasons-k1-init0.npz','seasons-k1-init0.json')])
 shape_code_digest=digest([GEN/'core'/name for name in ('src/island/channel_shape.cpp','include/skyisle/island/channel_shape.hpp','src/island/groundwater.cpp','include/skyisle/island/groundwater.hpp','src/grid.cpp','src/flow.cpp','src/config.cpp','include/skyisle/island/types.hpp')])
 cached=json.loads(status_path.read_text(encoding='utf-8')) if status_path.exists() else {}
 if shape_path.exists() and cached.get('source_input_digest')==input_digest and cached.get('shape_code_digest')==shape_code_digest and (args.reuse_shapes or cached.get('kernel_sha256')==kernel):
  sh=dict(np.load(shape_path));statuses=json.loads(status_path.read_text(encoding='utf-8'))['status']
  assert np.array_equal(sh['cells'],cells),'cached stations changed'
 else:
  started=time.monotonic();pieces=[];statuses=[];config=_core.make_config(flat_config(s['config']))
  for first in range(0,len(cells),128):
   last=min(len(cells),first+128)
   part=_core.channel_shapes_from_source(g,cells[first:last].tolist(),np.ascontiguousarray(q[first:last]),[slopes[int(k)] for k in cells[first:last]],config,origin,128,61)
   statuses.extend(part.pop('status'));pieces.append(part)
   print(node,'source shapes',last,'/',len(cells),'seconds',time.monotonic()-started,flush=True)
  sh={key:np.concatenate([part[key] for part in pieces]) for key in pieces[0]};np.savez_compressed(shape_path,**sh,cells=cells)
  write_json(status_path,dict(kernel_sha256=kernel,source_input_digest=input_digest,shape_code_digest=shape_code_digest,status=statuses,seconds=time.monotonic()-started))
  print(node,'shapes',len(cells),'seconds',time.monotonic()-started,flush=True)
 # Freeze finite lake control volumes and their source lip. Do not secretly
 # drain the seasonal basin by cutting its outlet in the display geometry.
 frozen=set()
 for l in sr['lakes']:
  for t in l['triangles']:frozen.update(t)
  frozen.add(int(recv[l['outlet_cell']]))
 unsupported=[]
 for n,k in enumerate(cells):
  if int(k) in frozen:sh['bed'][n]=sh['background'][n]
  elif statuses[n] not in ('complete','uniform_historical_budget_no_current_flow','uniform_historical_budget_no_positive_slope'):
   unsupported.append(dict(cell=int(k),status=statuses[n]));sh['bed'][n]=sh['background'][n]
 # Surface edges stop at an actual lake, sink or a non-adjacent underground
 # transfer. Missing source river classification is recorded, never bridged.
 down={};gaps=[]
 for k_ in cells:
  k=int(k_);r=int(recv[k])
  if r in cellset and abs(r//W-k//W)<=1 and abs(r%W-k%W)<=1:down[k]=r
  else:
   down[k]=-1
   if r>=0 and basin[r]<0 and not sink[r] and r not in cellset:gaps.append([k,r])
 donors={k:[] for k in cellset}
 for k,r in down.items():
  if r>=0:donors[r].append(k)
 chains=[]
 starts=[k for k in cellset if len(donors[k])!=1]
 for k in starts:
  path=[k]
  while down[path[-1]]>=0 and len(donors[down[path[-1]]])==1:path.append(down[path[-1]])
  chains.append(path)
 # Every station belongs to exactly one reach; end stages use the already
 # solved downstream reach or its prescribed lake control.
 owner={k:n for n,path in enumerate(chains) for k in path};order=[];seen=set()
 def visit(n):
  if n in seen:return
  seen.add(n);r=down[chains[n][-1]]
  if r>=0:visit(owner[r])
  order.append(n)
 for n in range(len(chains)):visit(n)
 # Main stem follows the largest actual mean surface transfer upstream.
 def main_path(exit_):
  at=exit_;path=[]
  while at in cellset:
   path.append(at)
   at=max(donors[at],key=lambda k:mean[k]) if donors[at] else -1
  return path[::-1]
 true_path=main_path(int(mouths[0]))
 controls=[('main',true_path)]
 if reference_exit is not None:controls.append(('previous_valley',main_path(reference_exit)))
 outlet_index=lookup[true_path[-1]];outlet=q[outlet_index,1008:];normal=1008+int(np.argmin(abs(outlet-np.median(outlet))))
 dry=1008+int(np.argmin(np.convolve(outlet,np.ones(30)/30,mode='valid')))+15
 report=dict(node=node,island=island,kernel_sha256=kernel,source_input_digest=input_digest,shape_code_digest=shape_code_digest,shape_source_inputs_verified=True,exits=sorted(exits),station_count=len(cells),reach_count=len(chains),unsupported=unsupported,gaps=gaps,lake_id=lake_id,cases={})
 rows=[dict(cell=int(k),cx=float(sh['position'][n,0]),cz=float(sh['position'][n,1]),nx=float(sh['position'][n,2]),nz=float(sh['position'][n,3]),x=sh['x'][n].tolist(),bed=sh['bed'][n].tolist(),background=sh['background'][n].tolist()) for n,k in enumerate(cells)]
 edges=[[lookup[k],lookup[r]] for k,r in down.items() if r>=0]
 def lake_faces_for_day(day):
  values=[]
  for l in sr['lakes']:
   if l['island']!=island:continue
   level=float(season[f"lake_{l['source_id']}_level_z"][day])
   for t in l['triangles']:
    row=[island,2.]
    for k in t:row.extend([x0+(k%W)*100,z0+(k//W)*100,float(np.float32(g['height'].ravel()[k])),level])
    values.append(row)
  return np.array(values)
 # The conservative 1-D closure is only a prior for the 3-D reconstruction.
 # Re-read the *actual* merged terrain before calculating any water stage.
 provisional=_core.watershed_geometry_faces(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,100.,rows,edges,[0.]*len(cells))
 provisional=_core.watershed_protect_lakes(np.ascontiguousarray(np.vstack([provisional,lake_faces_for_day(1008)])))
 ground_queries=np.array([[r['cx']+r['nx']*x,r['cz']+r['nz']*x,island] for r in rows for x in r['x']])
 reconstructed=_core.watershed_geometry_probe(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,100.,provisional,ground_queries)[:,0].reshape(len(cells),-1)
 report['reconstruction_change_m']=float(np.max(abs(reconstructed-sh['bed'])))
 for label,day in [('normal',normal),('dry',dry)]:
  stage=np.full(len(cells),np.nan);solves=[]
  for ci in order:
   path=chains[ci];indices=[lookup[k] for k in path]
   if len(path)<2:
    solves.append(dict(first=path[0],status='single_source_station_unresolved'));continue
   rc=np.array([divmod(k,W) for k in path]);distance=np.r_[0,np.cumsum(np.linalg.norm(np.diff(rc,axis=0),axis=1)*100)]
   sections=[dict(station=float(distance[j]),flow=float(q[n,day]),x=sh['x'][n].tolist(),bed=reconstructed[n].tolist()) for j,n in enumerate(indices)]
   r=int(recv[path[-1]]);tail=float('nan');boundary='free critical'
   if r>=0 and basin[r]>=0:
    source_id=sr['lakes'][int(basin[r])]['source_id'];tail=float(season[f'lake_{source_id}_level_z'][day]);boundary='lake stage'
   elif down[path[-1]]>=0 and np.isfinite(stage[lookup[down[path[-1]]]]):tail=float(stage[lookup[down[path[-1]]]]);boundary='downstream stage'
   if np.isfinite(tail) and tail<min(sections[-1]['bed']):tail=float('nan');boundary+='; unsubmerged step/free control'
   flow=_core.channel_shape_flow(sections,.035,[1.]*len(path),200000.,1e-7,tail)
   stage[indices]=flow['stage_z'];summary={k:v for k,v in flow.items() if k not in ('stage_z','depth','area_m2','top_width_m','discharge')}
   solves.append(dict(first=path[0],last=path[-1],stations=len(path),boundary=boundary,**summary))
  # Unsupported isolated stations stay explicitly absent from the water mesh.
  valid=np.isfinite(stage);validedges=edges
  safe=np.where(valid,stage,np.min(sh['bed'],axis=1))
  faces=_core.watershed_geometry_faces(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,100.,rows,validedges,safe.tolist())
  faces=_core.watershed_protect_lakes(np.ascontiguousarray(np.vstack([faces,lake_faces_for_day(day)]),dtype=np.float64))
  query=[];expected=[]
  for n,k in enumerate(cells):
   if not valid[n]:continue
   for j,x in enumerate(sh['x'][n]):query.append([rows[n]['cx']+rows[n]['nx']*x,rows[n]['cz']+rows[n]['nz']*x,island]);expected.append(reconstructed[n,j])
  probe=_core.watershed_geometry_probe(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,100.,faces,np.array(query))
  readback_error=float(np.max(abs(probe[:,0]-expected)))
  # Store actual terrain-readback depths for every station, rather than
  # assuming an overlapping loft preserves the requested section verbatim.
  centerq=np.c_[sh['position'][:,:2],np.full(len(cells),island)].astype(np.float64)
  actual=_core.watershed_geometry_probe(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,100.,faces,centerq)
  metrics={}
  for name,path in controls:
   ix=[lookup[k] for k in path];rc=np.array([divmod(k,W) for k in path]);dist=np.r_[0,np.cumsum(np.linalg.norm(np.diff(rc,axis=0),axis=1)*100)]
   depth=stage[ix]-np.min(reconstructed[ix],axis=1)
   # Native ordinate minima can be away from coarse cell centre.
   minima=np.argmin(reconstructed[ix],axis=1);pts=np.array([[rows[n]['cx']+rows[n]['nx']*sh['x'][n,j],rows[n]['cz']+rows[n]['nz']*sh['x'][n,j],island] for n,j in zip(ix,minima)])
   rb=_core.watershed_geometry_probe(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,100.,faces,pts)
   actual_depth=rb[:,1]-rb[:,0];actual_depth[~np.isfinite(stage[ix])]=-1
   metrics[name]=dict(cells=path,length_m=float(dist[-1]),q_outlet_m3s=float(q[ix[-1],day]),maximum_depth_m=float(np.nanmax(actual_depth)),continuous_gt3_m=continuous(dist,actual_depth,3),continuous_gt1_5_m=continuous(dist,actual_depth,1.5),section_max_depth_m=float(np.nanmax(depth)))
  np.savez_compressed(d/f'watershed-{label}.npz',faces=faces,cells=cells,stage=stage,flow=q[:,day],position=sh['position'],x=sh['x'],bed=reconstructed)
  (d/f'watershed-{label}.bin').write_bytes(b'ZWS1'+struct.pack('<I',len(faces))+faces.astype('<f8').tobytes())
  report['cases'][label]=dict(day=day,year=day//336,day_of_year=day%336,solves=solves,metrics=metrics,readback_error_m=readback_error,face_count=len(faces),lake_storage_m3=float(season[f'lake_{lake_id}_volume_m3'][day]))
  print(node,label,'day',day,'readback',readback_error,'metrics',metrics,flush=True)
 write_json(d/'watershed-report.json',report)
 print(node,'complete',flush=True)
if __name__=='__main__':main()
