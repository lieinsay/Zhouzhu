"""将局部守恒网格及实际库存快照封装为生产 GroupWorld 隔离包。"""
from pathlib import Path
import argparse,hashlib,json,struct,sys
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from local_watershed_kernel import core as _core
from local_water_surface_check import check_surface
from skyisle_gen.island.weather import TYPES
from local_watershed_metrics import gauge_and_stem,sample_dates,read_frame,instant_gauge_curve,surface_outlet_stem

def write(path,value):path.write_text(json.dumps(value,ensure_ascii=False,indent=2),encoding='utf-8')

def snapshot_surface(mesh,state,frame,stage,ledger):
 volume=np.zeros_like(stage);volume[frame['cells']]=frame['volume']
 flux=frame.get('flow')
 if flux is None and not np.any(volume):flux=np.zeros(len(state['faces']))
 if flux is None and 'head_lo' in frame and 'manning_n' in ledger:
  low=np.zeros_like(stage);low[frame['cells']]=frame['head_lo']
  a,b=state['faces'][:,:2].T
  wet=np.flatnonzero((volume[a]>0)|((b>=0)&(volume[b.clip(min=0)]>0)))
  flux=np.zeros(len(a));down=b[wet].clip(min=0)
  flux[wet]=mesh.face_discharges(wet,stage[a[wet]],low[a[wet]],np.where(b[wet]>=0,stage[down],0.),
                                 np.where(b[wet]>=0,low[down],0.),ledger['manning_n'])
 if flux is None:
  faces=mesh.geometry(stage)
  return faces,b'ZWS1'+struct.pack('<I',len(faces))+faces.astype('<f8').tobytes(),'archived-storage-head',check_surface(state,stage,volume,faces)
 faces=mesh.flow_surface_geometry(stage,volume,flux)
 current=mesh.surface_current(stage,volume,flux)[state['triangles'][:,3]]
 records=np.column_stack((faces,current)).astype('<f8',copy=False)
 return faces,b'ZWS2'+struct.pack('<I',len(faces))+records.tobytes(),'conservative-connected-surface-v2',check_surface(state,stage,volume,faces)

def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--input',type=Path,default=ROOT/'build/local-watershed-20261105-v4')
 p.add_argument('--node',type=int,required=True);p.add_argument('--refinement',type=int,default=2)
 p.add_argument('--step',type=float,default=10800);p.add_argument('--initial-depth',type=float,default=0)
 p.add_argument('--run-tag',default='')
 p.add_argument('--preflight',action='store_true',help='仅封装预热前的实际干地形与零初始库存，供游戏网格预验')
 p.add_argument('--snapshot-day',type=int,help='只封装已接受的指定日正午水面，供同源水面预验')
 p.add_argument('--preview-output',action='store_true',help='将指定日诊断独立放入previews/<run-tag>，保留已拍的诊断包')
 p.add_argument('--opening-only',action='store_true',help='从已完成的真实续算只封装开局日期/时刻，单独放入previews；不作为完整平枯水验收')
 a=p.parse_args();d=a.input/str(a.node);md=d/f'refine-{a.refinement}'
 if sum((a.preflight,a.snapshot_day is not None,a.opening_only))>1:raise ValueError('choose one preflight/specified-day/opening-only mode')
 if a.preview_output and a.snapshot_day is None:raise ValueError('preview-output requires a specified snapshot day')
 wd=md/(f'water-step-{a.step:g}-init-{a.initial_depth:g}'+('-'+a.run_tag if a.run_tag else ''))
 source=json.loads((d/'source.json').read_text(encoding='utf-8'));j=source['island_metadata']
 if a.preflight:ledger=dict(kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest())
 else:
  ledger=json.loads((wd/'water-ledger.json').read_text(encoding='utf-8'));run=json.loads((wd/'run-info.json').read_text(encoding='utf-8'))
  if run['days']!=ledger['days'] or run['run_id']!=ledger['run_id'] or run['attempt']!=ledger['attempt']:raise ValueError('batch still running or ledger belongs to an earlier run')
 hm=md/'hydraulic';state=dict(np.load(hm/'mesh.npz'));state.update(json.loads((hm/'mesh.json').read_text(encoding='utf-8')))
 mesh=_core.local_mesh_restore(state);g=dict(np.load(d/'initial.npz'));app=np.load(d/'appearance.npz')
 H,W=g['height'].shape;land=g['island_id']>=0;res=j['raster']['res_m'];origin=j['raster']['origin_km']
 x0=origin[0]*1000+res*.5;z0=-origin[1]*1000+res*.5
 # Only exact original grid vertices are copied to the background. The full
 # actual triangle mesh overrides this coarse raster in the modeled domain.
 background=g['height'].copy();n=state['nodes'];rr=(n[:,1]-z0)/res;cc=(n[:,0]-x0)/res
 exact=(abs(rr-np.rint(rr))<1e-7)&(abs(cc-np.rint(cc))<1e-7)
 background[np.rint(rr[exact]).astype(int),np.rint(cc[exact]).astype(int)]=n[exact,2]+n[exact,3]
 lith=app['lith'].copy();lith[np.rint(rr[exact]).astype(int),np.rint(cc[exact]).astype(int)]=mesh.node_lith()[exact]
 nearest_file=d/'void-source-index.npy'
 if nearest_file.exists():nearest=np.load(nearest_file)
 else:
  _,nearest=_core.nearest_propagate(land.astype(np.uint8),max(H,W),res,None);np.save(nearest_file,nearest)
 if np.any(nearest<0):raise ValueError('source void extension incomplete')
 height=background.ravel()[nearest.ravel()].reshape(H,W).astype('<f4')
 island=g['island_id'].ravel()[nearest.ravel()].reshape(H,W).astype('u1');zero=np.zeros((H,W))
 raw=bytearray(b'ZZWG'+struct.pack('<IIIddd',8,H,W,res,x0,z0))
 # Auxiliary resources/rock walls were not simulated in this experiment.
 # Zero placeholders are explicit; no old post-window terrain is substituted.
 for value,typ in [(height,'<f4'),(g['coast_dist_m'],'<f4'),(island,'u1'),(app['landcover'],'u1'),(zero,'u1'),(zero,'u1'),(zero,'<f4'),(zero,'<u2'),(zero,'<u2'),(zero,'u1')]:raw.extend(np.asarray(value,dtype=typ).tobytes())
 for _ in range(7):raw.extend(zero.astype('u1').tobytes())
 raw.extend(zero.astype('<u2').tobytes())
 for value,typ in [(lith,'u1'),(zero,'u1'),(zero,'<f4')]:raw.extend(np.asarray(value,dtype=typ).tobytes())
 islands=[]
 for b in j['islands']:
  shore=g['coast_dist_m'][g['island_id']==b['id']]
  islands.append(dict(id=b['id'],rim_m=b['rim_m'],cliff_m=b['cliff_m'],keel_m=b['keel_m'],max_shore_m=float(max(shore))))
 if a.preflight:cases=[('initial',0)]
 else:
  daily=np.load(wd/'daily-summary.npz');start_day=ledger.get('start_day',0)
  has_flow=any(np.any(np.abs(daily[key])>1e-12) for key in ('mean_transfer_m3s','mean_ground_transfer_m3s') if key in daily)
  if not has_flow and (a.snapshot_day is not None or a.opening_only):gauge=None;curve=None;outlet_main=None
  else:
   gauge,curve=gauge_and_stem(daily,state['faces'],state['face_metrics']);curve=instant_gauge_curve(mesh,state,wd,ledger,gauge,daily,curve);outlet_main=surface_outlet_stem(daily,state['faces'])
  if a.opening_only:
   if ledger.get('moment_day',-1)<0:raise ValueError('completed run has no accepted opening moment')
   cases=[('opening',int(ledger['moment_day']))]
  else:cases=[('diagnostic',a.snapshot_day)] if a.snapshot_day is not None else list(sample_dates(ledger,curve).items())
  if a.snapshot_day is not None and not ledger['evaluation_start_day']<=a.snapshot_day<ledger['days']:raise ValueError('requested day is outside accepted snapshot period')
 audit=None
 if not a.preflight and a.snapshot_day is None and not a.opening_only:
  audit=json.loads((wd/'audit.json').read_text(encoding='utf-8'))
  if audit['water']['run_id']!=ledger['run_id'] or audit['water']['attempt']!=ledger['attempt']:raise ValueError('waterbody measurement belongs to a different run')
  cases=[(label,int(audit['cases'][label]['day'])) for label in ('opening','normal','dry') if label in audit['cases']]
 wx=np.load(d/'weather.npz');wc=json.loads((d/'weather-source.json').read_text(encoding='utf-8'))
 dry_level=mesh.dry_levels();report=dict(node=a.node,refinement=a.refinement,cases={},selection='before hydrologic warmup; empty initialized inventory' if a.preflight else 'accepted actual opening date/time from a completed continuation; opening preflight only, not complete seasonal acceptance' if a.opening_only else 'actual opening date/time; normal/dry dates from completed audit' if audit else 'accepted specified diagnostic noon snapshot')
 if not a.preflight:report['hydraulic_flow_available']=has_flow
 package_root=a.input/'previews'/(a.run_tag or ledger['run_id']) if a.opening_only or a.preview_output else a.input/'packages'
 if audit:report['case_selection']=audit.get('case_selection',dict(actual='transport',legacy=True))
 # Fixed geographic controls from the preceding failed sample, chosen before
 # this evolution. Horizontal poses stay fixed; elevation follows the source
 # surface while keeping the observer above the actual terrain.
 registered=ROOT/f'build/watershed-20261104/packages/{a.node}/normal/view.json'
 prior=json.loads(registered.read_text(encoding='utf-8'))['moments'] if registered.is_file() else []
 if not prior:
  xy=n[state['triangles'][:,:3],:2].mean(axis=1)
  centre=np.average(n[:,:2],axis=0,weights=n[:,6]);x,z=xy[np.argmin(np.linalg.norm(xy-centre,axis=1))]
  prior=[dict(name='domain_reference',target=[x,0.,z],eye=[x+res,2*res,z+res],height_probes=[[x,z]])]
 for label,day in cases:
  out=package_root/f'refine-{a.refinement}'/str(a.node)/label;out.mkdir(parents=True,exist_ok=True)
  frame=dict(cells=np.array([],dtype=np.int32),stage=np.array([]),volume=np.array([]),seconds=27000.) if a.preflight else read_frame(wd,label,day,ledger);stage=dry_level.copy();stage[frame['cells']]=frame['stage'];hour=float(frame['seconds']/3600)
  faces,encoded,surface_model,surface_audit=snapshot_surface(mesh,state,frame,stage,ledger);wet=_core.watershed_wet_faces(faces)[:,2:].reshape(-1,3,4)
  A,B,C=wet[:,0],wet[:,1],wet[:,2]
  area=abs((B[:,0]-A[:,0])*(C[:,1]-A[:,1])-(B[:,1]-A[:,1])*(C[:,0]-A[:,0]))*.5
  actual_volume=float(np.sum(area*np.mean(wet[:,:,3]-wet[:,:,2],axis=1)))
  inventory=float(sum(frame['volume']));volume_error=actual_volume-inventory
  if abs(volume_error)>max(1e-4,inventory*1e-9):raise ValueError(f'water mesh inventory mismatch: {volume_error}')
  (out/'terrain.bin').write_bytes(raw)
  (out/'watershed.bin').write_bytes(encoded)
  year=day//336;doy=day%336
  solid=json.loads((md/'solid-ledger.json').read_text(encoding='utf-8'))
  info=dict(source=dict(node=a.node,seed=42,lat=j['meta']['lat'],lon=j['meta']['lon'],geometry_kernel_sha256=solid['kernel_sha256'],geometry_model_id=solid.get('model_id'),water_kernel_sha256=None if a.preflight else ledger['kernel_sha256'],water_model_id=None if a.preflight else ledger['model_id'],water_run_id=None if a.preflight else ledger['run_id']),islands=islands,hydro=dict(watershed_snapshot=1,year=year,day_of_year=doy,hour=hour,scope='before hydrologic warmup; initialized empty inventory' if a.preflight else 'accepted conservative river/lake inventory at recorded source time'),villages=[],docks=[],missing_products=['updated landcover','resources','settlements','rockwall survey','resolved conduit geometry'])
  info['source']['water_surface_model']=surface_model
  info['source']['surface_audit']=surface_audit
  write(out/'world.json',info)
  (out/'sites.tsv').write_text(''.join(f"island\t{b['id']}\t{b['rim_m']}\t{b['cliff_m']}\t{b['keel_m']}\t{b['max_shore_m']}\n" for b in islands),encoding='utf-8')
  P=wx[f'precip_mm_{year}'];T=wx[f'temp_c_{year}']
  climate=f"# year_days 336 precip_mm {sum(P)}\n# calendar seasons 4 months_per_season 3 days_per_month 28 solstice_n 126\n# sun lat {j['meta']['lat']} lon {j['meta']['lon']} tilt 34\n# climate ref_m {wc['reference_height_m']} lapse {wc['lapse_c_km']} rim_m {j['islands'][0]['rim_m']} fog_rise_m 800 snow_temp 0.5\n"
  weather=climate+''.join(f'{k}\t{float(P[k])}\t{float(T[k])}\t{TYPES[int(wx[f"type_{year}"][k])]}\t{float(wx[f"wind_from_deg_{year}"][k])}\t{float(wx[f"wind_ms_{year}"][k])}\t{int(wx[f"sailable_{year}"][k])}\t{int(wx[f"storm_event_{year}"][k])}\n' for k in range(len(P)))
  (out/'weather.tsv').write_text(weather,encoding='utf-8')
  moments=[]
  for old in prior:
   x,z=old['target'][0],old['target'][2]
   query=np.array([[x,z,source['island']]],dtype=np.float64)
   sampled=_core.watershed_geometry_probe(np.ascontiguousarray(background),g['island_id'],x0,z0,res,faces,query)[0]
   y=float(max(sampled[0],sampled[1]));dy=y-old['target'][1]
   eye_sample=_core.watershed_geometry_probe(np.ascontiguousarray(background),g['island_id'],x0,z0,res,faces,np.array([[old['eye'][0],old['eye'][2],source['island']]],dtype=np.float64))[0]
   moments.append(dict(name='previous_main' if old['name']=='main' else old['name'],target=[x,y,z],eye=[old['eye'][0],max(old['eye'][1]+dy,float(eye_sample[0])+35),old['eye'][2]],height_probes=old['height_probes']))
  if not a.preflight and gauge is not None:
   routes=[('current_main',gauge['cells'])]
   if outlet_main and outlet_main['cells'][len(outlet_main['cells'])//2]!=gauge['cells'][len(gauge['cells'])//2]:routes.append(('surface_outlet_main',outlet_main['cells']))
   for name,path in routes:
    at=len(path)//2;cell=path[at];local=state['triangles'][state['triangles'][:,3]==cell,:3].ravel();bottom=int(local[np.argmin(n[local,2]+n[local,3])]);center=state['cell_metrics'][cell,:2];point=n[bottom,:2]*.99+center*.01
    before=state['cell_metrics'][path[max(0,at-1)],:2];after=state['cell_metrics'][path[min(len(path)-1,at+1)],:2];direction=after-before;length=float(np.linalg.norm(direction));normal=np.array([-direction[1],direction[0]])/length if length>1e-9 else np.array([1.,0.]);eye=point+normal*120
    query=np.array([[point[0],point[1],source['island']],[eye[0],eye[1],source['island']]],dtype=np.float64);sample=_core.watershed_geometry_probe(np.ascontiguousarray(background),g['island_id'],x0,z0,res,faces,query)
    y=float(max(sample[0,0],sample[0,1]));moments.insert(0,dict(name=name,target=[float(point[0]),y,float(point[1])],eye=[float(eye[0]),float(max(y+80,sample[1,0]+35)),float(eye[1])],height_probes=[[float(point[0]),float(point[1])]]))
  if audit is not None and audit['normal_waterbody_control']['anchor_cell'] is not None:
   control=audit['normal_waterbody_control'];x,z=control['anchor_x'],control['anchor_z'];eye_x,eye_z=x+300,z+240
   query=np.array([[x,z,source['island']],[eye_x,eye_z,source['island']]],dtype=np.float64);sample=_core.watershed_geometry_probe(np.ascontiguousarray(background),g['island_id'],x0,z0,res,faces,query);y=float(max(sample[0,0],sample[0,1]))
   moments.append(dict(name='largest_waterbody',target=[x,y,z],eye=[eye_x,float(max(y+240,sample[1,0]+35)),eye_z],height_probes=[[x,z]]))
  # Interior triangle centroids avoid assigning an ambiguous two-sided cell
  # stage to a shared edge. A deterministic sample covers all wet positions.
  centroids=wet.mean(axis=1) if len(wet) else faces[:,2:].reshape(-1,3,4).mean(axis=1);take=np.linspace(0,len(centroids)-1,min(1500,len(centroids)),dtype=int)
  queries=centroids[take][:,[0,1]].tolist()
  queries.extend([[m['target'][0],m['target'][2]] for m in moments])
  write(out/'view.json',dict(node=a.node,label=label,day=doy,year=year,hour=hour,moments=moments,queries=queries,diagnostic_sample=True))
  (out/'focus.tsv').write_text(''.join(' '.join(map(str,m['target']))+'\n' for m in moments),encoding='utf-8')
  write(out/'manifest.json',{f.name:hashlib.sha256(f.read_bytes()).hexdigest() for f in out.iterdir() if f.is_file() and f.name!='manifest.json'})
  gauge_flow=None if a.preflight or gauge is None else (float(frame['flow'][gauge['face']]*gauge['orientation']) if label=='opening' else float(curve[day-start_day]))
  report['cases'][label]=dict(day=day,year=year,day_of_year=doy,hour=hour,inventory_m3=inventory,mesh_volume_m3=actual_volume,volume_error_m3=volume_error,wet_area_m2=float(sum(area)),maximum_depth_m=float(np.max(wet[:,:,3]-wet[:,:,2])) if len(wet) else 0.,faces=len(faces),outlet_m3_day=None if a.preflight else float(daily['exit_m3'][day-start_day]),gauge_m3s=gauge_flow)
  print(a.node,label,report['cases'][label],flush=True)
 report_path=package_root/f'opening-{a.node}-r{a.refinement}.json' if a.opening_only else package_root/f'snapshot-{a.node}-r{a.refinement}.json' if a.preview_output else md/('preflight-report.json' if a.preflight else 'package-report.json')
 write(report_path,report)
if __name__=='__main__':main()
