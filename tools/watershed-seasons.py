"""用真实逐年天气调用原生湖链/径流核；材料漏水是明确的筛选情景。"""
from pathlib import Path
import argparse,json,sys,time,hashlib
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from skyisle_gen import _core
from skyisle_gen.island.engine import flat_config
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,required=True);p.add_argument('--node',type=int,required=True);p.add_argument('--seep-scale',type=float,default=1.);p.add_argument('--initial',type=float,default=0.);p.add_argument('--warmup-years',type=int,default=3)
 a=p.parse_args();d=a.input/str(a.node);s=json.loads((d/'source.json').read_text(encoding='utf-8'));g=dict(np.load(d/'fields.npz'));basins=s['basins'];island=1 if a.node==6068 else 0
 wx=a.input.parent/'baseline'/str(a.node);weather=np.load(wx/'weather.npz');w=json.loads((wx/'weather-source.json').read_text(encoding='utf-8'));years=int(w['years']);days=len(weather['reference_temp_c'])
 if not 0<=a.warmup_years<years:p.error('预热必须少于实际天气年数')
 w['rain_mm']=np.concatenate([weather[f'precip_mm_{y}'] for y in range(years)]).tolist();w['temp_c']=np.concatenate([weather[f'temp_c_{y}'] for y in range(years)]).tolist();w['reference_temp_c']=weather['reference_temp_c'].tolist();w['evaluation_start_day']=a.warmup_years*days
 stations=np.flatnonzero((g['island_id']==island)&((g['river']>0)|(g['stream']>0))).astype(np.int32)
 # Laboratory marl range and USGS/NRC fractured-rock screening priors.
 # Unit downward hydraulic gradient, not measured island permeability.
 K=np.array([0,np.sqrt(1e-9*6e-6),np.sqrt(1.66e-10*1.06e-8),.03/86400,.03/86400,0])
 leak=[float(np.mean(K[g['lith'].ravel()[b['cells']]]))*86400*a.seep_scale for b in basins]
 start=time.perf_counter();r=_core.watershed_season(g,basins,w,_core.make_config(flat_config(s['config'])),stations.tolist(),leak,a.initial);nd=len(w['rain_mm']);tail=w['evaluation_start_day']
 arrays=dict(station_cells=stations,flow_m3s=r.pop('station_flow_m3s'),surface_exit_m3=r.pop('surface_exit_m3'),underground_exit_m3=r.pop('underground_exit_m3'),basin_at=r.pop('basin_at'),flow_receivers=r.pop('flow_receivers'),mean_transfer_m3s=r.pop('mean_transfer_m3s'));rows=[]
 for l in r.pop('lakes'):
  b=basins[l['source_id']]
  for key in ('level_z','volume_m3','area_m2','outflow_m3','seepage_m3'):arrays[f"lake_{l['source_id']}_{key}"]=l.pop(key)
  volume=arrays[f"lake_{l['source_id']}_volume_m3"][tail:];level=arrays[f"lake_{l['source_id']}_level_z"][tail:];area=arrays[f"lake_{l['source_id']}_area_m2"][tail:]
  l.update(island=b['island'],spill_z=b['spill_z'],bottom_z=b['bottom_z'],min_volume_m3=float(min(volume)),max_volume_m3=float(max(volume)),min_area_m2=float(min(area)),max_area_m2=float(max(area)),min_depth_m=float(min(level)-b['bottom_z']),max_depth_m=float(max(level)-b['bottom_z']),seep_unit_gradient_m_day=leak[l['source_id']],source_cells=b['cells']);rows.append(l)
 if abs(r['residual_m3'])>=1e-7*max(1,r['surface_input_m3']):raise ValueError('原生水账超差')
 result=dict(**r,node=a.node,seep_scale=a.seep_scale,initial_fraction=a.initial,days=nd,evaluated_days=[tail,nd],years=years,material_K_m_s=K.tolist(),seepage_assumption='unit downward gradient; transferred out of surface domain',kernel_sha256=hashlib.sha256(Path(_core.__file__).read_bytes()).hexdigest(),seconds=time.perf_counter()-start,lakes=rows)
 stem=f'seasons-k{a.seep_scale:g}-init{a.initial:g}';np.savez_compressed(d/(stem+'.npz'),**arrays);(d/(stem+'.json')).write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
 print(json.dumps(dict(node=a.node,seconds=result['seconds'],residual_m3=r['residual_m3'],lakes=len(rows)),ensure_ascii=False))
if __name__=='__main__':main()
