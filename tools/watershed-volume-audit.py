"""独立积分实际河床重建的地形体积偏差；不改动任何输入或产物几何。"""
from pathlib import Path
import argparse,json,sys,time
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from skyisle_gen import _core
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,required=True);p.add_argument('--node',type=int,required=True);p.add_argument('--spacings',type=float,nargs='+',default=[10.,5.]);a=p.parse_args();d=a.input/str(a.node)
 g=dict(np.load(d/'fields.npz'));meta=json.loads((d/'island.json').read_text(encoding='utf-8'));island=1 if a.node==6068 else 0;H,W=g['height'].shape
 x0=meta['raster']['origin_km'][0]*1000+50;z0=-meta['raster']['origin_km'][1]*1000+50
 raw=np.load(d/'watershed-normal.npz')['faces'];faces=np.ascontiguousarray(raw[raw[:,1]==1]);v=faces[:,2:].reshape(-1,3,4);centers=np.mean(v[:,:,:2],axis=1)
 rows=np.floor((centers[:,1]-z0)/100).astype(int);cols=np.floor((centers[:,0]-x0)/100).astype(int);quads=np.unique(rows*W+cols);rows,cols=quads//W,quads%W
 result=dict(node=a.node,reference='同一接受地表窗口的surface_ground_m；仅积分河槽重建，湖控制面排除',method='实际导出PL床面与同源背景的中点面积积分；两种采样间距，不把采样密度当新增地貌',quads=len(quads),cases=[])
 for spacing in a.spacings:
  start=time.monotonic();n=int(100/spacing);xx,zz=np.meshgrid((np.arange(n)+.5)*spacing,(np.arange(n)+.5)*spacing);x=(x0+cols[:,None]*100+xx.ravel()).ravel();z=(z0+rows[:,None]*100+zz.ravel()).ravel()
  q=np.c_[x,z,np.full(len(x),island)].astype(np.float64)
  actual=_core.watershed_geometry_probe(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],x0,z0,100.,faces,q)[:,0]
  background=np.array(_core.source_grid_samples(np.ascontiguousarray(g['surface_ground_m']),g['island_id'],((z-z0)/100).tolist(),((x-x0)/100).tolist(),[island]*len(x),True,True))
  change=(actual-background)*spacing**2
  row=dict(spacing_m=spacing,points=len(x),signed_ground_change_m3=float(np.sum(change)),cut_m3=float(-np.sum(np.minimum(change,0))),fill_m3=float(np.sum(np.maximum(change,0))),seconds=time.monotonic()-start)
  result['cases'].append(row);print(a.node,json.dumps(row),flush=True)
 result['refinement_difference_m3']=abs(result['cases'][-1]['signed_ground_change_m3']-result['cases'][-2]['signed_ground_change_m3']) if len(result['cases'])>1 else None
 (d/'volume-audit.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
if __name__=='__main__':main()
