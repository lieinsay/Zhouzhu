"""将局部守恒网格及实际库存快照封装为生产 GroupWorld 隔离包。"""
from pathlib import Path
import argparse,hashlib,json,struct,sys
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from skyisle_gen import _core
from skyisle_gen.island.weather import TYPES

def write(path,value):path.write_text(json.dumps(value,ensure_ascii=False,indent=2),encoding='utf-8')

def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--input',type=Path,default=ROOT/'build/local-watershed-20261105')
 p.add_argument('--node',type=int,required=True);p.add_argument('--refinement',type=int,default=2)
 p.add_argument('--step',type=float,default=21600);p.add_argument('--initial-depth',type=float,default=0)
 a=p.parse_args();d=a.input/str(a.node);md=d/f'refine-{a.refinement}'
 wd=md/f'water-step-{a.step:g}-init-{a.initial_depth:g}'
 source=json.loads((d/'source.json').read_text(encoding='utf-8'));j=source['island_metadata']
 ledger=json.loads((wd/'water-ledger.json').read_text(encoding='utf-8'))
 state=dict(np.load(md/'mesh.npz'));state.update(json.loads((md/'mesh.json').read_text(encoding='utf-8')))
 mesh=_core.local_mesh_restore(state);g=dict(np.load(d/'initial.npz'));app=np.load(d/'appearance.npz')
 H,W=g['height'].shape;land=g['island_id']>=0;res=j['raster']['res_m'];origin=j['raster']['origin_km']
 x0=origin[0]*1000+res*.5;z0=-origin[1]*1000+res*.5
 # Only exact original grid vertices are copied to the background. The full
 # actual triangle mesh overrides this coarse raster in the modeled domain.
 background=g['height'].copy();n=state['nodes'];rr=(n[:,1]-z0)/res;cc=(n[:,0]-x0)/res
 exact=(abs(rr-np.rint(rr))<1e-7)&(abs(cc-np.rint(cc))<1e-7)
 background[np.rint(rr[exact]).astype(int),np.rint(cc[exact]).astype(int)]=n[exact,2]+n[exact,3]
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
 for value,typ in [(app['lith'],'u1'),(zero,'u1'),(zero,'<f4')]:raw.extend(np.asarray(value,dtype=typ).tobytes())
 islands=[]
 for b in j['islands']:
  shore=g['coast_dist_m'][g['island_id']==b['id']]
  islands.append(dict(id=b['id'],rim_m=b['rim_m'],cliff_m=b['cliff_m'],keel_m=b['keel_m'],max_shore_m=float(max(shore))))
 daily=np.load(wd/'daily-summary.npz');first=ledger['evaluation_start_day'];exit_=daily['exit_m3'][first:ledger['days']]
 if len(exit_)<30:raise ValueError('need at least 30 evaluated days for dry-period selection')
 normal=first+int(np.argmin(abs(exit_-np.median(exit_))))
 dry=first+int(np.argmin(np.convolve(exit_,np.ones(30)/30,mode='valid')))+15
 wx=np.load(d/'weather.npz');wc=json.loads((d/'weather-source.json').read_text(encoding='utf-8'))
 dry_level=np.load(wd/'dry-levels.npy');report=dict(node=a.node,refinement=a.refinement,cases={},selection='whole modeled island boundary outflow P50 / lowest 30-day mean; not a single main-river gauge')
 # Fixed geographic controls from the preceding failed sample, chosen before
 # this evolution. Camera scale/coordinates are held between normal/dry cases.
 prior=json.loads((ROOT/f'build/watershed-20261104/packages/{a.node}/normal/view.json').read_text(encoding='utf-8'))
 for label,day in [('normal',normal),('dry',dry)]:
  out=a.input/'packages'/str(a.node)/label;out.mkdir(parents=True,exist_ok=True)
  frame=np.load(wd/'daily'/f'{day:04}.npz');stage=dry_level.copy();stage[frame['cells']]=frame['stage']
  faces=mesh.geometry(stage.tolist());wet=_core.watershed_wet_faces(faces)[:,2:].reshape(-1,3,4)
  A,B,C=wet[:,0],wet[:,1],wet[:,2]
  area=abs((B[:,0]-A[:,0])*(C[:,1]-A[:,1])-(B[:,1]-A[:,1])*(C[:,0]-A[:,0]))*.5
  actual_volume=float(np.sum(area*np.mean(wet[:,:,3]-wet[:,:,2],axis=1)))
  inventory=float(sum(frame['volume']));volume_error=actual_volume-inventory
  if abs(volume_error)>max(1e-4,inventory*1e-9):raise ValueError(f'water mesh inventory mismatch: {volume_error}')
  (out/'terrain.bin').write_bytes(raw)
  (out/'watershed.bin').write_bytes(b'ZWS1'+struct.pack('<I',len(faces))+faces.astype('<f8').tobytes())
  year=day//336;doy=day%336
  info=dict(source=dict(node=a.node,seed=42,lat=j['meta']['lat'],lon=j['meta']['lon'],generator_kernel_sha256=ledger['kernel_sha256']),islands=islands,hydro=dict(watershed_snapshot=1,year=year,day_of_year=doy,scope='accepted conservative local river/lake inventory snapshot'),villages=[],docks=[],missing_products=['updated landcover/lithology','resources','settlements','rockwall survey'])
  write(out/'world.json',info)
  (out/'sites.tsv').write_text(''.join(f"island\t{b['id']}\t{b['rim_m']}\t{b['cliff_m']}\t{b['keel_m']}\t{b['max_shore_m']}\n" for b in islands),encoding='utf-8')
  P=wx[f'precip_mm_{year}'];T=wx[f'temp_c_{year}']
  climate=f"# year_days 336 precip_mm {sum(P)}\n# calendar seasons 4 months_per_season 3 days_per_month 28 solstice_n 126\n# sun lat {j['meta']['lat']} lon {j['meta']['lon']} tilt 34\n# climate ref_m {wc['reference_height_m']} lapse {wc['lapse_c_km']} rim_m {j['islands'][0]['rim_m']} fog_rise_m 800 snow_temp 0.5\n"
  weather=climate+''.join(f'{k}\t{float(P[k])}\t{float(T[k])}\t{TYPES[int(wx[f"type_{year}"][k])]}\t{float(wx[f"wind_from_deg_{year}"][k])}\t{float(wx[f"wind_ms_{year}"][k])}\t{int(wx[f"sailable_{year}"][k])}\t{int(wx[f"storm_event_{year}"][k])}\n' for k in range(len(P)))
  (out/'weather.tsv').write_text(weather,encoding='utf-8')
  moments=[]
  for old in prior['moments']:
   x,z=old['target'][0],old['target'][2]
   query=np.array([[x,z,source['island']]],dtype=np.float64)
   sampled=_core.watershed_geometry_probe(np.ascontiguousarray(background),g['island_id'],x0,z0,res,faces,query)[0]
   y=float(max(sampled[0],sampled[1]));dy=y-old['target'][1]
   moments.append(dict(name=old['name'],target=[x,y,z],eye=[old['eye'][0],old['eye'][1]+dy,old['eye'][2]],height_probes=old['height_probes']))
  # Interior triangle centroids avoid assigning an ambiguous two-sided cell
  # stage to a shared edge. A deterministic sample covers all wet positions.
  centroids=wet.mean(axis=1);take=np.linspace(0,len(centroids)-1,min(1500,len(centroids)),dtype=int)
  queries=centroids[take][:,[0,1]].tolist()
  queries.extend([[m['target'][0],m['target'][2]] for m in moments])
  write(out/'view.json',dict(node=a.node,label=label,day=doy,year=year,moments=moments,queries=queries,diagnostic_sample=True))
  (out/'focus.tsv').write_text(''.join(' '.join(map(str,m['target']))+'\n' for m in moments),encoding='utf-8')
  write(out/'manifest.json',{f.name:hashlib.sha256(f.read_bytes()).hexdigest() for f in out.iterdir() if f.is_file() and f.name!='manifest.json'})
  report['cases'][label]=dict(day=day,year=year,day_of_year=doy,inventory_m3=inventory,mesh_volume_m3=actual_volume,volume_error_m3=volume_error,wet_area_m2=float(sum(area)),maximum_depth_m=float(np.max(wet[:,:,3]-wet[:,:,2])),faces=len(faces),outlet_m3_day=float(daily['exit_m3'][day]))
  print(a.node,label,report['cases'][label],flush=True)
 write(md/'package-report.json',report)
if __name__=='__main__':main()
