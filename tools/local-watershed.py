"""局部共享网格的源输入、演化和产物编排；过程算法全部在生成器C++。"""
from pathlib import Path
import argparse,copy,json,sys,time,hashlib,os
import numpy as np
ROOT=Path(__file__).resolve().parents[1];GEN=ROOT/'extern/skyisle-gen';sys.path.insert(0,str(GEN))
if os.environ.get('SKYISLE_LOCAL_KERNEL'):
 import importlib.util
 spec=importlib.util.spec_from_file_location('skyisle_gen._core',os.environ['SKYISLE_LOCAL_KERNEL']);module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);sys.modules['skyisle_gen._core']=module
from skyisle_gen import _core
from skyisle_gen.cli import _ctx_from_run
from skyisle_gen.island import generate,island_config,_node_inputs
from skyisle_gen.island.engine import flat_config,build_hydro_cpp,inputs,planet_obj

def write(path,value):path.write_text(json.dumps(value,ensure_ascii=False,indent=2),encoding='utf-8')
def save_mesh(mesh,d):
 state=mesh.state();np.savez_compressed(d/'mesh.npz',**{k:v for k,v in state.items() if isinstance(v,np.ndarray)})
 write(d/'mesh.json',{k:v for k,v in state.items() if not isinstance(v,np.ndarray)})
def load_mesh(d):
 state=dict(np.load(d/'mesh.npz'));state.update(json.loads((d/'mesh.json').read_text(encoding='utf-8')));return _core.local_mesh_restore(state)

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
 weather={};planet=planet_obj(ctx);cfg=_core.make_config(flat_config(config))
 for year in range(6):
  w=_core.weather_year(inputs(ctx,a.node,g['inp']),planet,cfg,g['json']['islands'][0]['rim_m'],year)
  for key,value in w['weather'].items():
   if isinstance(value,(list,np.ndarray)) and np.asarray(value).dtype.kind!='O':weather[f'{key}_{year}']=np.asarray(value)
  if year==0:weather['reference_temp_c']=np.asarray(w['daily']['temp_c'])
 np.savez_compressed(d/'weather.npz',**weather)
 inp=g['inp'];write(d/'weather-source.json',dict(climate_rain_mm=inp['precip']*inp['precip_mm_ref'],reference_height_m=inp['height_m'],lapse_c_km=inp['lapse_c_per_km'],res_m=100.,day_seconds=86400.,years=6))
 print('prepared',a.node,sorted(initial),flush=True)

def evolve(a):
 d=a.output/str(a.node);s=json.loads((d/'source.json').read_text(encoding='utf-8'));fields=dict(np.load(d/'initial.npz'));pilot=ROOT/'build/watershed-20261104/budget'/str(a.node)
 old=np.load(pilot/'fields.npz');assert np.array_equal(old['island_id'],fields['island_id'])
 refine=np.zeros(fields['height'].shape,dtype=np.uint8);refine.ravel()[np.load(pilot/'watershed-shapes.npz')['cells']]=1
 for b in json.loads((pilot/'source.json').read_text(encoding='utf-8'))['basins']:
  if b['island']==s['island']:refine.ravel()[b['cells']]=1
 meta=s['island_metadata'];origin=dict(res_m=meta['raster']['res_m'],x0_km=meta['raster']['origin_km'][0],y0_km=meta['raster']['origin_km'][1])
 start=time.monotonic();mesh=_core.local_mesh_create(fields,dict(refine=refine),s['strat_raw'][s['island']],s['island'],a.refinement,origin)
 md=mesh.state();print('mesh',a.node,a.refinement,'nodes',len(md['nodes']),'triangles',len(md['triangles']),'cells',len(md['cell_metrics']),flush=True)
 out=d/f'refine-{a.refinement}';out.mkdir(parents=True,exist_ok=True)
 def progress(step,years):print(a.node,a.refinement,'accepted step',step,'years',years,'seconds',time.monotonic()-start,flush=True)
 ledger=mesh.evolve(_core.make_config(flat_config(s['config'])),42,progress);save_mesh(mesh,out)
 write(out/'solid-ledger.json',dict(**ledger,seconds=time.monotonic()-start,kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest()))
 print('evolved',a.node,a.refinement,json.dumps(ledger),flush=True)

def appearance(a):
 d=a.output/str(a.node);s=json.loads((d/'source.json').read_text(encoding='utf-8'));g=dict(np.load(d/'initial.npz'));ctx=_ctx_from_run(str(GEN/'out/seed42'))
 g.update(inp=_node_inputs(ctx,a.node),json=copy.deepcopy(s['island_metadata']),res_km=.1,strat_raw=s['strat_raw'])
 c=copy.deepcopy(s['config']);c['surface']['enabled']=False;c['watershed']['enabled']=False
 build_hydro_cpp(ctx,a.node,c,g)
 np.savez_compressed(d/'appearance.npz',landcover=g['landcover'],lith=g['lith'])
 print('appearance is the native pre-window coarse classification; not an ecology update',flush=True)

def hydro(a):
 d=a.output/str(a.node);md=d/f'refine-{a.refinement}';mesh=load_mesh(md);s=json.loads((d/'source.json').read_text(encoding='utf-8'));wx=np.load(d/'weather.npz');w=json.loads((d/'weather-source.json').read_text(encoding='utf-8'))
 days=a.days or 6*336
 w.update(rain_mm=np.concatenate([wx[f'precip_mm_{y}'] for y in range(6)])[:days].tolist(),temp_c=np.concatenate([wx[f'temp_c_{y}'] for y in range(6)])[:days].tolist(),reference_temp_c=wx['reference_temp_c'].tolist(),evaluation_start_day=min(a.warmup*336,days-1))
 K=np.array([0.,np.sqrt(1e-9*6e-6),np.sqrt(1.66e-10*1.06e-8),.03/86400,.03/86400,0.]);w['seep_m_day']=(K*86400).tolist()
 out=md/f'water-step-{a.step:g}-init-{a.initial_depth:g}';out.mkdir(parents=True,exist_ok=True);frame_dir=out/'daily';frame_dir.mkdir(exist_ok=True)
 write(out/'run-info.json',dict(pid=os.getpid(),node=a.node,days=days,refinement=a.refinement,step=a.step,command=sys.argv))
 np.save(out/'dry-levels.npy',mesh.dry_levels())
 start=time.monotonic()
 def progress(day,storage):print(a.node,a.refinement,'water day',day,'storage',storage,'seconds',time.monotonic()-start,flush=True)
 def frame(day,level,volume):
  index=np.flatnonzero(volume>1e-10).astype(np.int32);np.savez_compressed(frame_dir/f'{day:04}.npz',cells=index,stage=level[index],volume=volume[index])
 flat=flat_config(s['config']);flat['num']['local.water_trace']=float(a.trace)
 r=mesh.water(w,_core.make_config(flat),[],initial_depth=a.initial_depth,max_step_seconds=a.step,progress=progress,day_frame=frame)
 arrays={k:r.pop(k) for k in ('total_storage','exit_m3','input_m3','evap_m3','seep_m3','mean_transfer_m3s','face_from','face_to')}
 faces=r.pop('outlet_faces');volumes=r.pop('outlet_volumes');offsets=np.r_[0,np.cumsum([len(v) for v in faces])].astype(np.int64)
 arrays.update(outlet_offsets=offsets,outlet_faces=np.array([x for row in faces for x in row],dtype=np.int32),outlet_m3=np.array([x for row in volumes for x in row]))
 np.savez_compressed(out/'daily-summary.npz',**arrays)
 write(out/'water-ledger.json',dict(**r,seconds=time.monotonic()-start,days=days,evaluation_start_day=w['evaluation_start_day'],kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest(),manning_n=s['config']['hydro']['reach_manning_n'],seep_m_day=w['seep_m_day'],local_coefficient_bound=mesh.coefficient_bound(_core.make_config(flat_config(s['config'])))))
 print('water complete',a.node,a.refinement,json.dumps(r),flush=True)

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('action',choices=['prepare','evolve','water','appearance']);p.add_argument('--node',type=int,required=True);p.add_argument('--output',type=Path,default=ROOT/'build/local-watershed-20261105');p.add_argument('--refinement',type=int,default=2);p.add_argument('--days',type=int,default=0);p.add_argument('--warmup',type=int,default=3);p.add_argument('--step',type=float,default=21600.);p.add_argument('--initial-depth',type=float,default=0.);p.add_argument('--trace',action='store_true')
 a=p.parse_args();{'prepare':prepare,'evolve':evolve,'water':hydro,'appearance':appearance}[a.action](a)
if __name__=='__main__':main()
