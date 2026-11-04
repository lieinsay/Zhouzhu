"""把原生样板和接受水位序列封装成隔离GroupWorld包；只做数据IO。"""
from pathlib import Path
import argparse,json,sys,struct,hashlib,shutil
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from skyisle_gen import _core
from skyisle_gen.island.weather import TYPES

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,required=True);p.add_argument('--node',type=int,required=True);p.add_argument('--output',type=Path,required=True)
 a=p.parse_args();d=a.input/str(a.node);g=dict(np.load(d/'fields.npz'));j=json.loads((d/'island.json').read_text(encoding='utf-8'))
 report=json.loads((d/'watershed-report.json').read_text(encoding='utf-8'));H,W=g['height'].shape;land=g['island_id']>=0;origin=j['raster']['origin_km'];res=j['raster']['res_m']
 x0=origin[0]*1000+res*.5;z0=-origin[1]*1000+res*.5
 nearest_path=d/'void-source-index.npy'
 if nearest_path.exists():nearest=np.load(nearest_path)
 else:
  _,nearest=_core.nearest_propagate(land.astype(np.uint8),max(H,W),res,None);np.save(nearest_path,nearest)
 if np.any(nearest<0):raise ValueError('unextended source grid')
 height=g['surface_ground_m'].ravel()[nearest.ravel()].reshape(H,W).astype('<f4')
 island=g['island_id'].ravel()[nearest.ravel()].reshape(H,W).astype('u1')
 # The source receiving graph is exported verbatim; no inverse routing from
 # rounded accumulation. Water snapshots use their own accepted native faces.
 flow=np.zeros((H,W),dtype='u1');offsets=[(-1,0),(1,0),(0,-1),(0,1),(-1,-1),(-1,1),(1,-1),(1,1)]
 rr,cc=np.indices((H,W));ri=g['recv_i'];rj=g['recv_j']
 for n,(dr,dc) in enumerate(offsets):flow[land&(ri-rr==dr)&(rj-cc==dc)]=n+1
 raw=bytearray(b'ZZWG'+struct.pack('<IIIddd',8,H,W,res,x0,z0))
 for v,typ in [(height,'<f4'),(g['coast_dist_m'],'<f4'),(island,'u1'),(g['landcover'],'u1'),(g['stream'],'u1'),(flow,'u1'),(np.where(land,g['flowacc_km2'],0),'<f4'),(np.zeros((H,W)),'<u2'),(np.zeros((H,W)),'<u2'),(g['terrain_zone'],'u1')]:raw.extend(np.asarray(v,dtype=typ).tobytes())
 # Resource fields remain native; settlements/resources point products were
 # not captured for this hydrology sample and are explicitly absent.
 for key in ('ore','sulfur','placer','clay','gravel','stone','salt'):
  if 'res_'+key in g:field=g['res_'+key]
  elif 'res_field' in g:field=g['res_field'][('ore','sulfur','placer','clay','gravel','stone','salt').index(key)]
  else:raise ValueError('missing captured native resource field '+key)
  raw.extend(np.asarray(field,dtype='u1').tobytes())
 raw.extend(np.where(land,g['patch_id']+1,0).astype('<u2').tobytes())
 for key,typ in [('lith','u1'),('rockwall_dir','u1'),('rockwall_m','<f4')]:raw.extend(g[key].astype(typ).tobytes())
 islands=[]
 for b in j['islands']:
  shore=g['coast_dist_m'][g['island_id']==b['id']]
  islands.append(dict(id=b['id'],rim_m=b['rim_m'],cliff_m=b['cliff_m'],keel_m=b['keel_m'],max_shore_m=float(max(shore))))
 for label,case in report['cases'].items():
  out=a.output/str(a.node)/label;out.mkdir(parents=True,exist_ok=True)
  (out/'terrain.bin').write_bytes(raw);shutil.copyfile(d/f'watershed-{label}.bin',out/'watershed.bin')
  info=dict(source=dict(node=a.node,seed=42,lat=j['meta']['lat'],lon=j['meta']['lon'],generator_kernel_sha256=report['kernel_sha256']),islands=islands,
      hydro=dict(watershed_snapshot=1,year=case['year'],day_of_year=case['day_of_year'],scope='accepted static water state; not runtime seasonal simulation'),villages=[],docks=[])
  (out/'world.json').write_text(json.dumps(info,ensure_ascii=False,indent=2),encoding='utf-8')
  (out/'sites.tsv').write_text(''.join(f"island\t{b['id']}\t{b['rim_m']}\t{b['cliff_m']}\t{b['keel_m']}\t{b['max_shore_m']}\n" for b in islands),encoding='utf-8')
  # Exact source year/day weather is recorded beside the snapshot. No sunny
  # replacement is made to improve a capture.
  wx=np.load(a.input.parent/'baseline'/str(a.node)/'weather.npz');wc=json.loads((a.input.parent/'baseline'/str(a.node)/'weather-source.json').read_text(encoding='utf-8'))
  y=case['year'];P=wx[f'precip_mm_{y}'];T=wx[f'temp_c_{y}']
  climate=f"# year_days 336 precip_mm {sum(P)}\n# calendar seasons 4 months_per_season 3 days_per_month 28 solstice_n 126\n# sun lat {j['meta']['lat']} lon {j['meta']['lon']} tilt 34\n# climate ref_m {wc['reference_height_m']} lapse {wc['lapse_c_km']} rim_m {j['islands'][0]['rim_m']} fog_rise_m 800 snow_temp 0.5\n"
  weather=climate+''.join(f'{k}\t{float(P[k])}\t{float(T[k])}\t{TYPES[int(wx[f"type_{y}"][k])]}\t{float(wx[f"wind_from_deg_{y}"][k])}\t{float(wx[f"wind_ms_{y}"][k])}\t{int(wx[f"sailable_{y}"][k])}\t{int(wx[f"storm_event_{y}"][k])}\n' for k in range(len(P)))
  (out/'weather.tsv').write_text(weather,encoding='utf-8')
  data=np.load(d/f'watershed-{label}.npz');metrics=case['metrics'];main=metrics['main']['cells'];by={int(k):n for n,k in enumerate(data['cells'])}
  # Targets are generated source positions, not hand-authored water scenery.
  points=[]
  for k in main:
   n=by[k];level=float(data['stage'][n]);bed=float(min(data['bed'][n]));points.append((level-bed,n))
  depth,n=max(points);cx,cz,nx,nz=data['position'][n];level=float(data['stage'][n])
  moments=[dict(name='main',target=[float(cx),level,float(cz)],eye=[float(cx+nx*100),level+70,float(cz+nz*100)],height_probes=[[float(cx),float(cz)]])]
  sr=json.loads((d/'seasons-k1-init0.json').read_text(encoding='utf-8'));lake=next(l for l in sr['lakes'] if l['source_id']==report['lake_id']);cells=lake['source_cells'];x=np.array([x0+(k%W)*res for k in cells]);z=np.array([z0+(k//W)*res for k in cells]);season=np.load(d/'seasons-k1-init0.npz');eta=float(season[f"lake_{report['lake_id']}_level_z"][case['day']]);extent=max(np.ptp(x),np.ptp(z),100)
  moments.append(dict(name='lake',target=[float(np.mean(x)),eta,float(np.mean(z))],eye=[float(np.mean(x)+extent*.7),eta+extent*.65,float(np.mean(z)+extent*.7)],height_probes=[[float(x[k]),float(z[k])] for k in range(len(cells))]))
  # Independent ground/water queries at actual exported section ordinates.
  queries=[]
  for n,k in enumerate(data['cells']):
   if not np.isfinite(data['stage'][n]):continue
   cx,cz,nx,nz=data['position'][n]
   for t in (0,15,30,45,60):queries.append([float(cx+nx*data['x'][n,t]),float(cz+nz*data['x'][n,t])])
  view=dict(node=a.node,label=label,day=case['day_of_year'],year=case['year'],moments=moments,queries=queries,diagnostic_sample=True)
  (out/'focus.tsv').write_text(''.join(' '.join(map(str,m['target']))+'\n' for m in moments),encoding='utf-8')
  (out/'view.json').write_text(json.dumps(view,ensure_ascii=False,indent=2),encoding='utf-8')
  hashes={f.name:hashlib.sha256(f.read_bytes()).hexdigest() for f in out.iterdir() if f.is_file() and f.name!='manifest.json'}
  (out/'manifest.json').write_text(json.dumps(hashes,indent=2),encoding='utf-8');print(out,flush=True)
if __name__=='__main__':main()
