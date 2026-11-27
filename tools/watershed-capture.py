"""捕获原生流域样板、初态与真实逐年天气；算法仍全部在生成器C++。"""
from pathlib import Path
import argparse,json,sys,hashlib
import numpy as np
ROOT=Path(__file__).resolve().parents[1];GEN=ROOT/'extern/skyisle-gen';sys.path.insert(0,str(GEN))
from skyisle_gen import _core
from skyisle_gen.cli import _ctx_from_run
from skyisle_gen.island import generate,_node_inputs
from skyisle_gen.island.rivernet import rivers_doc
from skyisle_gen.island.engine import flat_config,planet_obj,inputs

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--run',type=Path,default=GEN/'out/seed42');p.add_argument('--output',type=Path,required=True);p.add_argument('--nodes',type=int,nargs='+',default=[4398,6068]);p.add_argument('--mode',choices=['baseline','budget','no-extension'],default='budget');p.add_argument('--initial',action='store_true');p.add_argument('--weather',action='store_true');p.add_argument('--years',type=int,default=6)
 a=p.parse_args();ctx=_ctx_from_run(str(a.run));planet=planet_obj(ctx) if a.weather else None
 for node in a.nodes:
  d=a.output/a.mode/('initial' if a.initial else '')/str(node);d.mkdir(parents=True,exist_ok=True)
  sets=['island.surface.enabled=true','island.hydro.capture_topographic_v1=false','island.hydro.reach_geometry_v1=false','engine.threads=4']
  if a.mode!='baseline':sets.append('island.watershed.enabled=true')
  if a.mode=='no-extension':sets.append('island.watershed.extension_prior=false')
  g=generate(ctx,node,sets=sets,steps=1 if a.initial else 4,write=False)
  np.savez_compressed(d/'fields.npz',**{k:v for k,v in g.items() if isinstance(v,np.ndarray) and v.dtype.kind!='O'})
  source=dict(config=g['island_config'],sets=sets,strat_raw=g.get('strat_raw'),basins=g.get('storage_basins'),kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest())
  for name,value in [('island',g['json']),('rivers',{} if a.initial else rivers_doc(g)),('source',source)]:
   (d/(name+'.json')).write_text(json.dumps(value,ensure_ascii=False),encoding='utf-8')
  if a.weather:
   inp=_node_inputs(ctx,node);cfg=_core.make_config(flat_config(source['config']));weather={}
   for year in range(a.years):
    w=_core.weather_year(inputs(ctx,node,inp),planet,cfg,g['json']['islands'][0]['rim_m'],year)
    for key,value in w['weather'].items():
     if isinstance(value,(list,np.ndarray)):
      array=np.array(value)
      if array.dtype.kind!='O':weather[f'{key}_{year}']=array
    if year==0:weather['reference_temp_c']=np.array(w['daily']['temp_c'])
   np.savez_compressed(d/'weather.npz',**weather)
   (d/'weather-source.json').write_text(json.dumps(dict(climate_rain_mm=inp['precip']*inp['precip_mm_ref'],reference_height_m=inp['height_m'],lapse_c_km=inp['lapse_c_per_km'],day_seconds=86400,res_m=100,years=a.years)),encoding='utf-8')
  print('captured',node,a.mode,'initial',a.initial,flush=True)
if __name__=='__main__':main()
