"""从实测断面、相邻过水面和潭底三角形复算报告。需要 NumPy。"""
import hashlib
import json
from pathlib import Path

import numpy as np


HERE = Path(__file__).resolve().parent


def triangle_volume(beds, level, area):
    low, mid, high = np.sort(beds, axis=1).T
    vol = np.zeros(len(area))
    full = level >= high
    vol[full] = area[full] * (level[full] - beds[full].mean(axis=1))
    lower = (level > low) & (level < mid)
    vol[lower] = (area * (level-low)**3)[lower] / (3*(mid-low)*(high-low))[lower]
    upper = (level >= mid) & (level < high)
    dry_tip = high[upper]-level[upper]
    vol[upper] = area[upper] * (level[upper]-beds[upper].mean(axis=1)
                               +dry_tip**3/(3*(high[upper]-low[upper])*(high[upper]-mid[upper])))
    return vol


def deep_length(gates):
    start, end = gates[:, :2], gates[:, 2:4]
    z0, z1, ha, hb, wa, wb, flux = gates[:, 4:].T
    low, high = np.minimum(z0, z1), np.maximum(z0, z1)
    ceiling = np.minimum(ha, hb)-3.
    deep = (ceiling > low) & (wa > 0) & (wb > 0) & (abs(flux)>1e-10)
    frac = np.minimum(1., np.divide(np.maximum(0., ceiling-low), high-low,
                                    out=np.ones_like(low), where=high>low))
    across = np.where(z0<=z1, .5*frac, 1.-.5*frac)
    point = start + across[:, None]*(end-start)
    length = longest = 0.
    for i in range(1,len(deep)):
        length = length+np.linalg.norm(point[i]-point[i-1]) if deep[i] and deep[i-1] else 0.
        longest = max(longest,length)
    return longest


def transverse_widths(xy,bed,head,center,axis,stations,depth):
    along=(xy-center)@axis;across=(xy-center)@np.array([-axis[1],axis[0]])
    widths=[]
    for at in stations:
        idx=np.flatnonzero((along.min(axis=1)<at)&(at<along.max(axis=1)))
        wetted=[]
        for i in idx:
            ends=[]
            for a,b in ((0,1),(1,2),(2,0)):
                if (along[i,a]<=at<along[i,b]) or (along[i,b]<=at<along[i,a]):
                    t=(at-along[i,a])/(along[i,b]-along[i,a]);point=across[i,a]+t*(across[i,b]-across[i,a]);z=bed[i,a]+t*(bed[i,b]-bed[i,a]);ends.append((point,head[i]-depth-.01-z))
            if len(ends)!=2:continue
            (a,da),(b,db)=sorted(ends)
            if max(da,db)<=0:continue
            wet_a=a if da>=0 else a+(b-a)*(-da)/(db-da)
            wet_b=b if db>=0 else a+(b-a)*da/(da-db)
            wetted.append((wet_a,wet_b))
        left=0.;right=-np.inf;longest=0.
        for a,b in sorted(wetted):
            if a>right+1e-6:left,right=a,b
            else:right=max(right,b)
            longest=max(longest,right-left)
        widths.append(longest)
    return np.asarray(widths)


def verify_lake():
    lake=json.loads((HERE/'6320-lake.json').read_text(encoding='utf8'))
    with np.load(HERE/'6320-lake-geometry.npz') as data:
        for key,item in (lake['cases']|lake.get('retention_cases',{})).items():
            def f(k):return data[key+'_'+k]
            obs=item['report'];v=triangle_volume(f('bed'),f('head'),f('area'))
            np.testing.assert_allclose(v.sum(),obs['actual_stock_m3'],atol=1e-5)
            for d in (0.,1.,3.):
                widths=transverse_widths(f('xy'),f('bed'),f('head'),f('center'),f('axis'),f('station'),d);saved=obs['cuts'][str(d)]
                np.testing.assert_allclose([widths.max(),np.median(widths[f('middle')])],
                                           [saved['max_contiguous_cut_m'],saved['central_median_contiguous_m']],atol=1e-5)
                np.testing.assert_allclose(np.median(widths[f('wet_middle')]),saved['actual_waterbody_middle_median_m'],atol=1e-5)
            q=f('envelope_outflow_m3s');np.testing.assert_allclose([-q[q<0].sum(),q[q>0].sum()],[obs['incoming_m3s'],obs['outgoing_m3s']],atol=1e-9)
            if key in lake.get('retention_cases',{}):
                registered=item['registration'];upper=max(x['received_solid_m3yr'] for x in lake['fine_sediment_upper_bound']['routes'].values());np.testing.assert_allclose(registered['solid_import_m3'],registered['elapsed_sediment_years']*upper,atol=1e-6)
                b=item['water_budget'];assert abs(b['initial']+b['surface_in']+b['ground_in']+b['input']-b['evap']-b['seep']-b['surface_out']-b['ground_out']-b['final'])<1e-5
    b=lake['regional_water_ledger']['budget_m3']
    net=b['initial']+b['surface_in']+b['ground_in']+b['input']-b['evap']-b['seep']-b['surface_out']-b['ground_out']-b['final']
    assert abs(net)<1e-5


def verify_original_bed_paths():
    result=json.loads((HERE/'selected-tests.json').read_text(encoding='utf8'))['measured']
    with np.load(HERE/'triangle-witnesses.npz') as data:
        for key,item in result.items():
            for frac,route in item.get('transporting_branches',{}).get('all_transport_lanes',{}).items():
                prefix=key+'_branch_'+frac;line=data[prefix+'_line'];xy=data[prefix+'_xy'];bed=data[prefix+'_bed'];head=data[prefix+'_head']
                if not len(line):assert route['span_lower_bound_m']==0.;continue
                np.testing.assert_allclose(line[:-1,1],line[1:,0],atol=1e-7,rtol=0.);ep=[line[0,0],line[-1,1]];np.testing.assert_allclose(ep,route['endpoints'],atol=1e-7,rtol=0.);np.testing.assert_allclose(np.linalg.norm(ep[1]-ep[0]),route['span_lower_bound_m'],atol=1e-7)
                assert route['weakest_connection_to_registered_cut_m3s']>=route['minimum_connection_m3s']-1e-9
                basis=np.stack([xy[:,1]-xy[:,0],xy[:,2]-xy[:,0]],axis=2)
                for x in (line[:,0],line[:,1]):
                    b=np.linalg.solve(basis,(x-xy[:,0])[:,:,None])[:,:,0];w=np.c_[1-b.sum(axis=1),b];assert w.min()>-2e-7 and np.all(head-(bed*w).sum(axis=1)>3.-1e-8)
            proof=item.get('original_triangle_proof')
            if not proof:continue
            def values(field):return data[key+'_'+field]
            xy=values('triangle_xy');z=values('triangle_bed');h=values('head');segments=values('chords');gates=values('gate_xy');widths=values('gate_width');assert len(segments)==proof['number_of_original_triangles']
            if not len(segments):assert proof['certified_horizontal_lower_bound_m']==0.;continue
            np.testing.assert_allclose(segments[:-1,1],segments[1:,0],atol=1e-7,rtol=0.);np.testing.assert_allclose([segments[0,0],segments[-1,1]],gates[[0,-1]],atol=1e-7,rtol=0.)
            horizontal=np.linalg.norm(np.diff(gates,axis=0),axis=1).sum();walked=np.linalg.norm(segments[:,1]-segments[:,0],axis=1).sum();np.testing.assert_allclose([horizontal,walked],[proof['certified_horizontal_lower_bound_m'],proof['constructed_deep_path_m']],atol=1e-6);assert walked+1e-6>=horizontal and np.all(widths>0.)
            basis=np.stack([xy[:,1]-xy[:,0],xy[:,2]-xy[:,0]],axis=2)
            for endpoint in (segments[:,0],segments[:,1]):
                bc=np.linalg.solve(basis,(endpoint-xy[:,0])[:,:,None])[:,:,0];w=np.c_[1-bc.sum(axis=1),bc];assert w.min()>-2e-7;assert np.all(h-(w*z).sum(axis=1)>3.-1e-8)
    return len(result)


def verify_nearby_basin():
    facts=json.loads((HERE/'6068-nearby-hollow.json').read_text(encoding='utf8'));assert facts['coordinate_xz']==[24834.375,-32421.875]
    with np.load(HERE/'6068-nearby-hollow.npz') as pack:
        for key,r in facts['cases'].items():
            if r['actual_stock_m3']==0:continue
            def f(k):return pack[key+'_'+k]
            np.testing.assert_allclose(triangle_volume(f('bed'),f('head'),f('area')).sum(),r['actual_stock_m3'],atol=1e-5)
            for threshold in (0.,1.,3.):
                widths=transverse_widths(f('xy'),f('bed'),f('head'),f('center'),f('axis'),f('station'),threshold);np.testing.assert_allclose(widths.max(),r['cuts'][str(threshold)]['max_contiguous_cut_m'],atol=1e-5)
            np.testing.assert_allclose(np.max(f('head')[:,None]-f('bed')),r['deepest_m'],atol=1e-7)
    map_key=json.loads((HERE/'6068-valley-map.json').read_text(encoding='utf8'));assert hashlib.sha256((HERE/'6068-valley-map.png').read_bytes()).hexdigest()==map_key['png_sha256'];rain=facts['cases']['stable-storm-hydraulic-end_chronological_opening'];np.testing.assert_allclose(rain['actual_stock_m3'],map_key['larger_pool']['below_sill_m3'],atol=1e-6)
    region=facts.get('regional_water_budget')
    if region:
        b=region['budget_m3'];assert abs(b['initial']+b['surface_in']+b['ground_in']+b['input']-b['evap']-b['seep']-b['surface_out']-b['ground_out']-b['final'])<1e-5
    for path in HERE.glob('*-pool-calendar.json'):
        report=json.loads(path.read_text(encoding='utf8'))
        with np.load(path.with_suffix('.npz')) as n:daily=n['daily']
        assert np.array_equal(daily[:,0],np.arange(1008,2016));assert np.all(daily[:,2]<=daily[:,1]+1e-6);np.testing.assert_allclose([daily[:,1].min(),np.median(daily[:,1]),daily[:,1].max()],[report['min_retained_m3'],report['median_retained_m3'],report['max_retained_m3']],atol=1e-7);assert int(daily[:,3].sum())==report['days_with_positive_discharge_connection_in_studied_reach']
    for path in HERE.glob('moving-dry-*.json'):
        data=json.loads(path.read_text(encoding='utf8'));budget=data['solid_ledger'];assert abs(budget['gravel_residual_m3'])<1e-5 and abs(budget['external_residual_m3'])<1e-5
        np.testing.assert_allclose(budget['elapsed_days'],data['clock']-85.3125,atol=1e-8);assert data['larger_single_body']['actual_stock_m3']<=data['fixed_locations']['larger_nearby']['retained_m3']+1e-5


def verify_wet_extreme():
    source=json.loads((HERE/'4398-wet-control.json').read_text(encoding='utf8'));assert source['registration']['node']==4398
    cases={'registered':source['current_fixed_anchor']}
    if 'secondary_island_search' in source and 'observed_single_waterbody' in source['secondary_island_search']:cases['secondary']=source['secondary_island_search']['observed_single_waterbody']
    for key,c in source.get('local_domain_crosschecks',{}).items():
        if 'lake' in c:cases[c.get('geometry_key',key)]=c['lake'];assert c['domain']['modeled_area_km2']<=c['domain']['full_domain_area_km2'] and c['domain']['minimum_divide_freeboard_m']>=-1.1e-7
    with np.load(HERE/'4398-wet-control-geometry.npz') as pack:
        for key,report in cases.items():
            if not report['actual_stock_m3']:continue
            def f(k):return pack[key+'_'+k]
            np.testing.assert_allclose(triangle_volume(f('bed'),f('head'),f('area')).sum(),report['actual_stock_m3'],atol=1e-5)
            for depth in (0.,1.,3.):
                widths=transverse_widths(f('xy'),f('bed'),f('head'),f('center'),f('axis'),f('station'),depth);np.testing.assert_allclose(widths.max(),report['cuts'][str(depth)]['max_contiguous_cut_m'],atol=1e-5)
    b=source['clock']['region_budget_m3'];assert abs(b['initial']+b['surface_in']+b['ground_in']+b['input']-b['evap']-b['seep']-b['surface_out']-b['ground_out']-b['final'])<1e-4


def main():
    facts = json.loads((HERE/'observations.json').read_text(encoding='utf8'))
    assert {name+'_'+phase for name in ('wider','deep') for phase in ('normal','dry','opening')} <= set(facts['surveys'])
    assert {'opening_storm_opening','finer_storm_opening','after_storm_normal','after_storm_dry','same_final_bed_opening','same_final_bed_normal','same_final_bed_dry','selected_normal_normal','moving_321_dry','moving_1045_dry','preseason_opening'}<=set(facts['surveys'])
    assert {'opening_storm_opening','same_final_bed_opening','same_final_bed_normal','selected_normal_normal','moving_1045_dry'}<=set(facts['graphics'])
    with np.load(HERE/'6068-surveys.npz') as data:
        for case, observation in facts['surveys'].items():
            def field(name): return data[case+'_'+name]
            x0,x1,z0,z1,h,wet,connected = field('section').T
            low, high = np.minimum(z0,z1),np.maximum(z0,z1)
            fraction = np.clip(np.divide(h-low,high-low,out=(h>low).astype(float),where=high>low),0.,1.)
            width = ((x1-x0)*fraction*(wet>0)).sum()
            depth = np.maximum(0.,(h-low)*(wet>0)).max()
            np.testing.assert_allclose([width,depth,field('cut_flow').sum(),deep_length(field('gates'))],
                                       [observation['width_sum_m'],observation['section_max_m'],observation['q_m3s'],
                                        observation['strict_length_gt3_m']],atol=1e-7,rtol=1e-10)
            if 'largest_contiguous_main_water_width_m' in observation:
                good=(wet>0)&(connected>0)&(fraction>0);starts=np.where(z0>z1,x1-(x1-x0)*fraction,x0)[good];ends=np.where(z1>z0,x0+(x1-x0)*fraction,x1)[good];chain=[]
                for left,right in sorted(zip(starts,ends)):
                    if chain and left<=chain[-1][1]+1e-7:chain[-1]=(chain[-1][0],max(chain[-1][1],right))
                    else:chain.append((left,right))
                np.testing.assert_allclose(max((b-a for a,b in chain),default=0.),observation['largest_contiguous_main_water_width_m'],atol=1e-7)
            if 'pond' not in observation: continue
            pool = observation['pond'];tri = field('pond_triangles');level = np.minimum(tri[:,3],pool['sill_m'])
            volume = triangle_volume(tri[:,:3],level,tri[:,5])*(tri[:,4]>0)
            np.testing.assert_allclose([volume.sum(),volume @ tri[:,6]],[pool['below_sill_m3'],pool['connected_volume_m3']],atol=1e-6)
            flux=field('pond_envelope_outflow')
            if case.startswith(('wider_','deep_')): assert flux[flux>0].sum()>0 and -flux[flux<0].sum()>0
    for name in ('normal','opening'):
        image=HERE/('6068-'+name+'.png');meta=facts['graphics']['wider_'+name]
        assert hashlib.sha256(image.read_bytes()).hexdigest()==meta['source_image_sha256']
        assert meta['missing_in_view']==0 and meta['maximum_readback_error_m']<.001
    for key in ('stable-wide-six_opening','stable-wide-six_normal','opening_storm_opening','chosen_flow_normal','after_storm_normal','same_final_bed_opening','same_final_bed_normal','selected_normal_normal','moving_1045_dry'):
        if key not in facts['graphics']:continue
        meta=facts['graphics'][key];assert hashlib.sha256((HERE/(key+'.png')).read_bytes()).hexdigest()==meta['source_image_sha256']
        assert meta['missing_in_view']==0 and meta['maximum_readback_error_m']<.001 and any(p['water_verified_pixels']>0 for p in meta['verified_patches'])
    assert len(facts['registrations'])==5
    verify_lake();verify_nearby_basin();verify_wet_extreme()
    count=verify_original_bed_paths();print(f"已复算 6068 的 {len(facts['surveys'])} 个同谷状态、原镜头及两次动床枯水、{count} 份河谷观测中的深水路径、6320 的三档湖盆和两档细泥实体回填，以及 4398 湿润对照。")


if __name__=='__main__': main()
