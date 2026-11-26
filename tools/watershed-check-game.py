"""把生产GroupWorld的床面、水位、碰撞回读与原生样板逐点对照。"""
from pathlib import Path
import argparse,json,sys,struct,hashlib
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from local_watershed_kernel import core as _core
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--source',type=Path,required=True);p.add_argument('--package',type=Path,required=True);p.add_argument('--game',type=Path,required=True);a=p.parse_args()
 report=json.loads((a.game/'game-report.json').read_text(encoding='utf-8'));meta=json.loads((a.package/'view.json').read_text(encoding='utf-8'));d=a.source/str(int(meta['node']));island=1 if int(meta['node'])==6068 else 0
 run=json.loads((a.game/'run.json').read_text(encoding='utf-8'))
 if run['checked_exit']!=0 or not report.get('done'):raise ValueError('game execution did not complete successfully')
 for name,expected in run['package_sha256'].items():
  if Path(name).name!=name or hashlib.sha256((a.package/name).read_bytes()).hexdigest()!=expected:raise ValueError(f'game readback belongs to a different package: {name}')
 if 'clock_date' in report and (int(report['clock_date']['day_of_year'])!=int(meta['day']) or abs(float(report['hour'])-float(meta.get('hour',12)))>1e-6):raise ValueError('observed game calendar/time differs from source snapshot')
 if (d/'initial.npz').exists():
  j=json.loads((d/'source.json').read_text(encoding='utf-8'))['island_metadata']
  terrain=(a.package/'terrain.bin').read_bytes();version,H,W,res,x,z=struct.unpack_from('<IIIddd',terrain,4);assert version==8
  g=dict(surface_ground_m=np.frombuffer(terrain,dtype='<f4',count=H*W,offset=40).astype(np.float64).reshape(H,W),island_id=np.frombuffer(terrain,dtype='u1',count=H*W,offset=40+8*H*W).astype(np.int16).reshape(H,W))
 else:
  g=dict(np.load(d/'fields.npz'));j=json.loads((d/'island.json').read_text(encoding='utf-8'))
 data=(a.package/'watershed.bin').read_bytes();count=struct.unpack_from('<I',data,4)[0]
 offset,columns={b'ZWS1':(8,14),b'ZWS2':(8,17),b'ZWS3':(12,17),b'ZWS4':(20,17)}[data[:4]]
 faces=np.frombuffer(data,dtype='<f8',offset=offset,count=count*columns).reshape(count,columns)[:,:14].copy()
 res=j['raster']['res_m'];x0=j['raster']['origin_km'][0]*1000+res*.5;z0=-j['raster']['origin_km'][1]*1000+res*.5
 valid=[r for r in report['readings'] if r['bed'] is not None]
 q=np.array([[r['x'],r['z'],island] for r in valid],dtype=np.float64)
 native=_core.watershed_geometry_probe(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,res,faces,q)
 ground_error=np.array([abs(r['bed']-native[n,0]) for n,r in enumerate(valid)])
 water_error=[abs(r['water']['level']-native[n,1]) for n,r in enumerate(valid) if r['water']]
 missing_wet=sum(native[n,1]>native[n,0]+1e-8 and not r['water'].get('wet',False) for n,r in enumerate(valid))
 unexpected_wet=sum(native[n,1]<=native[n,0]-1e-8 and r['water'].get('wet',False) for n,r in enumerate(valid))
 collision=[abs(p['bed']-p['collision_y']) for shot in report['shots'] for p in shot['probes'] if p['collision_y'] is not None]
 missing_collision=sum(p['collision_y'] is None for shot in report['shots'] for p in shot['probes'])
 out=dict(node=int(meta['node']),label=meta['label'],native_vs_game_ground_probes=len(valid),outside_land_probes=len(report['readings'])-len(valid),
     maximum_ground_error_m=float(max(ground_error)),maximum_stage_error_m=float(max(water_error,default=0)),maximum_collision_error_m=float(max(collision,default=0)),
     collision_probes=len(collision),missing_collision_probes=missing_collision,source_time_verified='clock_date' in report,images=[s.get('image') for s in report['shots']],all_visible_queues_empty=all(s['pending']==0 for s in report['shots']))
 out.update(missing_wet_probes=int(missing_wet),unexpected_wet_probes=int(unexpected_wet))
 out['accepted_source_readback']=out['maximum_ground_error_m']<.001 and out['maximum_stage_error_m']<.001 and out['maximum_collision_error_m']<.01 and missing_collision==0 and missing_wet==0 and unexpected_wet==0 and out['all_visible_queues_empty']
 (a.game/'source-check.json').write_text(json.dumps(out,ensure_ascii=False,indent=2),encoding='utf-8');print(json.dumps(out,ensure_ascii=False));return 0 if out['accepted_source_readback'] else 1
if __name__=='__main__':sys.exit(main())
