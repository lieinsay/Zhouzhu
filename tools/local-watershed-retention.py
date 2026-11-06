"""只读量测深水点所在源地形洼地的坎下库存；截断几何只用于积分，不写游戏包。"""
from pathlib import Path
import argparse,hashlib,importlib.util,json,sys
import numpy as np
root=Path(__file__).resolve().parents[1];sys.path.insert(0,str(root/'tools'));spec=importlib.util.spec_from_file_location('study',root/'tools/local-watershed.py');study=importlib.util.module_from_spec(spec);spec.loader.exec_module(study)
from local_watershed_metrics import read_frame

def wet_measure(raw,count):
    clipped=study._core.watershed_wet_faces(np.ascontiguousarray(raw));wet=clipped[:,2:].reshape(-1,3,4)
    if not len(wet):return np.zeros(count),dict(volume_m3=0.,area_m2=0.,x_span_m=0.,z_span_m=0.)
    a,b,c=wet[:,0],wet[:,1],wet[:,2];area=abs((b[:,0]-a[:,0])*(c[:,1]-a[:,1])-(b[:,1]-a[:,1])*(c[:,0]-a[:,0]))*.5;volume=area*np.mean(wet[:,:,3]-wet[:,:,2],axis=1)
    return np.bincount(clipped[:,0].astype(np.int64),weights=volume,minlength=count),dict(volume_m3=float(np.sum(volume)),area_m2=float(np.sum(area)),x_span_m=float(np.ptp(wet[:,:,0])),z_span_m=float(np.ptp(wet[:,:,1])))

def connected_cells(state,volume,stage,anchor):
    faces=state['faces'];bed=state['nodes'][:,2]+state['nodes'][:,3];a=faces[:,0];b=faces[:,1];inside=b>=0;aa=a[inside];bb=b[inside];lo=np.minimum(bed[faces[inside,2]],bed[faces[inside,3]])
    take=(volume[aa]>0)&(volume[bb]>0)&(np.minimum(stage[aa],stage[bb])>lo+1e-9);aa=aa[take];bb=bb[take];src=np.r_[aa,bb];dst=np.r_[bb,aa];order=np.argsort(src,kind='stable');dst=dst[order];offset=np.r_[0,np.cumsum(np.bincount(src,minlength=len(volume)))]
    member=np.zeros(len(volume),dtype=bool)
    if volume[anchor]<=0:return member
    pending=[anchor];member[anchor]=True
    while pending:
        k=pending.pop()
        for other in dst[offset[k]:offset[k+1]]:
            if not member[other]:member[other]=True;pending.append(int(other))
    return member

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,default=root/'build/local-watershed-repose-v2-20261106');p.add_argument('--node',type=int,required=True);p.add_argument('--refinement',type=int,required=True);p.add_argument('--run-tag',default='repose-v2-v4');p.add_argument('--step',type=float,default=10800.);p.add_argument('--initial-depth',type=float,default=0.);a=p.parse_args()
    if not hasattr(study._core.LocalWatershed,'depression_at'):raise RuntimeError('请使用含只读depression_at的原生量测内核；不会改动生成产物或游戏水面')
    md=a.input/str(a.node)/f'refine-{a.refinement}';folder=md/(f'water-step-{a.step:g}-init-{a.initial_depth:g}'+('-'+a.run_tag if a.run_tag else ''));audit=json.loads((folder/'audit.json').read_text(encoding='utf-8'));water=audit['water'];info=json.loads((folder/'run-info.json').read_text(encoding='utf-8'));solid=json.loads((md/'solid-ledger.json').read_text(encoding='utf-8'))
    if any(info[key]!=water[key] for key in ('run_id','attempt','days')):raise ValueError('审计和实际水文运行不一致')
    hydraulic=study.water_mesh_dir(md)
    if hashlib.sha256((hydraulic/'mesh.npz').read_bytes()).hexdigest()!=info['mesh_sha']:raise ValueError('地形网格已变化，不能混用旧水文库存')
    report=dict(node=a.node,refinement=a.refinement,water_run_id=water['run_id'],geometry_kernel_sha256=solid['kernel_sha256'],water_kernel_sha256=water['kernel_sha256'],mesh_sha256=info['mesh_sha'],available=False,inspection_kernel_sha256=hashlib.sha256(Path(study._core.__file__).read_bytes()).hexdigest(),definition='fixed normal-time physical wet component intersected with the exact PL terrain depression around the deepest accepted-boundary retained point on the surface-outlet path; below-saddle volume excludes throughflow above its escape crest; not a lake classification, future no-inflow guarantee, or biological validation')
    point=audit['accepted_substep_minimum'].get('surface_outlet_main',{}).get('deepest_lower_bound_point')
    if point is None or not audit['surface_outlet_main']:
        report['reason']='no measured retained point on a resolved surface-outlet path'
    else:
        mesh=study.load_mesh(hydraulic);state=mesh.state();n=state['nodes'];tri=state['triangles'];owners=tri[:,3];count=len(state['cell_metrics']);matches=np.flatnonzero(np.all(n[:,:2]==np.array(point),axis=1));assert len(matches)==1;node=int(matches[0]);depression=mesh.depression_at(node);spill=float(depression['spill_level_m']);report.update(point=point,bed_m=float(depression['bottom_m']),spill_level_m=spill,point_depth_lower_bound_m=audit['accepted_substep_minimum']['surface_outlet_main']['maximum_point_depth_lower_bound_m'])
        if not len(depression['nodes']):report['reason']='the retained point has no closed terrain depression; its depth relies on continued flow/backwater or the conceptual groundwater supply'
        else:
            vertex=np.zeros(len(n),dtype=bool);vertex[depression['nodes']]=True;basin_cells=np.unique(owners[np.any(vertex[tri[:,:3]],axis=1)]);basin_mask=np.zeros(count,dtype=bool);basin_mask[basin_cells]=True;take=basin_mask[owners]
            cap_raw=mesh.geometry(np.full(count,spill).tolist())[take];cap_raw[:,0]=owners[take];capacity,capacity_geometry=wet_measure(cap_raw,count)
            normal=read_frame(folder,'normal',audit['cases']['normal']['day'],water);volume=np.zeros(count);volume[normal['cells']]=normal['volume'];stage=mesh.dry_levels();stage[normal['cells']]=normal['stage'];candidate=set(map(int,np.unique(owners[np.any(tri[:,:3]==node,axis=1)])));anchor=next(k for k in audit['surface_outlet_main']['cells'] if k in candidate);connected=connected_cells(state,volume,stage,anchor);region=connected&(capacity>0);capacity[~region]=0.;rows=region[cap_raw[:,0].astype(np.int64)];template=cap_raw[rows];report.update(available=True,anchor_cell=int(anchor),potential_basin_capacity=capacity_geometry,normal_footprint_capacity_m3=float(np.sum(capacity)),normal_footprint_physical_cells=int(np.count_nonzero(region)),cases={})
            face=state['faces'];coast=np.flatnonzero(face[:,1]<0);coast_lo=np.minimum((n[:,2]+n[:,3])[face[coast,2]],(n[:,2]+n[:,3])[face[coast,3]])
            for label,case in audit['cases'].items():
                frame=read_frame(folder,label,case['day'],water);actual=float(np.sum(np.minimum(frame['volume'],capacity[frame['cells']])));full=float(np.sum(frame['volume'][region[frame['cells']]]));levels=mesh.dry_levels();levels[frame['cells']]=frame['stage'];sample=template.copy();sample[:,[5,9,13]]=np.minimum(levels[sample[:,0].astype(np.int64)],spill)[:,None];_,geometry=wet_measure(sample,count);error=geometry['volume_m3']-actual;assert abs(error)<=max(1e-4,actual*1e-9)
                current_volume=np.zeros(count);current_volume[frame['cells']]=frame['volume'];component=connected_cells(state,current_volume,levels,anchor);wet_coast=face[coast[levels[face[coast,0]]>coast_lo+1e-9],0];connected_stock=float(np.sum(np.minimum(frame['volume'],capacity[frame['cells']])*component[frame['cells']]))
                report['cases'][label]=dict(day=int(case['day']),hour=float(frame['seconds']/3600),below_spill_inventory_m3=actual,anchor_connected_below_spill_inventory_m3=connected_stock,anchor_wet=bool(current_volume[anchor]>0),continuous_wet_surface_to_any_coast=bool(np.any(component[wet_coast])),full_region_inventory_m3=full,below_spill_geometry=geometry,geometry_inventory_difference_m3=error)
            with np.load(folder/'daily-summary.npz') as daily:lower=float(np.sum(np.minimum(daily['minimum_volume'],capacity))) if 'minimum_volume' in daily else None
            days=np.arange(water['evaluation_start_day'],water['days']);series=[]
            for day in days:
                frame=read_frame(folder,'normal',int(day),water);series.append(float(np.sum(np.minimum(frame['volume'],capacity[frame['cells']]))))
            at=int(np.argmin(series));upper=float(series[at]);assert lower is None or lower<=upper+max(1e-4,upper*1e-9);report['minimum_inventory']=dict(accepted_boundary_lower_bound_m3=lower,minimum_observed_noon_m3=upper,minimum_noon_day=int(days[at]),definition='lower is a pointwise-minimum envelope, upper is an actual simultaneous noon stock; bounds accepted-state minima only, not continuous time')
            np.savez_compressed(folder/'retention-depression-noon.npz',days=days,below_spill_inventory=np.array(series),region_cells=np.flatnonzero(region),capacity_m3=capacity[region],water_run_id=water['run_id'])
            source_dir=a.input/str(a.node);mask_path=source_dir/'refinement.npy'
            provenance_path=md/'evolve-info.json'
            levels_path=md/'refinement-levels.npy'
            if (mask_path.exists() or levels_path.exists()) and provenance_path.exists():
                provenance=json.loads(provenance_path.read_text(encoding='utf-8'))
                if any(hashlib.sha256((source_dir/name).read_bytes()).hexdigest()!=provenance[key] for name,key in (('initial.npz','initial_sha256'),('source.json','source_sha256'))):raise ValueError('初态或配置来源已改变，不能推断地形形成过程')
                hint=provenance.get('refinement_source',{})
                if hint.get('kind')=='quad_levels':
                    if hashlib.sha256(levels_path.read_bytes()).hexdigest()!=hint['sha256']:raise ValueError('源四边形档位已经改变，不能重建初态')
                    if not hasattr(study._core,'local_mesh_levels_model_id'):raise ValueError('只读量测需使用支持原分档网格的内核')
                    pilot=dict(levels=np.load(levels_path,allow_pickle=False))
                else:
                    if 'sha256' in hint and hashlib.sha256(mask_path.read_bytes()).hexdigest()!=hint['sha256']:raise ValueError('数值加密提示已经改变，不能重建初态')
                    pilot=dict(refine=np.load(mask_path,allow_pickle=False))
                source=json.loads((source_dir/'source.json').read_text(encoding='utf-8'));fields=dict(np.load(source_dir/'initial.npz'));raster=source['island_metadata']['raster'];initial_mesh=study._core.local_mesh_create(fields,pilot,source['strat_raw'][source['island']],source['island'],a.refinement,dict(res_m=raster['res_m'],x0_km=raster['origin_km'][0],y0_km=raster['origin_km'][1]));initial=initial_mesh.state();assert np.array_equal(initial['nodes'][:,:2],n[:,:2]) and np.array_equal(initial['triangles'][:,:3],tri[:,:3]);initial_depression=initial_mesh.depression_at(node);selected=region[owners];vertices=tri[selected,:3];weights=state['triangle_area'][selected];delta_rock=n[:,2]-initial['nodes'][:,2];delta_soil=n[:,3]-initial['nodes'][:,3]
                report['initial_geometry_comparison']=dict(initial_point_bed_m=float(initial_depression['bottom_m']),initial_escape_saddle_m=float(initial_depression['spill_level_m']),initial_point_below_escape_m=float(initial_depression['spill_level_m']-initial_depression['bottom_m']),point_rock_change_m=float(delta_rock[node]),point_loose_change_m=float(delta_soil[node]),fixed_normal_region_rock_change_m3=float(np.dot(weights,np.mean(delta_rock[vertices],axis=1))),fixed_normal_region_bulk_loose_change_m3=float(np.dot(weights,np.mean(delta_soil[vertices],axis=1))),definition='net R/S change in this final fixed geographic footprint; does not separate local fluvial/weathering/rock-failure causes')
    (folder/'retention-depression.json').write_text(json.dumps(report,indent=2),encoding='utf-8');print(json.dumps(report),flush=True)
if __name__=='__main__':main()
