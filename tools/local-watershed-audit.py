"""独立量测已接受的局部网格、实际库存和实际通量主干；不重算地貌或水文。"""
from pathlib import Path
import argparse,json,sys
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from local_watershed_kernel import core as _core
from local_watershed_metrics import gauge_and_stem,sample_dates,bed_profile,read_frame,instant_gauge_curve,frame_gauge_flow,upstream_links,measured_connection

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

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,default=ROOT/'build/local-watershed-20261105');p.add_argument('--node',type=int,required=True);p.add_argument('--refinement',type=int,default=2);p.add_argument('--step',type=float,default=21600);p.add_argument('--run-tag',default='');p.add_argument('--initial-depth',type=float,default=0)
 a=p.parse_args();d=a.input/str(a.node);md=d/f'refine-{a.refinement}';wd=md/(f'water-step-{a.step:g}-init-{a.initial_depth:g}'+('-'+a.run_tag if a.run_tag else ''))
 hm=md/'hydraulic';s=dict(np.load(hm/'mesh.npz'));s.update(json.loads((hm/'mesh.json').read_text(encoding='utf-8')));mesh=_core.local_mesh_restore(s)
 solid=json.loads((md/'solid-ledger.json').read_text(encoding='utf-8'));water=json.loads((wd/'water-ledger.json').read_text(encoding='utf-8'));run=json.loads((wd/'run-info.json').read_text(encoding='utf-8'))
 if run['days']!=water['days'] or run['run_id']!=water['run_id'] or run['attempt']!=water['attempt']:raise ValueError('batch is still running or ledger belongs to a different run')
 n=s['nodes'];tri=s['triangles'];cm=s['cell_metrics'];faces=s['faces'];face_lo=np.minimum(n[faces[:,2],2]+n[faces[:,2],3],n[faces[:,3],2]+n[faces[:,3],3])
 ground=n[:,2]+n[:,3];center=np.full(len(cm),-1,dtype=int);center[tri[:,3]]=tri[:,0]
 floor_tri=np.all(n[tri[:,:3],2]<=n[tri[:,:3],5],axis=1)
 measured_rock=float(np.dot(s['triangle_area'],np.mean(n[tri[:,:3],2],axis=1)))
 measured_soil=float(np.dot(s['triangle_area'],np.mean(n[tri[:,:3],3],axis=1))*(1-s['porosity']))
 ds=np.load(wd/'daily-summary.npz');first=water['evaluation_start_day'];start_day=water.get('start_day',0)
 gauge,curve=gauge_and_stem(ds,faces);curve=instant_gauge_curve(mesh,s,wd,water,gauge,ds,curve);dates=sample_dates(water,curve);path=gauge['cells'];links=gauge['links'];mouth_face=gauge['end_face'];path_set=set(path)
 surface_links=upstream_links(ds,faces,path,False);all_links=upstream_links(ds,faces,path,True)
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
 report=dict(node=a.node,refinement=a.refinement,solid=solid,water=water,evaluation_budget=eval_budget,geometry=dict(rock_m3=measured_rock,solid_soil_m3=measured_soil,rock_ledger_difference_m3=measured_rock-solid['rock1'],soil_ledger_difference_m3=measured_soil-solid['soil1'],minimum_loose_m=float(min(n[:,3])),minimum_rock_above_floor_m=float(min(n[:,2]-n[:,5]))),main=gauge,control_region=dict(source_lake_id=old_lake['source_id'],original_source_quads=control_quads,definition='source grid quads intersected by the preceding basin triangles; geographic control region, not a new lake quota'),cases={})
 dry_level=np.load(wd/'dry-levels.npy')
 normal_region=None;normal_anchor=None
 for label in ['normal']+[key for key in dates if key!='normal']:
  day=dates[label]
  fr=read_frame(wd,label,day,water);stage=dry_level.copy();stage[fr['cells']]=fr['stage'];volume=np.zeros(len(cm));volume[fr['cells']]=fr['volume']
  geom=mesh.geometry(stage.tolist());all_wet=wet_measure(geom,tri[:,3],volume);all_wet['inventory_m3']=float(sum(fr['volume']));all_wet['volume_error_m3']=all_wet['volume_m3']-all_wet['inventory_m3']
  floor_wet=wet_measure(geom[floor_tri]);all_wet.update(fixed_floor_wet_area_m2=floor_wet['area_m2'],fixed_floor_water_column_volume_m3=floor_wet['volume_m3'])
  distance,depth,points,beds=bed_profile(s,path,links,mouth_face,stage)
  np.savez_compressed(wd/f'profile-{label}.npz',distance=distance,depth=depth,position=points,bed=beds)
  stem=dict(length_m=float(distance[-1]),maximum_sample_depth_m=float(max(depth)),continuous_gt3_m=longest(distance,depth,3),continuous_gt1_5_m=longest(distance,depth,1.5),definition='least-saddle terrain path through the mean-flow stem; boundary depth uses the lower of adjoining stages, so continuous-depth lengths are conservative mesh-path measurements')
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
   for fi,(q_,ca,cb) in enumerate(zip(ds['mean_transfer_m3s'],ds['face_from'],ds['face_to'])):
    ca=int(ca);cb=int(cb);q_=float(q_)
    if q_<0:ca,cb,q_=cb,ca,-q_
    if ca>=0 and mask[ca] and (cb<0 or not mask[cb]):
     outgoing+=q_
     if set(map(int,faces[fi,:2]))!={ca,cb}:underground+=q_
   lake.update(evaluation_mean_outgoing_m3s=float(outgoing),evaluation_mean_underground_outgoing_m3s=float(underground))
   lake.update(surface_path_to_main=measured_connection(component,surface_links,ds),path_to_main_including_underground=measured_connection(component,all_links,ds))
  instant=None
  if label=='opening':
   instant=float(fr['flow'][gauge['face']]*gauge['orientation'])
   if gauge['mode']!='underground_exit' and abs(instant-frame_gauge_flow(mesh,s,fr,water,gauge,dry_level))>1e-8*max(1.,abs(instant)):raise ValueError('opening face-flow serialization mismatch')
  report['cases'][label]=dict(day=int(day),hour=float(fr['seconds']/3600),whole_domain_outlet_m3_day=float(ds['exit_m3'][day-start_day]),main_gauge_m3s=instant if label=='opening' else float(curve[day-start_day]),main=stem,water_geometry=all_wet,fixed_lake_component=lake,surface_components_count=len(groups),largest_surface_components=components,fixed_normal_waterbody_region=tracked)
  print(a.node,label,report['cases'][label],flush=True)
 write(wd/'audit.json',report)
if __name__=='__main__':main()
