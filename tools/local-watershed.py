"""局部共享网格的源输入、演化和产物编排；过程算法全部在生成器C++。"""
from pathlib import Path
import argparse,copy,json,sys,time,hashlib,os,re,uuid
import numpy as np
ROOT=Path(__file__).resolve().parents[1];GEN=ROOT/'extern/skyisle-gen';sys.path.insert(0,str(GEN))
from local_watershed_kernel import core as _core
from skyisle_gen.cli import _ctx_from_run
from skyisle_gen.island import generate,island_config,_node_inputs
from skyisle_gen.island.engine import flat_config,build_hydro_cpp,inputs,planet_obj

def write(path,value):path.write_text(json.dumps(value,ensure_ascii=False,indent=2),encoding='utf-8')
def save_mesh(mesh,d):
 state=mesh.state();np.savez_compressed(d/'mesh.npz',**{k:v for k,v in state.items() if isinstance(v,np.ndarray)})
 write(d/'mesh.json',{k:v for k,v in state.items() if not isinstance(v,np.ndarray)})
def load_mesh(d):
 with np.load(d/'mesh.npz') as archive:state={k:archive[k] for k in archive.files}
 state.update(json.loads((d/'mesh.json').read_text(encoding='utf-8')));return _core.local_mesh_restore(state)

def mesh_digest(d):
 digest=hashlib.sha256()
 for name in ('mesh.npz','mesh.json'):
  with (d/name).open('rb') as stream:
   while block:=stream.read(1024*1024):digest.update(block)
 return digest.hexdigest()

def hydraulic(a):
 md=a.output/str(a.node)/f'refine-{a.refinement}';solid=load_mesh(md);mesh=solid.hydraulic_mesh();out=md/'hydraulic';out.mkdir(exist_ok=True)
 before=solid.state();before_nodes=before['nodes'];before_triangles=before['triangles'][:,:3];old_cells=len(before['cell_metrics'])
 del before,solid  # The hydraulic mesh owns its vectors; retain only comparison arrays.
 after=mesh.state();new_cells=len(after['cell_metrics']);split_cells=after['hydraulic_split_cells']
 assert np.array_equal(before_nodes,after['nodes']) and np.array_equal(before_triangles,after['triangles'][:,:3])
 del before_nodes,before_triangles,after
 save_mesh(mesh,out);write(out/'source.json',dict(model_id=_core.local_water_model_id(),geometry_model_id=_core.local_hydraulic_geometry_model_id() if hasattr(_core,'local_hydraulic_geometry_model_id') else None,source_mesh_sha=mesh_digest(md),kernel_sha=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest(),terrain_vertices_unchanged=True,split_cells=split_cells,old_cells=old_cells,new_cells=new_cells))
 print(a.node,a.refinement,'connectivity-safe hydraulic cells',new_cells,'split original cells',split_cells,flush=True)

def water_mesh_dir(md):
 out=md/'hydraulic';metadata=json.loads((out/'source.json').read_text(encoding='utf-8'))
 source_sha=mesh_digest(md)
 if metadata['source_mesh_sha']!=source_sha:raise ValueError('hydraulic mesh source changed; rerun hydraulic action')
 if hasattr(_core,'local_hydraulic_geometry_model_id'):
  native_geometry=_core.local_hydraulic_geometry_model_id()
  if metadata.get('geometry_model_id'):compatible=metadata['geometry_model_id']==native_geometry
  else:
   # Legacy metadata coupled topology to the water model. Verify every array
   # against a native rebuild instead of relabelling its producer or trusting
   # a different model's version string. Keep the original files untouched.
   expected=dict(geometry_model_id=native_geometry,source_mesh_sha=source_sha,hydraulic_mesh_sha=mesh_digest(out))
   certificate=out/'geometry-contract.json';proof=json.loads(certificate.read_text(encoding='utf-8')) if certificate.exists() else {}
   if not all(proof.get(key)==value for key,value in expected.items()):
    rebuilt=load_mesh(md).hydraulic_mesh().state()
    with np.load(out/'mesh.npz') as archive:stored={key:archive[key] for key in archive.files}
    stored.update(json.loads((out/'mesh.json').read_text(encoding='utf-8')))
    same=rebuilt.keys()==stored.keys() and all(np.array_equal(value,stored[key]) if isinstance(value,np.ndarray) else value==stored[key] for key,value in rebuilt.items())
    if not same:raise ValueError('legacy hydraulic geometry differs from the current native contract; regenerate in a separate output')
    write(certificate,dict(**expected,verified_by_kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest(),verification='all serialized arrays and scalar fields equal a native hydraulic rebuild; original files and producer retained'))
    print('verified existing hydraulic geometry',md,flush=True)
   compatible=True
 else:compatible=metadata['model_id']==_core.local_water_model_id()
 if not compatible:raise ValueError('hydraulic geometry contract changed; rerun hydraulic action')
 return out

def prepare(a):
 ctx=_ctx_from_run(str(GEN/'out/seed42'));sets=['island.surface.enabled=true','island.watershed.enabled=true','island.hydro.capture_topographic_v1=false','island.hydro.reach_geometry_v1=false','engine.threads=4']
 config=island_config(ctx,sets=sets);g=generate(ctx,a.node,sets=sets,steps=1,write=False)
 source=dict(config=config,sets=sets,strat_raw=g['strat_raw'],island=1 if a.node==6068 else 0,island_metadata=g['json'],kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest())
 initial={k:v for k,v in g.items() if isinstance(v,np.ndarray)}
 # Obtain the original climate fields before the surface window, using the
 # same native climate/Budyko implementation. Its legacy channel output is
 # discarded; it never enters the local mesh elevation or inventory.
 climate=copy.copy(g);climate['json']=copy.deepcopy(g['json']);c=copy.deepcopy(config);c['surface']['enabled']=False;c['watershed']['enabled']=False
 build_hydro_cpp(ctx,a.node,c,climate)
 for key in ('runoff_mm','rain_mm','pet_mm','bfi'):initial[key]=climate[key]
 d=a.output/str(a.node);d.mkdir(parents=True,exist_ok=True);np.savez_compressed(d/'initial.npz',**initial);write(d/'source.json',source)
 survey=(climate['river']!=0)|(climate['stream']!=0)|(climate['lake']!=0)
 np.savez_compressed(d/'domain-survey.npz',refine=survey.astype(np.uint8),initial_sha256=hashlib.sha256((d/'initial.npz').read_bytes()).hexdigest())
 if getattr(a,'survey_resolutions',None):
  from local_watershed_rock import prepare_surveys
  prepare_surveys(ctx,d,a.survey_resolutions)
 weather={};planet=planet_obj(ctx);cfg=_core.make_config(flat_config(config))
 for year in range(6):
  w=_core.weather_year(inputs(ctx,a.node,g['inp']),planet,cfg,g['json']['islands'][0]['rim_m'],year)
  for key,value in w['weather'].items():
   if isinstance(value,(list,np.ndarray)) and np.asarray(value).dtype.kind!='O':weather[f'{key}_{year}']=np.asarray(value)
  if year==0:weather['reference_temp_c']=np.asarray(w['daily']['temp_c'])
 np.savez_compressed(d/'weather.npz',**weather)
 inp=g['inp'];write(d/'weather-source.json',dict(climate_rain_mm=inp['precip']*inp['precip_mm_ref'],reference_height_m=inp['height_m'],lapse_c_km=inp['lapse_c_per_km'],res_m=g['json']['raster']['res_m'],day_seconds=86400.,years=6))
 print('prepared',a.node,sorted(initial),flush=True)

def previous_domain_hint(node,island,ids):
 archive=ROOT/'build/watershed-20261104/budget'/str(node)
 if not all((archive/k).is_file() for k in ('fields.npz','watershed-shapes.npz','source.json')):return None
 with np.load(archive/'fields.npz') as old:
  if not np.array_equal(old['island_id'],ids):return None
 refine=np.zeros(ids.shape,dtype=np.uint8)
 with np.load(archive/'watershed-shapes.npz') as shapes:refine.ravel()[shapes['cells']]=1
 for basin in json.loads((archive/'source.json').read_text('utf8'))['basins']:
  if basin['island']==island:refine.ravel()[basin['cells']]=1
 return refine

def evolve(a):
 if a.loose_repose and not hasattr(_core,'local_loose_repose_model_id'):raise RuntimeError('请重编支持显式松散砂砾守恒搬运的原生内核；旧内核不能静默忽略该试验')
 if not hasattr(_core,'local_solid_model_id'):raise RuntimeError('请重编包含岩溶送沙点上限及有限岩石供沙的原生内核；旧演化核只能保留作诊断，不能静默生成本批样板')
 model_id=_core.local_solid_model_id()
 d=a.output/str(a.node);s=json.loads((d/'source.json').read_text(encoding='utf-8'))
 with np.load(d/'initial.npz') as initial:fields=dict(initial)
 with (d/'initial.npz').open('rb') as initial:initial_sha=hashlib.file_digest(initial,'sha256').hexdigest()
 requested_submerged=getattr(a,'submerged_bedload',None)
 use_submerged=requested_submerged if requested_submerged is not None else bool(s['config'].get('local',{}).get('submerged_bedload',False))
 if use_submerged and not hasattr(_core,'local_submerged_bedload_model_id'):
  raise RuntimeError('请重编支持过水洼地来沙计算的生成器内核')
 submerged_model=_core.local_submerged_bedload_model_id() if use_submerged else None
 saved_hint=None
 if not a.refinement_mask and not a.refinement_levels and (d/'domain-survey.npz').is_file():
  with np.load(d/'domain-survey.npz') as survey:
   if str(survey['initial_sha256'])==initial_sha:
    candidate=survey['refine']
    if candidate.shape==fields['height'].shape and candidate.dtype==np.uint8:saved_hint=candidate
 if a.refinement_levels:
  if a.refinement_mask:raise ValueError('choose --refinement-mask or --refinement-levels, not both')
  if not hasattr(_core,'local_mesh_levels_model_id'):raise RuntimeError('请重编支持共享边分档网格的内核；旧内核不能静默忽略数值档位')
  levels=np.load(a.refinement_levels,allow_pickle=False);shape=fields['height'].shape
  if levels.shape!=(shape[0]-1,shape[1]-1) or levels.dtype!=np.uint8 or not np.all(np.isin(levels,(1,2,4,8,16,32,64))) or np.max(levels)>a.refinement:raise ValueError('levels must be a uint8 source-quad raster of power-of-two subdivisions up to --refinement')
  pilot=dict(levels=levels);refinement_source=dict(kind='quad_levels',path=str(a.refinement_levels.resolve()),sha256=hashlib.sha256(a.refinement_levels.read_bytes()).hexdigest(),scope='explicit numerical quad subdivisions; same original PL heights and stocks, no automatic native-cell halo')
 elif a.refinement_mask:
  refine=np.load(a.refinement_mask,allow_pickle=False)
  if refine.shape!=fields['height'].shape or refine.dtype!=np.uint8 or not np.all((refine==0)|(refine==1)):raise ValueError('refinement mask must be a same-source uint8 0/1 raster')
  refinement_source=dict(path=str(a.refinement_mask.resolve()),sha256=hashlib.sha256(a.refinement_mask.read_bytes()).hexdigest(),scope='mesh selection only; heights and inventories restart from the unchanged pre-window source')
  pilot=dict(refine=refine)
 elif saved_hint is not None:
  pilot=dict(refine=saved_hint)
  refinement_source=dict(scope='river, stream and lake samples from this initial terrain; numerical support only')
 elif (refine:=previous_domain_hint(a.node,s['island'],fields['island_id'])) is not None:
  refinement_source=dict(scope='legacy pilot river/basin footprints; inspect actual feature coverage before treating this as a spatial control')
  pilot=dict(refine=refine)
 else:
  # Older source bundles predate saved survey hints. Rebuild the same initial
  # hydrologic survey a current prepare would have stored for this island.
  ctx=_ctx_from_run(str(GEN/'out/seed42'));meta=s['island_metadata'];c=copy.deepcopy(s['config'])
  c['surface']['enabled']=False;c['watershed']['enabled']=False
  hints=dict(fields,inp=_node_inputs(ctx,a.node),json=copy.deepcopy(meta),res_km=meta['raster']['res_m']*.001,strat_raw=s['strat_raw'])
  build_hydro_cpp(ctx,a.node,c,hints)
  pilot=dict(refine=((hints['river']!=0)|(hints['stream']!=0)|(hints['lake']!=0)).astype(np.uint8))
  del hints
  refinement_source=dict(scope='initial numerical river/lake survey reconstructed from archived terrain')
 meta=s['island_metadata'];origin=dict(res_m=meta['raster']['res_m'],x0_km=meta['raster']['origin_km'][0],y0_km=meta['raster']['origin_km'][1])
 start=time.monotonic();mesh=_core.local_mesh_create(fields,pilot,s['strat_raw'][s['island']],s['island'],a.refinement,origin)
 flat=flat_config(s['config']);flat['num']['local.loose_repose']=float(a.loose_repose)
 flat['num']['local.submerged_bedload']=float(use_submerged)
 config=_core.make_config(flat);seed=int(meta['meta'].get('seed',42))
 surveys=getattr(a,'rock_surveys',None)
 if surveys is None and (d/'rock-surveys.json').is_file():
  registered=json.loads((d/'rock-surveys.json').read_text('utf8'))
  if registered.get('source_initial_sha256')==initial_sha:surveys=[d/path for path in registered['directories']]
 registration=getattr(a,'rock_registration',None)
 if not registration and not surveys and not getattr(a,'rock_pilot',None) and (d/'registered-rock.json').is_file():
  previous=json.loads((d/'registered-rock.json').read_text('utf8'))
  if previous.get('inputs',{}).get('initial')==initial_sha:registration=d/previous['directory']
 if registration:
  from local_watershed_rock import apply_registration
  refinement_source['early_rock']=apply_registration(_core,mesh,registration,a.node,s['island'],initial_sha)
 elif surveys:
  from local_watershed_rock import registered_rock
  def reference_mesh(spacing):
   if spacing==a.refinement:return _core.local_mesh_restore(mesh.state())
   support={'levels':np.minimum(pilot['levels'],spacing)} if 'levels' in pilot else pilot
   return _core.local_mesh_create(fields,support,s['strat_raw'][s['island']],s['island'],spacing,origin)
  refinement_source['early_rock']=registered_rock(_core,mesh,reference_mesh,d,s,initial_sha,surveys,a.refinement,getattr(a,'rock_pilot',None),config,seed)
 elif getattr(a,'rock_pilot',None):raise ValueError('参考床面需要配合同一初态的两份岩层调查')
 md=mesh.state();print('mesh',a.node,a.refinement,'nodes',len(md['nodes']),'triangles',len(md['triangles']),'cells',len(md['cell_metrics']),flush=True)
 del md  # The detached inspection arrays are not the native mesh's live stock.
 out=d/f'refine-{a.refinement}';out.mkdir(parents=True,exist_ok=True)
 if a.refinement_levels:(out/'refinement-levels.npy').write_bytes(a.refinement_levels.read_bytes())
 write(out/'refinement-source.json',refinement_source)
 kernel_sha=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest()
 write(out/'evolve-info.json',dict(pid=os.getpid(),node=a.node,refinement=a.refinement,model_id=model_id,kernel_sha256=kernel_sha,initial_sha256=hashlib.sha256((d/'initial.npz').read_bytes()).hexdigest(),source_sha256=hashlib.sha256((d/'source.json').read_bytes()).hexdigest(),refinement_source=refinement_source,window_yr=s['config']['surface']['window_yr'],loose_repose=a.loose_repose,submerged_bedload_model=submerged_model,command=sys.argv))
 def progress(step,years):
  seconds=time.monotonic()-start;write(out/'solid-progress.json',dict(pid=os.getpid(),step=step,years=years,seconds=seconds));print(a.node,a.refinement,'accepted step',step,'years',years,'seconds',seconds,flush=True)
 ledger=mesh.evolve(config,seed,progress);save_mesh(mesh,out)
 write(out/'solid-ledger.json',dict(**ledger,model_id=model_id,seconds=time.monotonic()-start,kernel_sha256=kernel_sha,loose_repose=a.loose_repose,loose_repose_model_id=_core.local_loose_repose_model_id() if a.loose_repose else None,loose_friction_deg=s['config']['surface']['slide_friction_deg'] if a.loose_repose else None,submerged_bedload_model=submerged_model))
 print('evolved',a.node,a.refinement,json.dumps(ledger),flush=True)

def appearance(a):
 d=a.output/str(a.node);s=json.loads((d/'source.json').read_text(encoding='utf-8'));g=dict(np.load(d/'initial.npz'));ctx=_ctx_from_run(str(GEN/'out/seed42'))
 g.update(inp=_node_inputs(ctx,a.node),json=copy.deepcopy(s['island_metadata']),res_km=s['island_metadata']['raster']['res_m']*.001,strat_raw=s['strat_raw'])
 c=copy.deepcopy(s['config']);c['surface']['enabled']=False;c['watershed']['enabled']=False
 build_hydro_cpp(ctx,a.node,c,g)
 np.savez_compressed(d/'appearance.npz',landcover=g['landcover'],lith=g['lith'])
 print('appearance is the native pre-window coarse classification; not an ecology update',flush=True)

def hydro(a):
 audit_path=getattr(a,'water_audit_region',None)
 if audit_path and not hasattr(_core,'local_water_region_audit_model_id'):raise RuntimeError('旧内核不能记录接受子步的指定水域收支，不能静默忽略区域审计')
 if a.water_threads>1 and not hasattr(_core,'local_water_parallel_model_id'):raise RuntimeError('请重编支持保持求和顺序的并行水文量测内核；旧内核不能静默忽略线程数')
 fixed_sources=hasattr(_core,'local_fixed_runoff_model_id')
 if a.water_active_set is not None and not fixed_sources:raise RuntimeError('水面控制体集合核对需要固定集水交接的新内核；旧内核不能静默忽略此选项')
 if a.water_linear_solver is not None and not hasattr(_core,'local_scc_linear_model_id'):raise RuntimeError('旧内核不支持线性求解选择，不能静默忽略此选项')
 surface_controls=('wet_front' if a.water_active_set=='front' else 'all_included') if fixed_sources else 'legacy_activation_dependent_inlets'
 d=a.output/str(a.node);md=d/f'refine-{a.refinement}';hm=water_mesh_dir(md);mesh=load_mesh(hm);s=json.loads((d/'source.json').read_text(encoding='utf-8'));wx=np.load(d/'weather.npz');w=json.loads((d/'weather-source.json').read_text(encoding='utf-8'))
 days=a.days or 6*336
 if fixed_sources:w['resolve_surface']=surface_controls=='all_included'
 w.update(rain_mm=np.concatenate([wx[f'precip_mm_{y}'] for y in range(6)])[:days].tolist(),temp_c=np.concatenate([wx[f'temp_c_{y}'] for y in range(6)])[:days].tolist(),reference_temp_c=wx['reference_temp_c'].tolist(),evaluation_start_day=min(a.warmup*336,days-1))
 opening_day=int(re.search(r'CALENDAR_START\s*=\s*(\d+)',(ROOT/'src/world/story_start.h').read_text(encoding='utf-8')).group(1));opening_hour=float(re.search(r'start_hour\s*=\s*([0-9.]+)',(ROOT/'src/environment/world_clock.h').read_text(encoding='utf-8')).group(1))
 if a.warmup*336+opening_day<days:w.update(moment_day=a.warmup*336+opening_day,moment_seconds=opening_hour/24*w['day_seconds'])
 K=np.array([0.,np.sqrt(1e-9*6e-6),np.sqrt(1.66e-10*1.06e-8),.03/86400,.03/86400,0.]);w['seep_m_day']=(K*86400).tolist()
 if not hasattr(_core,'local_water_model_id'):raise RuntimeError('请重编支持完整流域边界与泉库存的当前原生内核')
 model_id=_core.local_water_model_id();w['study_points']=[];w['extra_basins']=[]
 if not a.whole_island:
  controls=json.loads((ROOT/f'build/watershed-20261104/packages/{a.node}/normal/view.json').read_text(encoding='utf-8'))
  w['study_points']=[coordinate for moment in controls['moments'] for coordinate in (moment['target'][0],moment['target'][2])]
 mesh_sha=hashlib.sha256((hm/'mesh.npz').read_bytes()).hexdigest();weather_sha=hashlib.sha256((d/'weather.npz').read_bytes()).hexdigest()
 parameters_sha=hashlib.sha256((hm/'mesh.json').read_bytes()+(d/'source.json').read_bytes()+(d/'weather-source.json').read_bytes()+K.tobytes()+model_id.encode()+np.array(w['study_points'],dtype='<f8').tobytes()).hexdigest()
 audit_source=None
 if audit_path:
  region=json.loads(audit_path.read_text(encoding='utf-8'));cells=region.get('cells')
  if region.get('mesh_sha')!=mesh_sha:raise ValueError('audit region belongs to different physical hydraulic geometry')
  if not isinstance(cells,list) or not cells or any(type(k) is not int or k<0 for k in cells) or len(set(cells))!=len(cells):raise ValueError('audit region must contain unique nonnegative integer physical cells')
  w['audit_cells']=cells;audit_source=dict(path=str(audit_path.resolve()),sha256=hashlib.sha256(audit_path.read_bytes()).hexdigest(),physical_cells=len(cells),name=region.get('name'),model_id=_core.local_water_region_audit_model_id())
 if a.domain_hints:
  hints=json.loads(a.domain_hints.read_text(encoding='utf-8'))
  if any(hints.get(k)!=v for k,v in dict(model_id=model_id,mesh_sha=mesh_sha,weather_sha=weather_sha,parameters_sha=parameters_sha).items()):raise ValueError('domain hints belong to different source inputs or water model')
  w['extra_basins']=hints['extra_basins']
 checkpoint_source=None
 if a.resume_checkpoint:
  with np.load(a.resume_checkpoint) as archive:cp={k:archive[k] for k in archive.files}
  start_day=int(cp['day'])+1
  if 'model_id' not in cp or str(cp['model_id'].item())!=model_id:raise ValueError('checkpoint belongs to a different water model')
  if str(cp['mesh_sha'].item())!=mesh_sha or str(cp['weather_sha'].item())!=weather_sha or str(cp['parameters_sha'].item())!=parameters_sha:raise ValueError('checkpoint source geometry/weather/parameters changed')
  if start_day>w['evaluation_start_day']:raise ValueError('resume must precede the evaluated period; keep its complete transfer history')
  checkpoint_source=dict(path=str(a.resume_checkpoint.resolve()),sha256=hashlib.sha256(a.resume_checkpoint.read_bytes()).hexdigest(),day=int(cp['day']),producer_kernel_sha256=str(cp['kernel_sha'].item()) if 'kernel_sha' in cp else None,initial_inventory_m3=float(np.sum(cp['volume'])))
  initial=np.zeros(len(mesh.dry_levels()));initial[cp['cells']]=cp['volume']
  w.update(start_day=start_day,initial_volumes=initial,initial_active=cp['active'].tolist(),initial_step_seconds=float(cp['next_step']),extra_basins=cp['extra_basins'].tolist())
  if 'active_head_hi' in cp:
   high=mesh.dry_levels();low=np.zeros_like(high);high[cp['active']]=cp['active_head_hi'];low[cp['active']]=cp['active_head_lo'];w.update(initial_head_hi=high,initial_head_lo=low)
 out=md/(f'water-step-{a.step:g}-init-{a.initial_depth:g}'+('-'+a.run_tag if a.run_tag else ''));out.mkdir(parents=True,exist_ok=True);frame_dir=out/'daily';frame_dir.mkdir(exist_ok=True)
 run_id=uuid.uuid4().hex;attempt=0
 np.save(out/'dry-levels.npy',mesh.dry_levels())
 start=time.monotonic()
 def progress(day,storage,elapsed=86400.):
  seconds=time.monotonic()-start;complete=elapsed>=w['day_seconds']-1e-6;write(out/'progress.json',dict(run_id=run_id,attempt=attempt,day=day,elapsed_in_day_s=elapsed,completed_day=complete,storage_m3=storage,seconds=seconds))
  if complete and (day%20==0 or day+1==days):print(a.node,a.refinement,'water day',day,'storage',storage,'seconds',seconds,flush=True)
 def frame(day,level,volume,active=None,next_step=None,head_lo=None,seconds=86400.):
  index=np.flatnonzero(volume>0).astype(np.int32)
  if day>=w['evaluation_start_day'] and abs(seconds-w['day_seconds']*.5)<1e-6:np.savez_compressed(frame_dir/f'{day:04}.npz',cells=index,stage=level[index],head_lo=head_lo[index] if head_lo is not None else np.zeros(len(index)),volume=volume[index],seconds=seconds,run_id=run_id,attempt=attempt)
  if abs(seconds-w['day_seconds'])<1e-6 and active is not None and (day%20==0 or day+1==days):
   cp_dir=out/'checkpoints'/run_id/f'attempt-{attempt}';cp_dir.mkdir(parents=True,exist_ok=True);cp_path=cp_dir/f'{day:04}.npz'
   heads=dict(active_head_hi=level[active],active_head_lo=head_lo[active]) if head_lo is not None else {}
   physical_heads=dict(stage=level[index],head_lo=head_lo[index] if head_lo is not None else np.zeros(len(index)),checkpoint_heads='physical-positive-and-active-controls-v1')
   np.savez_compressed(cp_path,day=day,cells=index,volume=volume[index],active=active,next_step=next_step,mesh_sha=mesh_sha,weather_sha=weather_sha,parameters_sha=parameters_sha,model_id=model_id,extra_basins=np.array(w['extra_basins'],dtype=np.int32),kernel_sha=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest(),**heads,**physical_heads)
   write(out/'latest-checkpoint.json',dict(day=day,path=str(cp_path),run_id=run_id,attempt=attempt))
 flat=flat_config(s['config']);flat['num']['local.water_trace']=float(a.trace);flat['num']['local.water_threads']=float(a.water_threads)
 if a.water_linear_solver is not None:flat['num']['local.water_scc_linear']=float(a.water_linear_solver=='blocks')
 default_linear=_core.local_water_default_linear_solver() if hasattr(_core,'local_water_default_linear_solver') else 'global'
 linear_solver='jacobian-scc-blocks-with-global-fallback' if hasattr(_core,'local_scc_linear_model_id') and flat['num'].get('local.water_scc_linear',float(default_linear=='blocks')) else 'global-sparse-newton'
 while True:
  write(out/'run-info.json',dict(run_id=run_id,attempt=attempt,pid=os.getpid(),node=a.node,days=days,refinement=a.refinement,step=a.step,water_threads=a.water_threads,surface_controls=surface_controls,linear_solver=linear_solver,start_day=w.get('start_day',0),initial_checkpoint=checkpoint_source if w.get('start_day',0)>0 else None,audit_region=audit_source,study_points=w['study_points'],extra_basins=w['extra_basins'],model_id=model_id,mesh_sha=mesh_sha,weather_sha=weather_sha,parameters_sha=parameters_sha,command=sys.argv))
  try:
   r=mesh.water(w,_core.make_config(flat),[],initial_depth=a.initial_depth,max_step_seconds=a.step,progress=progress,day_frame=frame);break
  except RuntimeError as error:
   match=re.search(r'expand_basins=([0-9,]+)',str(error))
   if not match:raise
   extra=set(w['extra_basins'])|{int(x) for x in match[1].split(',') if x}
   if len(extra)==len(w['extra_basins']):raise RuntimeError('native basin expansion made no progress') from error
   w['extra_basins']=sorted(extra);attempt+=1
   for key in ('start_day','initial_volumes','initial_active','initial_step_seconds','initial_head_hi','initial_head_lo'):w.pop(key,None)
   print(a.node,'divide overtopped; restarting from initial state; added basin roots',sorted(extra),flush=True)
 if not r.get('complete_forcing_interval',True):raise RuntimeError('原生求解只完成部分实际时段，不能写成逐日完成水账')
 arrays={k:r.pop(k) for k in ('total_storage','exit_m3','input_m3','evap_m3','seep_m3','mean_transfer_m3s','face_from','face_to','model_cells')}
 if 'moment_stage' in r:
  moment={key:r.pop('moment_'+key) for key in ('stage','low','volume','flow')}
  if r['moment_day']>=0:
   index=np.flatnonzero(moment['volume']>0).astype(np.int32);np.savez_compressed(out/'opening-state.npz',cells=index,stage=moment['stage'][index],head_lo=moment['low'][index],volume=moment['volume'][index],flow=moment['flow'],day=r['moment_day'],seconds=r['moment_seconds'],run_id=run_id,attempt=attempt)
 if 'mean_absolute_transfer_m3s' in r:arrays['mean_absolute_transfer_m3s']=r.pop('mean_absolute_transfer_m3s')
 for key in ('conduit_return','ground_from','ground_to','mean_ground_transfer_m3s','ground_external_m3','direct_runoff_outlet_m3','minimum_volume','minimum_stage','minimum_low','runoff_inlet'):
  if key in r:arrays[key]=r.pop(key)
 faces=r.pop('outlet_faces');volumes=r.pop('outlet_volumes');offsets=np.r_[0,np.cumsum([len(v) for v in faces])].astype(np.int64)
 arrays.update(outlet_offsets=offsets,outlet_faces=np.array([x for row in faces for x in row],dtype=np.int32),outlet_m3=np.array([x for row in volumes for x in row]))
 np.savez_compressed(out/'daily-summary.npz',**arrays)
 r.setdefault('surface_controls',surface_controls)
 r.setdefault('linear_solver',linear_solver)
 write(out/'water-ledger.json',dict(**r,run_id=run_id,attempt=attempt,model_id=model_id,water_threads=a.water_threads,seconds=time.monotonic()-start,days=days,start_day=w.get('start_day',0),resume_checkpoint=str(a.resume_checkpoint) if a.resume_checkpoint and w.get('start_day',0)>0 else None,initial_checkpoint=checkpoint_source if w.get('start_day',0)>0 else None,audit_region=audit_source,evaluation_start_day=w['evaluation_start_day'],kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest(),manning_n=s['config']['hydro']['reach_manning_n'],seep_m_day=w['seep_m_day'],local_coefficient_bound=mesh.coefficient_bound(_core.make_config(flat_config(s['config'])))))
 summary={k:v for k,v in r.items() if k not in ('selected_basins','stages','volumes','stages_low')}
 if 'region_audit' in summary:summary['region_audit']={**{k:v for k,v in summary['region_audit'].items() if k!='cells'},'physical_cells':len(summary['region_audit']['cells'])}
 print('water complete',a.node,a.refinement,json.dumps(summary),flush=True)

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('action',choices=['prepare','evolve','hydraulic','water','appearance']);p.add_argument('--node',type=int,required=True);p.add_argument('--output',type=Path,default=ROOT/'build/local-watershed-20261105-v4');p.add_argument('--refinement',type=int,default=2);p.add_argument('--days',type=int,default=0);p.add_argument('--warmup',type=int,default=3);p.add_argument('--step',type=float,default=10800.);p.add_argument('--initial-depth',type=float,default=0.);p.add_argument('--trace',action='store_true');p.add_argument('--run-tag',default='')
 restart=p.add_mutually_exclusive_group();restart.add_argument('--resume-checkpoint',type=Path);restart.add_argument('--domain-hints',type=Path,help='复用同一输入已发现的分水岭扩域范围，仍从初态重算')
 p.add_argument('--whole-island',action='store_true',help='诊断全岛；默认求解源径流最大流域与既定河谷、湖盆所在完整流域')
 p.add_argument('--refinement-mask',type=Path,help='evolve使用同源0/1栅格选数值加密域；不导入任何末态高程或剥蚀量')
 p.add_argument('--refinement-levels',type=Path,help='evolve使用同源四边形uint8档位1/2/4/8/16；共享边一致，不叠加旧二值提示的整格halo')
 p.add_argument('--loose-repose',action='store_true',help='evolve条件试验：按现有摩擦角逐步守恒搬运松散砂砾，不移动岩床；未标定，不用于事后拼断面')
 p.add_argument('--submerged-bedload',action=argparse.BooleanOptionalAction,default=None,help='evolve按来水、粗粒粒径和输沙能力分配洼地来沙，缺省沿用源配置')
 p.add_argument('--survey-resolutions',type=float,nargs=2,metavar=('METRES_A','METRES_B'),help='prepare生成同岛两份独立早期岩面，evolve自动核对湖盆露岩')
 p.add_argument('--rock-surveys',type=Path,nargs=2,metavar=('SURVEY_A','SURVEY_B'),help='evolve从两个独立的细格早期岩面核对原生地形')
 p.add_argument('--rock-pilot',type=Path,help='配合 --rock-surveys，只在已有湖盆的露岩处复核，并逐个原始地形格守恒')
 p.add_argument('--rock-registration',type=Path,help='evolve 在新的计算网格上复用同一份已登记的早期岩层，重新从初态演化')
 p.add_argument('--water-threads',type=int,choices=range(1,33),default=1,help='water残差计算线程数；保持每格原有求和顺序及原接受阈值')
 p.add_argument('--water-active-set',choices=('full','front'),help='固定集水交接内核的数值控制体集合；默认full，front用于同一方程的干湿前缘核对；旧内核拒绝此显式选项')
 p.add_argument('--water-linear-solver',choices=('blocks','global'),help='同一方程的线性求解；新核默认按Jacobian实际依赖分块，global保留原方法核对；旧核拒绝显式选项')
 p.add_argument('--water-audit-region',type=Path,help='water被动核对指定水域库存与接受通量；JSON需含同水力网格mesh_sha及唯一cells，不能据此裁剪求解域')
 a=p.parse_args()
 if a.water_audit_region and a.action!='water':p.error('--water-audit-region only applies to water')
 if a.submerged_bedload is not None and a.action!='evolve':p.error('--submerged-bedload only applies to evolve')
 if (a.rock_surveys or a.rock_pilot or a.rock_registration) and a.action!='evolve':p.error('岩层登记和复用选项仅用于 evolve')
 if a.rock_registration and (a.rock_surveys or a.rock_pilot):p.error('已登记的岩层与新调查、参考湖盆只能选择一项来源')
 if a.survey_resolutions and a.action!='prepare':p.error('--survey-resolutions only applies to prepare')
 {'prepare':prepare,'evolve':evolve,'hydraulic':hydraulic,'water':hydro,'appearance':appearance}[a.action](a)
if __name__=='__main__':main()
