"""汇总原生水域样板的可核对量测及失败边界；图仅来自源数据。"""
from pathlib import Path
import argparse,json,sys,hashlib,collections
import numpy as np
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
from skyisle_gen import _core

def inscribed_diameter(xy,spacing):
 # Audit statistic of the native wet triangles, not a terrain/water model.
 points=xy.reshape(-1,2);low=np.min(points,axis=0);high=np.max(points,axis=0)
 xx,zz=np.meshgrid(np.arange(low[0],high[0]+spacing,spacing),np.arange(low[1],high[1]+spacing,spacing))
 candidates=np.c_[xx.ravel(),zz.ravel()];inside=np.zeros(len(candidates),dtype=bool)
 boundary=collections.Counter();endpoints={}
 for t in xy:
  a,b,c=t;D=(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0])
  if abs(D)<1e-12:continue
  w1=((candidates[:,0]-a[0])*(c[1]-a[1])-(candidates[:,1]-a[1])*(c[0]-a[0]))/D
  w2=((b[0]-a[0])*(candidates[:,1]-a[1])-(b[1]-a[1])*(candidates[:,0]-a[0]))/D
  inside|=(w1>=-1e-10)&(w2>=-1e-10)&(w1+w2<=1+1e-10)
  for j in range(3):
   u,v=t[j],t[(j+1)%3];key=tuple(sorted((tuple(np.round(u,6)),tuple(np.round(v,6)))))
   boundary[key]+=1;endpoints[key]=(u,v)
 wet=candidates[inside]
 if not len(wet):return 0.
 distance=np.full(len(wet),np.inf)
 for key,count in boundary.items():
  if count!=1:continue
  a,b=endpoints[key];delta=b-a;length=np.dot(delta,delta)
  if length<1e-16:continue
  t=np.clip((wet-a)@delta/length,0,1);distance=np.minimum(distance,np.linalg.norm(wet-a-t[:,None]*delta,axis=1))
 return float(2*max(distance))

def footprint(g,record,level,x0,z0):
 W=g['height'].shape[1];h=g['height'].ravel();raw=[]
 for t in record['triangles']:
  row=[record['island'],2.]
  for k in t:row.extend([x0+(k%W)*100,z0+(k//W)*100,float(np.float32(h[k])),level])
  raw.append(row)
 wet=_core.watershed_wet_faces(np.array(raw,dtype=np.float64))[:,2:].reshape(-1,3,4)
 if not len(wet):return dict(area_m2=0.,volume_m3=0.,principal_width_m=0.,principal_length_m=0.,maximum_depth_m=0.),np.empty((0,3,2))
 xy=wet[:,:,:2];cross=abs((xy[:,1,0]-xy[:,0,0])*(xy[:,2,1]-xy[:,0,1])-(xy[:,1,1]-xy[:,0,1])*(xy[:,2,0]-xy[:,0,0]))*.5
 depth=wet[:,:,3]-wet[:,:,2];volume=float(np.sum(cross*np.mean(depth,axis=1)))
 vertices=xy.reshape(-1,2);mean=np.mean(vertices,axis=0);_,vec=np.linalg.eigh(np.cov(vertices.T));coordinates=(vertices-mean)@vec
 spans=np.ptp(coordinates,axis=0)
 return dict(area_m2=float(sum(cross)),volume_m3=volume,principal_width_m=float(min(spans)),principal_length_m=float(max(spans)),maximum_depth_m=float(max(depth.ravel())),
             inscribed_diameter_5m=inscribed_diameter(xy,5.),inscribed_diameter_2_5m=inscribed_diameter(xy,2.5)),xy

def main():
 ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--input',type=Path,required=True);ap.add_argument('--output',type=Path,required=True);args=ap.parse_args();args.output.mkdir(parents=True,exist_ok=True)
 result=dict(accepted_full_watershed=False,scope='4398主岛与6068出生岛：完整源流域图、季节湖节点与条件河床/水面；失败点保留',nodes={});figures={}
 for node in (4398,6068):
  d=args.input/str(node);g=dict(np.load(d/'fields.npz'));j=json.loads((d/'island.json').read_text(encoding='utf-8'));r=json.loads((d/'watershed-report.json').read_text(encoding='utf-8'));s=json.loads((d/'seasons-k1-init0.json').read_text(encoding='utf-8'));season=np.load(d/'seasons-k1-init0.npz');full=np.load(d/'seasons-k1-init1.npz');island=r['island']
  x0=j['raster']['origin_km'][0]*1000+50;z0=-j['raster']['origin_km'][1]*1000+50
  original=np.load(args.input.parent/'baseline'/str(node)/'fields.npz');same_mask=bool(np.array_equal(g['island_id'],original['island_id']))
  row=dict(island=island,island_area_km2=float(np.sum(g['island_id']==island)*.01),source_mask_unchanged=same_mask,stations=r['station_count'],reaches=r['reach_count'],missing_surface_links=len(r['gaps']),
           unsupported_sections=collections.Counter(v['status'] for v in r['unsupported']),reconstruction_max_change_m=r['reconstruction_change_m'],cases={},lakes=[],seasonal_surface_budget_residual_m3=s['residual_m3'])
  for label,c in r['cases'].items():
   row['cases'][label]=dict(day=c['day'],year=c['year'],day_of_year=c['day_of_year'],solver_status=collections.Counter(v['status'] for v in c['solves']),
      max_water_residual_m3=max(abs(v.get('residual_m3',0)) for v in c['solves']),geometry_readback_m=c['readback_error_m'],conditional_main=c['metrics']['main'])
  for l in s['lakes']:
   if l['island']!=island:continue
   key=f"lake_{l['source_id']}_volume_m3";vol=season[key];dry_day=1008+int(np.argmin(vol[1008:]));level=float(season[f"lake_{l['source_id']}_level_z"][dry_day]);metric,xy=footprint(g,l,level,x0,z0)
   discrepancy=abs(metric['volume_m3']-float(vol[dry_day]));item=dict(id=l['source_id'],minimum_day=dry_day,**metric,storage_integral_error_m3=discrepancy,
       initial_state_late_max_difference_m3=float(max(abs(vol[1008:]-full[key][1008:]))),outflow_at_minimum_m3s=float(season[f"lake_{l['source_id']}_outflow_m3"][dry_day]/86400))
   row['lakes'].append(item)
   if l['source_id']==r['lake_id']:
    row['target_lake']=item;figures[node]=(xy,metric)
    item['seepage_envelope']=[]
    for scale in (.1,1,10):
     scenario=json.loads((d/f'seasons-k{scale:g}-init0.json').read_text(encoding='utf-8'));v=next(v for v in scenario['lakes'] if v['source_id']==l['source_id'])
     item['seepage_envelope'].append(dict(scale=scale,min_volume_m3=v['min_volume_m3'],min_area_m2=v['min_area_m2'],min_depth_m=v['min_depth_m']))
    recv=season['flow_receivers'].ravel();karst=g['karst'].ravel();path=[];k=l['outlet_cell'];surface_length=0.;underground=[];W=g['height'].shape[1]
    while k>=0:
     path.append(int(k));n=int(recv[k])
     if n>=0:
      length=100*np.hypot(k//W-n//W,k%W-n%W)
      if karst[k]==1 or length>142:underground.append([int(k),n])
      else:surface_length+=length
     k=n
    item['downstream_path']=path;item['surface_path_length_m']=float(surface_length);item['underground_edges']=underground
  row['lakes'].sort(key=lambda l:-l['area_m2']);row['number_lakes_inscribed_diameter_ge200m']=sum(v.get('inscribed_diameter_2_5m',0)>=200 for v in row['lakes']);row['number_lakes_area_ge1km2']=sum(v['area_m2']>=1e6 for v in row['lakes'])
  row['limits']=['断面闭合尚未完成完整三维岩沙库存守恒','铺接回读消除表示不一致，不等于验证了形态成因','岸坡不支持状态与未收敛水力保留在完整流域中，不作为验收成功','季节渗漏是材料先验情景，地下转出尚未求解瞬态回流','分散断块是明确的运动学初态先验，不是已验证的断裂应力史']
  result['nodes'][str(node)]=row
  print(node,'lake',row['target_lake'],'conditional river',row['cases']['normal']['conditional_main']['continuous_gt3_m'],flush=True)
 (args.output/'measurements.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
 import matplotlib;matplotlib.use('Agg')
 import matplotlib.pyplot as plt
 from matplotlib.collections import PolyCollection
 from matplotlib.font_manager import FontProperties
 font=FontProperties(fname='C:/Windows/Fonts/msyh.ttc');fig,axes=plt.subplots(1,2,figsize=(11,6),layout='constrained')
 for ax,(node,(xy,metrics)) in zip(axes,figures.items()):
  center=np.mean(xy.reshape(-1,2),axis=0);points=xy-center
  ax.add_collection(PolyCollection(points,facecolors='#247fa8',edgecolors='none'));ax.autoscale();ax.set_aspect('equal');ax.invert_yaxis();ax.grid(alpha=.2)
  ax.set_title(f"#{node} 枯水最小湖面\n{metrics['area_m2']/1e4:.2f} 公顷 · {metrics['volume_m3']/1e4:.2f} 万立方米",fontproperties=font)
  ax.set_xlabel('东西距离（米）',fontproperties=font);ax.set_ylabel('南北距离（米）',fontproperties=font)
  ax.text(.02,.02,f"最大内接圆直径：约{metrics['inscribed_diameter_2_5m']:.0f} m\n最大水深：{metrics['maximum_depth_m']:.2f} m",transform=ax.transAxes,fontproperties=font,bbox=dict(facecolor='white',alpha=.85,edgecolor='none'))
 fig.suptitle('同源三角形湖底的实际湿区（两图坐标按各自米制标注）',fontproperties=font)
 fig.savefig(args.output/'lake-footprints.png',dpi=170);plt.close(fig)
if __name__=='__main__':main()
