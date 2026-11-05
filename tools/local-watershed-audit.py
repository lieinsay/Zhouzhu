"""独立量测已接受的局部网格、实际库存和实际通量主干；不重算地貌或水文。"""
from pathlib import Path
import argparse,json,sys
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from local_watershed_kernel import core as _core
from local_watershed_metrics import gauge_and_stem,sample_dates,bed_profile,read_frame,instant_gauge_curve,frame_gauge_flow,upstream_links,measured_connection,gauge_section,outlet_partition,directed_transfers,connected_level_region,surface_outlet_stem,surface_witness_at_time,region_boundary_transfers,select_case_gauge

def write(path,value):path.write_text(json.dumps(value,ensure_ascii=False,indent=2),encoding='utf-8')

def longest(distance,depth,threshold):
 best=run=0.
 for length,a,b in zip(np.diff(distance),depth[:-1],depth[1:]):
  if min(a,b)>threshold:run+=length
  elif max(a,b)<=threshold:run=0.
  elif a>threshold:run+=length*(a-threshold)/(a-b);best=max(best,run);run=0.
  else:run=length*(b-threshold)/(b-a)
  best=max(best,run)
 return float(best)

def wet_measure(faces,owners=None,inventory=None):
 # Clipping preserves the face's integer metadata. In this measurement-only
 # copy, carry the hydraulic cell ID through clipping; coordinates stay exact.
 raw=np.ascontiguousarray(faces)
 if owners is not None:raw=raw.copy();raw[:,0]=owners
 clipped=_core.watershed_wet_faces(raw);wet=clipped[:,2:].reshape(-1,3,4)
 if not len(wet):
  result=dict(volume_m3=0.,area_m2=0.,maximum_depth_m=0.,x_span_m=0.,z_span_m=0.)
  if inventory is not None:result.update(maximum_cell_volume_error_m3=float(np.max(abs(inventory))),sum_absolute_cell_volume_error_m3=float(np.sum(abs(inventory))))
  return result
 a,b,c=wet[:,0],wet[:,1],wet[:,2];area=abs((b[:,0]-a[:,0])*(c[:,1]-a[:,1])-(b[:,1]-a[:,1])*(c[:,0]-a[:,0]))*.5
 triangle_volume=area*np.mean(wet[:,:,3]-wet[:,:,2],axis=1)
 result=dict(volume_m3=float(np.sum(triangle_volume)),area_m2=float(sum(area)),maximum_depth_m=float(np.max(wet[:,:,3]-wet[:,:,2])),x_span_m=float(np.ptp(wet[:,:,0])),z_span_m=float(np.ptp(wet[:,:,1])))
 if inventory is not None:
  measured=np.bincount(clipped[:,0].astype(np.int64),weights=triangle_volume,minlength=len(inventory));error=measured-inventory
  result.update(maximum_cell_volume_error_m3=float(np.max(abs(error))),sum_absolute_cell_volume_error_m3=float(np.sum(abs(error))))
 return result

def compare_steps(a):
 md=a.input/str(a.node)/f'refine-{a.refinement}';hm=md/'hydraulic'
 state=dict(np.load(hm/'mesh.npz'));state.update(json.loads((hm/'mesh.json').read_text(encoding='utf-8')));mesh=_core.local_mesh_restore(state);dry=mesh.dry_levels()
 def accepted(folder):
  water=json.loads((folder/'water-ledger.json').read_text(encoding='utf-8'));info=json.loads((folder/'run-info.json').read_text(encoding='utf-8'))
  if info['run_id']!=water['run_id'] or info['attempt']!=water['attempt'] or info['days']!=water['days']:raise ValueError('time comparison needs complete matching runs')
  with np.load(folder/'daily-summary.npz') as archive:daily={k:archive[k] for k in archive.files}
  return folder,water,info,daily
 runs=[accepted(md/(f'water-step-{step:g}-init-{a.initial_depth:g}'+('-'+tag if tag else ''))) for step,tag in ((a.step,a.run_tag),(a.compare_step,a.compare_tag))]
 base,other=runs
 reference=accepted(a.gauge_run) if a.gauge_run else base
 for key in ('model_id','mesh_sha','weather_sha','parameters_sha'):
  if base[2][key]!=other[2][key] or base[2][key]!=reference[2][key]:raise ValueError(f'time comparison source mismatch: {key}')
 if base[1]['kernel_sha256']!=other[1]['kernel_sha256']:raise ValueError('time comparison must use the same numerical kernel')
 restart=other[1].get('resume_checkpoint')
 if not restart:raise ValueError('time comparison needs an actual shared prewarm checkpoint')
 with np.load(restart) as archive:checkpoint={k:archive[k] for k in archive.files}
 checkpoint_day=int(checkpoint['day'])
 if base[1].get('start_day',0)==checkpoint_day+1 and base[1].get('resume_checkpoint'):canonical=Path(base[1]['resume_checkpoint'])
 else:canonical=base[0]/'checkpoints'/base[1]['run_id']/f"attempt-{base[1]['attempt']}"/f'{checkpoint_day:04}.npz'
 with np.load(canonical) as original:
  for key in ('day','cells','volume','active','active_head_hi','active_head_lo','next_step'):
   if not np.array_equal(checkpoint[key],original[key]):raise ValueError(f'time comparison starts from a different state: {key}')
 if other[1].get('start_day',0)!=checkpoint_day+1:raise ValueError('time comparison restart date mismatch')
 first=max(run[1]['evaluation_start_day'] for run in runs);last=min(run[1]['days'] for run in runs)
 if last-first<336:raise ValueError('time comparison needs one complete shared weather year')
 if reference[1]['evaluation_start_day']>first or reference[1]['days']<last:raise ValueError('reference gauge series does not cover the shared comparison period')
 gauge,fallback=gauge_and_stem(reference[3],state['faces'],state['face_metrics']);curves=[]
 outlet=surface_outlet_stem(reference[3],state['faces']);regions={'transport_path':np.array(gauge['cells'],dtype=np.int32)}
 if outlet:regions['surface_outlet_path']=np.array(outlet['cells'],dtype=np.int32)
 reference_audit=reference[0]/'audit.json'
 if reference_audit.exists():
  audited=json.loads(reference_audit.read_text(encoding='utf-8'))
  if audited['water']['run_id']==reference[1]['run_id'] and 'normal_near_level_core' in audited:regions['normal_near_level_core']=np.array(audited['normal_near_level_core']['normal_cells'],dtype=np.int32)
 selection_gauge,case_selection=select_case_gauge(gauge,outlet,a.case_gauge);cache_name='outlet-gauge-curve.npz' if case_selection['actual']=='surface-outlet' else 'gauge-curve.npz'
 if selection_gauge['mode']=='underground_exit':raise ValueError('time comparison requires a physical surface gauge')
 for folder,water,_,daily in runs:curves.append(instant_gauge_curve(mesh,state,folder,water,selection_gauge,daily,fallback,cache_name))
 def arrays(frame):
  volume=np.zeros(len(dry));volume[frame['cells']]=frame['volume'];head=dry.copy();low=np.zeros(len(dry));head[frame['cells']]=frame['stage'];low[frame['cells']]=frame['head_lo'];return volume,head,low
 rows=[]
 for day in range(first,last):
  frames=[read_frame(run[0],'normal',day,run[1]) for run in runs];values=[arrays(frame) for frame in frames];vb,hb,lb=values[0];vo,ho,lo=values[1];vsum=float(np.sum(vb))
  region_error={key:float(np.max(abs((ho[cells]-hb[cells])+(lo[cells]-lb[cells])))) if len(cells) else 0. for key,cells in regions.items()}
  rows.append(dict(day=day,base_stock_m3=vsum,other_stock_m3=float(np.sum(vo)),relative_stock_difference=float((np.sum(vo)-vsum)/max(1.,vsum)),relative_cell_volume_l1=float(np.sum(abs(vo-vb))/max(1.,vsum)),maximum_head_difference_m=float(np.max(abs((ho-hb)+(lo-lb)))),region_maximum_head_difference_m=region_error,base_gauge_m3s=float(curves[0][day-base[1].get('start_day',0)]),other_gauge_m3s=float(curves[1][day-other[1].get('start_day',0)])))
 def budget(run):
  _,water,_,daily=run;lo=first-water.get('start_day',0);hi=last-water.get('start_day',0)
  b=dict(initial=float(daily['total_storage'][lo-1]) if lo else water['initial'],final=float(daily['total_storage'][hi-1]))
  for name,key in (('input','input_m3'),('outlet','exit_m3'),('evap','evap_m3'),('seep','seep_m3')):b[name]=float(np.sum(daily[key][lo:hi]))
  b['residual']=b['initial']+b['input']-b['outlet']-b['evap']-b['seep']-b['final'];b['outlet_partition']=outlet_partition(daily,state['faces'],lo,hi);return b
 reference_curve=curves[0] if reference is base else instant_gauge_curve(mesh,state,reference[0],reference[1],selection_gauge,reference[3],fallback,cache_name)
 selection_period=dict(reference[1],days=last,evaluation_start_day=first);dates=sample_dates(selection_period,reference_curve);cases={}
 for label,day in dates.items():
  if not first<=day<last:continue
  case=[]
  for run in runs:
   fr=read_frame(run[0],label,day,run[1]);_,stage,_=arrays(fr);distance,depth,_,_=bed_profile(state,gauge['cells'],gauge['links'],gauge['end_face'],stage)
   measured=dict(maximum_sample_depth_m=float(max(0.,max(depth))),continuous_gt3_m=longest(distance,depth,3),continuous_gt1_5_m=longest(distance,depth,1.5))
   if outlet:
    d_,h_,_,_=bed_profile(state,outlet['cells'],outlet['links'],outlet['end_face'],stage);measured['surface_outlet_main']=dict(maximum_sample_depth_m=float(max(0.,max(h_))),continuous_gt3_m=longest(d_,h_,3),continuous_gt1_5_m=longest(d_,h_,1.5))
   case.append(measured)
  cases[label]=dict(day=int(day),base=case[0],other=case[1])
 qbase=np.array([r['base_gauge_m3s'] for r in rows]);qother=np.array([r['other_gauge_m3s'] for r in rows]);qscale=float(np.sqrt(np.mean(qbase*qbase)))
 report=dict(node=a.node,refinement=a.refinement,first_day=first,end_day_exclusive=last,shared_days=last-first,source_inputs_identical=True,kernel_sha256=base[1]['kernel_sha256'],base=dict(maximum_step_s=a.step,run_id=base[1]['run_id'],budget=budget(base)),other=dict(maximum_step_s=a.compare_step,run_id=other[1]['run_id'],resume_checkpoint=other[1].get('resume_checkpoint'),budget=budget(other)),gauge_face=gauge['face'],gauge_and_dates_reference_run=reference[1]['run_id'],maximum_relative_stock_difference=max(abs(r['relative_stock_difference']) for r in rows),maximum_relative_cell_volume_l1=max(r['relative_cell_volume_l1'] for r in rows),maximum_head_difference_m=max(r['maximum_head_difference_m'] for r in rows),maximum_gauge_difference_m3s=float(np.max(abs(qother-qbase))),relative_gauge_rms_difference=float(np.sqrt(np.mean((qother-qbase)**2))/qscale) if qscale>0 else None,cases_on_same_dates=cases,daily=rows,definition='same geometry, forcing history and numerical kernel; same reference physical gauge and calendar instants; comparison starts after a shared actual prewarm checkpoint')
 report['region_maximum_head_difference_m']={key:max(row['region_maximum_head_difference_m'][key] for row in rows) for key in regions}
 report['gauge_face']=selection_gauge['face'];report['case_selection']=case_selection
 output=md/f'time-step-comparison-{a.compare_step:g}-{a.compare_tag}.json';write(output,report);print(json.dumps({k:v for k,v in report.items() if k!='daily'},ensure_ascii=False),flush=True)

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,default=ROOT/'build/local-watershed-20261105-v4');p.add_argument('--node',type=int,required=True);p.add_argument('--refinement',type=int,default=2);p.add_argument('--step',type=float,default=10800);p.add_argument('--run-tag',default='');p.add_argument('--initial-depth',type=float,default=0)
 p.add_argument('--compare-step',type=float);p.add_argument('--compare-tag',default='dt1p5h-blocks-v4');p.add_argument('--gauge-run',type=Path)
 p.add_argument('--case-gauge',choices=('transport','surface-outlet'),default='transport',help='平枯水选日测站；surface-outlet为最大已解析地表出岛口，缺失时明确标注，仅保留水体观察日期')
 a=p.parse_args()
 if a.compare_step is not None:compare_steps(a);return
 d=a.input/str(a.node);md=d/f'refine-{a.refinement}';wd=md/(f'water-step-{a.step:g}-init-{a.initial_depth:g}'+('-'+a.run_tag if a.run_tag else ''))
 hm=md/'hydraulic';s=dict(np.load(hm/'mesh.npz'));s.update(json.loads((hm/'mesh.json').read_text(encoding='utf-8')));mesh=_core.local_mesh_restore(s)
 solid=json.loads((md/'solid-ledger.json').read_text(encoding='utf-8'));water=json.loads((wd/'water-ledger.json').read_text(encoding='utf-8'));run=json.loads((wd/'run-info.json').read_text(encoding='utf-8'))
 if run['days']!=water['days'] or run['run_id']!=water['run_id'] or run['attempt']!=water['attempt']:raise ValueError('batch is still running or ledger belongs to a different run')
 n=s['nodes'];tri=s['triangles'];cm=s['cell_metrics'];faces=s['faces'];face_lo=np.minimum(n[faces[:,2],2]+n[faces[:,2],3],n[faces[:,3],2]+n[faces[:,3],3])
 ground=n[:,2]+n[:,3];center=np.full(len(cm),-1,dtype=int);center[tri[:,3]]=tri[:,0]
 floor_tri=np.all(n[tri[:,:3],2]<=n[tri[:,:3],5],axis=1)
 measured_rock=float(np.dot(s['triangle_area'],np.mean(n[tri[:,:3],2],axis=1)))
 measured_soil=float(np.dot(s['triangle_area'],np.mean(n[tri[:,:3],3],axis=1))*(1-s['porosity']))
 ds=np.load(wd/'daily-summary.npz');first=water['evaluation_start_day'];start_day=water.get('start_day',0)
 gauge,curve=gauge_and_stem(ds,faces,s['face_metrics']);curve=instant_gauge_curve(mesh,s,wd,water,gauge,ds,curve);path=gauge['cells'];links=gauge['links'];mouth_face=gauge['end_face'];path_set=set(path)
 surface_links=upstream_links(ds,faces,path,False);all_links=upstream_links(ds,faces,path,True)
 outlet_main=surface_outlet_stem(ds,faces);outlet_path_set=set(outlet_main['cells']) if outlet_main else set()
 selection_gauge,selection=select_case_gauge(gauge,outlet_main,a.case_gauge)
 selection_curve=curve if selection_gauge['face']==gauge['face'] else instant_gauge_curve(mesh,s,wd,water,selection_gauge,ds,curve,'outlet-gauge-curve.npz')
 dates=sample_dates(water,selection_curve)
 coast_faces={}
 for ca,cb,fi,below,q_ in directed_transfers(ds,faces):
  if cb<0 and not below and fi>=0:coast_faces.setdefault(ca,[]).append(fi)
 coast_surface_links=upstream_links(ds,faces,coast_faces,False);coast_all_links=upstream_links(ds,faces,coast_faces,True)
 gauge['face_length_m']=float(s['face_metrics'][gauge['face'],0])
 prior=json.loads((ROOT/f'build/watershed-20261104/packages/{a.node}/normal/view.json').read_text(encoding='utf-8'))
 lake_target=next(m['target'] for m in prior['moments'] if m['name']=='lake');tx,tz=lake_target[0],lake_target[2]
 old=json.loads((ROOT/f'build/watershed-20261104/budget/{a.node}/seasons-k1-init0.json').read_text(encoding='utf-8'))
 old_lake=next(l for l in old['lakes'] if l['source_id']==(13 if a.node==4398 else 121))
 with np.load(d/'initial.npz') as initial:width=initial['height'].shape[1]
 control_quads=sorted({min(int(k)//width for k in t)*width+min(int(k)%width for k in t) for t in old_lake['triangles']})
 region=np.isin(cm[:,3].astype(np.int64),control_quads)
 ix=first-start_day;initial_eval=float(ds['total_storage'][ix-1]) if ix else water['initial']
 eval_budget=dict(initial=initial_eval,final=float(ds['total_storage'][-1]),input=float(sum(ds['input_m3'][ix:])),evap=float(sum(ds['evap_m3'][ix:])),seep=float(sum(ds['seep_m3'][ix:])),outlet=float(sum(ds['exit_m3'][ix:])))
 eval_budget['residual']=eval_budget['initial']+eval_budget['input']-eval_budget['evap']-eval_budget['seep']-eval_budget['outlet']-eval_budget['final']
 eval_budget['outlet_partition']=outlet_partition(ds,faces,ix,len(ds['exit_m3']))
 report=dict(node=a.node,refinement=a.refinement,solid=solid,water=water,evaluation_budget=eval_budget,geometry=dict(rock_m3=measured_rock,solid_soil_m3=measured_soil,rock_ledger_difference_m3=measured_rock-solid['rock1'],soil_ledger_difference_m3=measured_soil-solid['soil1'],minimum_loose_m=float(min(n[:,3])),minimum_rock_above_floor_m=float(min(n[:,2]-n[:,5]))),main=gauge,control_region=dict(source_lake_id=old_lake['source_id'],original_source_quads=control_quads,definition='source grid quads intersected by the preceding basin triangles; geographic control region, not a new lake quota'),cases={})
 report['surface_outlet_main']=outlet_main
 report['case_selection']=selection
 dry_level=np.load(wd/'dry-levels.npy')
 normal_region=None;normal_anchor=None;normal_core=np.empty(0,dtype=np.int32)
 for label in ['normal']+[key for key in dates if key!='normal']:
  day=dates[label]
  fr=read_frame(wd,label,day,water);stage=dry_level.copy();stage[fr['cells']]=fr['stage'];volume=np.zeros(len(cm));volume[fr['cells']]=fr['volume']
  geom=mesh.geometry(stage.tolist());all_wet=wet_measure(geom,tri[:,3],volume);all_wet['inventory_m3']=float(sum(fr['volume']));all_wet['volume_error_m3']=all_wet['volume_m3']-all_wet['inventory_m3']
  floor_wet=wet_measure(geom[floor_tri]);all_wet.update(fixed_floor_wet_area_m2=floor_wet['area_m2'],fixed_floor_water_column_volume_m3=floor_wet['volume_m3'])
  distance,depth,points,beds=bed_profile(s,path,links,mouth_face,stage)
  np.savez_compressed(wd/f'profile-{label}.npz',distance=distance,depth=depth,position=points,bed=beds)
  stem=dict(length_m=float(distance[-1]),maximum_sample_depth_m=float(max(0.,max(depth))),continuous_gt3_m=longest(distance,depth,3),continuous_gt1_5_m=longest(distance,depth,1.5),definition='least-saddle terrain path through the mean-flow stem; includes lake/backwater reaches; boundary depth uses the lower of adjoining stages, so continuous-depth lengths are conservative mesh-path measurements')
  parent=np.arange(len(cm))
  def root(k):
   while parent[k]!=k:parent[k]=parent[parent[k]];k=int(parent[k])
   return k
  for fi,(ca,cb,_,_) in enumerate(faces):
   ca=int(ca);cb=int(cb)
   if cb>=0 and volume[ca]>0 and volume[cb]>0 and min(stage[ca],stage[cb])>face_lo[fi]+1e-9:
    ra,rb=root(ca),root(cb)
    if ra!=rb:parent[rb]=ra
  groups={}
  for k in fr['cells']:groups.setdefault(root(int(k)),[]).append(int(k))
  ranked=sorted(groups.values(),key=lambda members:float(sum(volume[members])),reverse=True)
  if label=='normal':
   normal_region=np.array(ranked[0] if ranked else [],dtype=np.int32)
   if len(normal_region):
    normal_anchor=int(normal_region[np.argmax(volume[normal_region])]);local=tri[tri[:,3]==normal_anchor,:3].ravel();bottom_node=int(local[np.argmin(ground[local])]);point=n[bottom_node,:2]*.99+cm[normal_anchor,:2]*.01
   report['normal_waterbody_control']=dict(normal_day=int(day),anchor_cell=normal_anchor,anchor_x=float(point[0]) if normal_anchor is not None else None,anchor_z=float(point[1]) if normal_anchor is not None else None,normal_cells=normal_region.tolist(),definition='largest normal-time connected surface-water inventory; anchor in its largest-stock cell; fixed normal footprint may contain river reaches and is not automatically a lake')
   sensitivity=[]
   for tolerance in (.001,.01,.1):
    core=connected_level_region(faces,face_lo,volume,stage,normal_anchor,tolerance);mask=np.zeros(len(cm),dtype=bool);mask[core]=True
    sensitivity.append(dict(tolerance_m=tolerance,cells=len(core),inventory_m3=float(sum(volume[core])),**wet_measure(geom[mask[tri[:,3]]])))
    if tolerance==.01:normal_core=core
   report['normal_near_level_core']=dict(normal_day=int(day),anchor_cell=normal_anchor,anchor_stage_m=float(stage[normal_anchor]) if normal_anchor is not None else None,tolerance_m=.01,normal_cells=normal_core.tolist(),sensitivity=sensitivity,mean_surface_path_to_main=measured_connection(normal_core,surface_links,ds),mean_path_to_main_including_underground=measured_connection(normal_core,all_links,ds),definition='physically connected wet cells within 1 cm of the normal anchor stage; 1/10/100 mm sensitivity reported; can include backwater and is not a lake classification or generation target')
   report['normal_near_level_core'].update(mean_surface_path_to_any_coast=measured_connection(normal_core,coast_surface_links,ds),mean_path_to_any_coast_including_underground=measured_connection(normal_core,coast_all_links,ds))
   core_mask=np.zeros(len(cm),dtype=bool);core_mask[normal_core]=True;report['normal_near_level_core']['mean_boundary_transfers']=region_boundary_transfers(ds,faces,core_mask)
  components=[]
  for members in ranked[:5]:
   member_mask=np.zeros(len(cm),dtype=bool);member_mask[members]=True;geometry=wet_measure(geom[member_mask[tri[:,3]]])
   floor=wet_measure(geom[member_mask[tri[:,3]]&floor_tri])
   components.append(dict(**geometry,inventory_m3=float(sum(volume[members])),cells=len(members),stage_range_m=[float(min(stage[members])),float(max(stage[members]))],fixed_floor_wet_area_m2=floor['area_m2'],fixed_floor_water_column_volume_m3=floor['volume_m3']))
  normal_mask=np.zeros(len(cm),dtype=bool);normal_mask[normal_region]=True
  tracked=dict(**wet_measure(geom[normal_mask[tri[:,3]]]),inventory_m3=float(sum(volume[normal_region])),anchor_wet=bool(normal_anchor is not None and volume[normal_anchor]>0),surface_path_to_main=measured_connection(normal_region,surface_links,ds),path_to_main_including_underground=measured_connection(normal_region,all_links,ds))
  floor=wet_measure(geom[normal_mask[tri[:,3]]&floor_tri]);tracked.update(fixed_floor_wet_area_m2=floor['area_m2'],fixed_floor_water_column_volume_m3=floor['volume_m3'])
  lake=dict(x=float(tx),z=float(tz),wet=bool(np.any(volume[region]>0)),region_inventory_m3=float(sum(volume[region])))
  lake['region_geometry']=wet_measure(geom[region[tri[:,3]]])
  if lake['wet']:
   overlap={}
   for k in fr['cells'][region[fr['cells']]]:r=root(int(k));overlap[r]=overlap.get(r,0.)+volume[k]
   r=max(overlap,key=overlap.get);component=np.array(groups[r],dtype=np.int32)
   mask=np.zeros(len(cm),dtype=bool);mask[component]=True
   lake.update(wet_measure(geom[mask[tri[:,3]]]),inventory_m3=float(sum(volume[component])),cells=len(component),stage_range_m=[float(min(stage[component])),float(max(stage[component]))],touches_measured_main=bool(path_set&set(map(int,component))))
   floor=wet_measure(geom[mask[tri[:,3]]&floor_tri]);lake.update(fixed_floor_wet_area_m2=floor['area_m2'],fixed_floor_water_column_volume_m3=floor['volume_m3'])
   outgoing=underground=0.
   for ca,cb,fi,below,q_ in directed_transfers(ds,faces):
    if 0<=ca<len(mask) and mask[ca] and (cb<0 or cb>=len(mask) or not mask[cb]):
     outgoing+=q_
     if below:underground+=q_
   lake.update(evaluation_mean_outgoing_m3s=float(outgoing),evaluation_mean_underground_outgoing_m3s=float(underground))
   lake.update(surface_path_to_main=measured_connection(component,surface_links,ds),path_to_main_including_underground=measured_connection(component,all_links,ds))
  instant=None
  if label=='opening':
   instant=float(fr['flow'][gauge['face']]*gauge['orientation'])
   if gauge['mode']!='underground_exit' and abs(instant-frame_gauge_flow(mesh,s,fr,water,gauge,dry_level))>1e-8*max(1.,abs(instant)):raise ValueError('opening face-flow serialization mismatch')
  flow=instant if label=='opening' else float(curve[day-start_day]);head_low=np.zeros(len(cm));head_low[fr['cells']]=fr['head_lo'];section=gauge_section(s,gauge,stage,head_low,flow) if gauge['mode']!='underground_exit' else None
  core_mask=np.zeros(len(cm),dtype=bool);core_mask[normal_core]=True;core_roots={root(int(k)) for k in normal_core if volume[k]>0}
  core_state=dict(**wet_measure(geom[core_mask[tri[:,3]]]),inventory_m3=float(sum(volume[normal_core])),wet_components_in_region=len(core_roots),surface_connected_to_measured_main=any(path_set&set(groups[k]) for k in core_roots),definition='fixed normal 1 cm near-level footprint; physical wet connection at this actual instant; no depth or biological-passage guarantee')
  core_state['surface_connected_to_outlet_main']=any(outlet_path_set&set(groups[k]) for k in core_roots) if outlet_main else None
  wet_coast_roots={root(int(ca)) for ca,items in coast_faces.items() if volume[ca]>0 and any(stage[ca]>face_lo[fi]+1e-9 for fi in items)}
  core_state.update(continuous_wet_surface_to_any_coast=bool(core_roots&wet_coast_roots),surface_flow_witness=surface_witness_at_time(mesh,s,report['normal_near_level_core']['mean_surface_path_to_any_coast'],stage,head_low,water['manning_n'],coast_faces))
  inlet=report['normal_near_level_core']['mean_boundary_transfers']['strongest_surface_inlet'];core_state['flow_at_strongest_mean_surface_inlet_m3s']=frame_gauge_flow(mesh,s,fr,water,inlet,dry_level) if inlet else None
  core_floor=wet_measure(geom[core_mask[tri[:,3]]&floor_tri]);core_state.update(fixed_floor_wet_area_m2=core_floor['area_m2'],fixed_floor_water_column_volume_m3=core_floor['volume_m3'])
  report['cases'][label]=dict(day=int(day),hour=float(fr['seconds']/3600),whole_domain_outlet_m3_day=float(ds['exit_m3'][day-start_day]),main_gauge_m3s=flow,gauge_section=section,main=stem,water_geometry=all_wet,fixed_lake_component=lake,surface_components_count=len(groups),largest_surface_components=components,fixed_normal_waterbody_region=tracked,fixed_normal_near_level_core=core_state)
  report['cases'][label]['selection_gauge_m3s']=frame_gauge_flow(mesh,s,fr,water,selection_gauge,dry_level) if label=='opening' and selection_gauge['mode']!='underground_exit' else (float(selection_curve[day-start_day]) if label!='opening' else None)
  if outlet_main:
   distance_,depth_,points_,beds_=bed_profile(s,outlet_main['cells'],outlet_main['links'],outlet_main['end_face'],stage)
   np.savez_compressed(wd/f'profile-surface-outlet-{label}.npz',distance=distance_,depth=depth_,position=points_,bed=beds_)
   outlet_flow=frame_gauge_flow(mesh,s,fr,water,outlet_main,dry_level)
   report['cases'][label]['surface_outlet_main']=dict(gauge_m3s=outlet_flow,gauge_section=gauge_section(s,outlet_main,stage,head_low,outlet_flow),length_m=float(distance_[-1]),maximum_sample_depth_m=float(max(0.,max(depth_))),continuous_gt3_m=longest(distance_,depth_,3),continuous_gt1_5_m=longest(distance_,depth_,1.5),definition='largest resolved surface outlet path at the same dates as the transport-distance path; can include lake/backwater and the outlet section is not representative of every upstream reach')
  print(a.node,label,report['cases'][label],flush=True)
 report['accepted_substep_minimum']=dict(available=False)
 if 'minimum_volume' in ds and len(ds['minimum_volume'])==len(cm):
  minimum_volume=ds['minimum_volume'];minimum_stage=ds['minimum_stage'];minimum_geometry=mesh.geometry(minimum_stage.tolist());measure=wet_measure(minimum_geometry,tri[:,3],minimum_volume)
  distance,depth,points,beds=bed_profile(s,path,links,mouth_face,minimum_stage);np.savez_compressed(wd/'profile-minimum-envelope.npz',distance=distance,depth=depth,position=points,bed=beds)
  normal_mask=np.zeros(len(cm),dtype=bool);normal_mask[normal_region]=True
  report['accepted_substep_minimum']=dict(available=True,sampled_states=water['minimum_sampled_states'],definition='pointwise lower envelope at accepted substep boundaries, including evaluation start; not one simultaneous snapshot or a continuous-time/biological guarantee',whole_domain=dict(**measure,inventory_lower_bound_m3=float(sum(minimum_volume))),old_lake_region=dict(**wet_measure(minimum_geometry[region[tri[:,3]]]),inventory_lower_bound_m3=float(sum(minimum_volume[region]))),normal_waterbody_region=dict(**wet_measure(minimum_geometry[normal_mask[tri[:,3]]]),inventory_lower_bound_m3=float(sum(minimum_volume[normal_region]))),main=dict(continuous_gt3_m=longest(distance,depth,3),continuous_gt1_5_m=longest(distance,depth,1.5),maximum_point_depth_lower_bound_m=float(max(0.,max(depth))),includes_lake_and_backwater=True))
  report['accepted_substep_minimum']['normal_near_level_core']=dict(**wet_measure(minimum_geometry[core_mask[tri[:,3]]]),inventory_lower_bound_m3=float(sum(minimum_volume[normal_core])))
  if outlet_main:
   distance_,depth_,points_,beds_=bed_profile(s,outlet_main['cells'],outlet_main['links'],outlet_main['end_face'],minimum_stage)
   np.savez_compressed(wd/'profile-surface-outlet-minimum-envelope.npz',distance=distance_,depth=depth_,position=points_,bed=beds_)
   deepest=int(np.argmax(depth_));report['accepted_substep_minimum']['surface_outlet_main']=dict(continuous_gt3_m=longest(distance_,depth_,3),continuous_gt1_5_m=longest(distance_,depth_,1.5),maximum_point_depth_lower_bound_m=float(max(0.,max(depth_))),deepest_lower_bound_point=points_[deepest].tolist(),includes_lake_and_backwater=True)
  core_floor=wet_measure(minimum_geometry[core_mask[tri[:,3]]&floor_tri]);report['accepted_substep_minimum']['normal_near_level_core'].update(fixed_floor_wet_area_m2=core_floor['area_m2'],fixed_floor_water_column_volume_m3=core_floor['volume_m3'])
 # The pointwise envelope is a lower bound, not a simultaneous lake stock.
 # Actual noon snapshots give an observed upper bound on the sampled minimum.
 normal_mask=np.zeros(len(cm),dtype=bool);normal_mask[normal_region]=True
 regions=dict(old_lake_region=region,normal_waterbody_region=normal_mask,normal_near_level_core=core_mask)
 days=np.arange(first,water['days']);series={key:np.zeros(len(days)) for key in regions}
 for index,day in enumerate(days):
  frame=read_frame(wd,'normal',int(day),water)
  for key,mask in regions.items():series[key][index]=float(np.sum(frame['volume'][mask[frame['cells']]]))
 np.savez_compressed(wd/'region-noon-inventory.npz',days=days,run_id=water['run_id'],attempt=water['attempt'],**series)
 report['sampled_noon_inventory_minima']={}
 for key,values in series.items():
  index=int(np.argmin(values));item=dict(minimum_observed_stock_m3=float(values[index]),day=int(days[index]),hour=12,sampled_days=len(days),definition='minimum actual simultaneous stock over the saved noon snapshots in a fixed geographic footprint')
  minimum=report['accepted_substep_minimum']
  if minimum['available']:
   lower=minimum[key]['inventory_lower_bound_m3'];item.update(accepted_boundary_minimum_lower_bound_m3=lower,accepted_boundary_minimum_upper_bound_m3=float(values[index]),bound_definition='bounds the simultaneous minimum at all accepted substep boundaries, not continuous time; lower is the pointwise envelope sum, upper is an actual observed noon stock')
  report['sampled_noon_inventory_minima'][key]=item
 write(wd/'audit.json',report)
if __name__=='__main__':main()
