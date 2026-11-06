"""从本轮实际水路和源地形汇流识别加密域；仅导出网格提示，不导入末态高程。"""
from pathlib import Path
import argparse,hashlib,json,sys,time
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from local_watershed_kernel import core
from local_watershed_metrics import gauge_and_stem,surface_outlet_stem,upstream_links,directed_transfers
from skyisle_gen.island.engine import flat_config

def read(path):return json.loads(path.read_text(encoding='utf-8'))
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
def load_mesh(folder):
 with np.load(folder/'mesh.npz') as archive:state={key:archive[key] for key in archive.files}
 state.update(read(folder/'mesh.json'));return core.local_mesh_restore(state),state

def checkpoint_moment(mesh,state,source,folder,checkpoint):
 """只使用原生演算前保存的零时刻；后续零强迫一步不用于任何验收。"""
 with np.load(checkpoint) as archive:cp={key:archive[key] for key in archive.files}
 assert str(cp['model_id'].item())==core.local_water_model_id()
 assert str(cp['mesh_sha'].item())==sha(folder/'hydraulic/mesh.npz')
 start=int(cp['day'])+1;nd=start+1;volume=np.zeros(len(state['cell_metrics']));volume[cp['cells']]=cp['volume'];high=mesh.dry_levels();low=np.zeros_like(high);high[cp['active']]=cp['active_head_hi'];low[cp['active']]=cp['active_head_lo']
 w=dict(rain_mm=[0.]*nd,temp_c=[0.]*nd,reference_temp_c=[0.]*336,climate_rain_mm=1.,reference_height_m=0.,lapse_c_km=0.,day_seconds=1.,evaluation_start_day=nd,start_day=start,initial_volumes=volume,initial_head_hi=high,initial_head_lo=low,initial_active=cp['active'].tolist(),initial_step_seconds=1.,seep_m_day=[0.]*6,moment_day=start,moment_seconds=0.,study_points=[])
 result=mesh.water(w,core.make_config(flat_config(source['config'])),[],max_step_seconds=1.)
 assert np.array_equal(result['moment_volume'],volume),'inspection changed the recorded zero-time inventory'
 return np.asarray(result['moment_stage']),np.asarray(result['moment_low']),volume,np.asarray(result['moment_flow']),dict(kind='actual_checkpoint_zero_time',checkpoint=str(checkpoint.resolve()),checkpoint_sha256=sha(checkpoint),day=int(cp['day']),producer_kernel_sha256=str(cp['kernel_sha'].item()),following_zero_forcing_step_discarded=True)

def water_focus(mesh,state,stage,volume,flow,qmin,area_min,waterbodies,focus_only=False):
 faces=state['faces'];tri=state['triangles'];n=state['nodes'];cm=state['cell_metrics'];count=len(cm);bed=n[:,2]+n[:,3];lo=np.minimum(bed[faces[:,2]],bed[faces[:,3]])
 parent=np.arange(count)
 def root(k):
  while parent[k]!=k:parent[k]=parent[parent[k]];k=int(parent[k])
  return k
 for fi,(a,b,_,_) in enumerate(faces):
  a,b=int(a),int(b)
  if b>=0 and volume[a]>0 and volume[b]>0 and min(stage[a],stage[b])>lo[fi]+1e-9:
   ra,rb=root(a),root(b)
   if ra!=rb:parent[rb]=ra
 groups={}
 for k in np.flatnonzero(volume>0):groups.setdefault(root(int(k)),[]).append(int(k))
 geom=mesh.geometry(stage.tolist());tagged=geom.copy();tagged[:,0]=tri[:,3];wet=core.watershed_wet_faces(tagged);vertices=wet[:,2:].reshape(-1,3,4)
 if len(vertices):
  a,b,c=vertices[:,0],vertices[:,1],vertices[:,2];areas=np.abs((b[:,0]-a[:,0])*(c[:,1]-a[:,1])-(b[:,1]-a[:,1])*(c[:,0]-a[:,0]))*.5;cell_area=np.bincount(wet[:,0].astype(np.int64),weights=areas,minlength=count)
 else:cell_area=np.zeros(count)
 chosen=set();eligible=[members for members in groups.values() if float(np.sum(cell_area[members]))>=area_min];eligible.sort(key=lambda members:float(np.sum(volume[members])),reverse=True)
 for members in eligible[:waterbodies]:chosen.update(members)
 pilot=dict(mean_transfer_m3s=flow,face_from=faces[:,0],face_to=faces[:,1],exit_m3=np.zeros(1))
 routes=[]
 try:route,_=gauge_and_stem(pilot,faces,state['face_metrics']);routes.append(route)
 except ValueError:pass
 outlet=surface_outlet_stem(pilot,faces)
 if outlet:routes.append(outlet)
 for route in routes:chosen.update(route['cells'])
 if not focus_only:
  targets=set(chosen);links=upstream_links(pilot,faces,targets,False)
  for k,value in links.items():
   if value[0]>=0 and value[4]>=qmin:chosen.add(int(k));chosen.add(int(value[0]))
 samples=[dict(area_m2=float(np.sum(cell_area[members])),volume_m3=float(np.sum(volume[members])),controls=len(members)) for members in eligible[:waterbodies]]
 return np.array(sorted(chosen),dtype=np.int32),dict(eligible_large_connected_water_components=len(eligible),inspected_water_components=min(waterbodies,len(eligible)),waterbody_samples=samples,selected_physical_controls=len(chosen),surface_paths=len(routes))

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,default=ROOT/'build/local-watershed-20261105-v4');p.add_argument('--node',type=int,required=True);p.add_argument('--output',type=Path,required=True);p.add_argument('--run-tag',default='closed-blocks-v4');p.add_argument('--refinements',type=int,nargs='+',default=[2,4],choices=(1,2,3,4,8,16),help='读取哪些已有网格的实际水路与库存，默认2/4；不是输出网格档位');p.add_argument('--inspect-waterbodies',type=int,default=5,help='按实际库存排序需解析的水体样本数，仅控制数值验证范围，不生成或分配水体');p.add_argument('--focus-only',action='store_true',help='只细化选定主干与已量测水体，潜在干洼地及其他上游支流保留原格；须复查新水路覆盖，岩土演化与水量域不裁剪');a=p.parse_args()
 if a.inspect_waterbodies<1:raise ValueError('inspect-waterbodies must be positive')
 if not hasattr(core.LocalWatershed,'routing'):raise RuntimeError('请编译带只读routing输出的当前原生内核')
 d=a.input/str(a.node);source=read(d/'source.json')
 with np.load(d/'initial.npz') as initial:shape=initial['height'].shape;islands=initial['island_id'].copy()
 selected=np.zeros(shape,dtype=np.uint8);measured=np.zeros_like(selected);paths=np.zeros_like(selected);source_records=[];refined=[];res=float(source['island_metadata']['raster']['res_m']);minimum_area=4*res*res
 for refinement in dict.fromkeys(a.refinements):
  folder=d/f'refine-{refinement}';mesh,state=load_mesh(folder/'hydraulic');solid,solid_state=load_mesh(folder);nodes=solid_state['nodes'];route=solid.routing();ground=nodes[:,2]+nodes[:,3];node_area=nodes[:,6]
  rbar=float(np.dot(node_area,nodes[:,7])/np.sum(node_area)/1000);qmin=rbar*source['config']['hydro']['stream_min_km2']*1e6/(336*86400)
  run=folder/f'water-step-10800-init-0-{a.run_tag}';info=read(run/'run-info.json');mesh_hash=sha(folder/'hydraulic/mesh.npz');assert info['mesh_sha']==mesh_hash
  water_file=run/'water-ledger.json'
  if water_file.exists():
   water=read(water_file);assert water['run_id']==info['run_id'];summary=np.load(run/'daily-summary.npz');flow=summary['mean_transfer_m3s'];days=read(run/'audit.json')['cases'] if (run/'audit.json').exists() else {'normal':dict(day=water['evaluation_start_day'])}
   snapshots=[]
   for label,case in days.items():
    path=run/'opening-state.npz' if label=='opening' else run/'daily'/f"{case['day']:04}.npz"
    with np.load(path) as frame:
     assert str(frame['run_id'].item())==info['run_id'];stage=mesh.dry_levels();volume=np.zeros(len(stage));stage[frame['cells']]=frame['stage'];volume[frame['cells']]=frame['volume'];snapshots.append((stage,volume,flow,dict(kind='actual_completed_run_frame',path=str(path.resolve()),sha256=sha(path),run_id=info['run_id'],day=int(case['day']),flow='actual evaluated mean surface transfer')))
  else:
   latest=read(run/'latest-checkpoint.json');checkpoint=Path(latest['path']);checkpoint=checkpoint if checkpoint.is_absolute() else ROOT/checkpoint
   stage,low,volume,flow,record=checkpoint_moment(mesh,state,source,folder,checkpoint);snapshots=[(stage,volume,flow,record)]
  local_focus=set()
  for stage,volume,flow,record in snapshots:
   controls,stats=water_focus(mesh,state,stage,volume,flow,qmin,minimum_area,a.inspect_waterbodies,a.focus_only);quads=np.unique(state['cell_metrics'][controls,3].astype(np.int64));selected.ravel()[quads]=1;measured.ravel()[quads]=1;local_focus.update(map(int,quads));source_records.append(dict(refinement=refinement,mesh_sha256=mesh_hash,source=record,selection=stats,channel_minimum_flow_m3s=qmin))
   pilot=dict(mean_transfer_m3s=flow,face_from=state['faces'][:,0],face_to=state['faces'][:,1],exit_m3=np.zeros(1));routes=[]
   try:route_sample,_=gauge_and_stem(pilot,state['faces'],state['face_metrics']);routes.append(route_sample)
   except ValueError:pass
   route_sample=surface_outlet_stem(pilot,state['faces'])
   if route_sample:routes.append(route_sample)
   for route_sample in routes:paths.ravel()[state['cell_metrics'][route_sample['cells'],3].astype(np.int64)]=1
  # Cover the actual terrain routes feeding the selected water features, and
  # the full potential fill extent of geometrical basins large enough to see.
  receiver=np.asarray(route['receiver']);order=np.asarray(route['order']);filled=np.asarray(route['filled']);water=np.asarray(route['annual_water_m3']);node_quads=nodes[:,11].astype(np.int64);relevant=np.isin(node_quads,list(local_focus));potential=filled-ground>source['config']['surface']['lake_tol_m'];labels=np.full(len(nodes),-1,dtype=np.int64)
  for k in order:
   k=int(k);r=int(receiver[k]);relevant[k]|=r>=0 and relevant[r]
   if potential[k]:labels[k]=labels[r] if r>=0 and potential[r] else k
  touched=np.unique(labels[(labels>=0)&np.isin(node_quads,list(local_focus))]);basins=np.zeros(len(nodes),dtype=bool) if a.focus_only else np.isin(labels,touched)
  channels=np.zeros(len(nodes),dtype=bool) if a.focus_only else relevant&(water/max(1e-12,rbar)>=source['config']['hydro']['stream_min_km2']*1e6);extra=node_quads[channels|basins];selected.ravel()[extra]=1
  refined.append(dict(refinement=refinement,terrain_channel_nodes=int(np.count_nonzero(channels)),large_potential_basin_nodes=int(np.count_nonzero(basins)),inspection_time=time.time()))
 prior=read(ROOT/f'build/watershed-20261104/packages/{a.node}/normal/view.json');origin=source['island_metadata']['raster']['origin_km'];xfirst=origin[0]*1000+res*.5;zfirst=-origin[1]*1000+res*.5
 for moment in prior['moments']:
  points=[[moment['target'][0],moment['target'][2]],*moment['height_probes']]
  for x,z in points:
   r=int(np.floor((z-zfirst)/res));c=int(np.floor((x-xfirst)/res))
   if 0<=r<shape[0]-1 and 0<=c<shape[1]-1:selected[r:r+2,c:c+2]=1
 # Mark every corner of chosen source quads; the native mesh then supplies
 # its existing one-source-cell halo. No height or water field is changed.
 flags=selected.copy();selected[1:,:]|=flags[:-1,:];selected[:,1:]|=flags[:,:-1];selected[1:,1:]|=flags[:-1,:-1];selected[islands!=source['island']]=0
 a.output.mkdir(parents=True,exist_ok=True);np.save(a.output/'refinement.npy',selected)
 np.save(a.output/'measured-feature-quads.npy',np.ascontiguousarray(measured[:-1,:-1]));np.save(a.output/'measured-path-quads.npy',np.ascontiguousarray(paths[:-1,:-1]))
 report=dict(node=a.node,source_island=source['island'],input_refinements=list(dict.fromkeys(a.refinements)),initial_sha256=sha(d/'initial.npz'),weather_sha256=sha(d/'weather.npz'),native_inspection_kernel_sha256=sha(Path(core.__file__)),source_records=source_records,terrain_routes=refined,minimum_visible_area_m2=minimum_area,inspected_waterbody_sample_count=a.inspect_waterbodies,focus_only=a.focus_only,flagged_source_vertices=int(np.count_nonzero(selected)),mask_sha256=sha(a.output/'refinement.npy'),scope='mesh hint from selected actual water systems plus fixed probes; broad mode additionally covers terrain routes and full potential basins; verify coverage of newly generated routes and waterbodies; sample count controls verification scope only; same unchanged pre-window heights/soil/layers and same evolution duration must be used; physics and water domains remain unchanged',native_halo='quad corners plus existing one-source-cell native halo',no_depth_target_used=True)
 (a.output/'refinement-source.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8');print(json.dumps(report,ensure_ascii=False))
if __name__=='__main__':main()
