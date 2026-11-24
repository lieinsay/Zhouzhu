"""Independently reconstruct drainage areas, distinct tributaries, native deep paths and drought stocks."""
import json,hashlib,zipfile,importlib.util
from pathlib import Path
import numpy as np
from collections import deque

HERE=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('previous_triangle_check',HERE.parent/'20261124-deep-channel/verify.py')
checked=importlib.util.module_from_spec(spec);spec.loader.exec_module(checked)

def volume(beds,stage,area):
    # Clip in a reference triangle and integrate the linear depth with triangle fans.
    total=0.
    uv=np.array([[0.,0.],[1.,0.],[0.,1.]])
    for z,h,A in zip(beds,stage,area):
        poly=[]
        for i,j in ((0,1),(1,2),(2,0)):
            a,b=h-z[i],h-z[j]
            if a>0:poly.append([*uv[i],a])
            if (a>0)!=(b>0):poly.append([*(uv[i]+a/(a-b)*(uv[j]-uv[i])),0.])
        if len(poly)<3:continue
        p=np.asarray(poly);first=p[0]
        for a,b in zip(p[1:-1],p[2:]):
            e=a-first;f=b-first
            total+=A*abs(e[0]*f[1]-e[1]*f[0])*(first[2]+a[2]+b[2])/3
    return total

def main():
    data=json.loads((HERE/'observations.json').read_text(encoding='utf8'))
    expected={'playable_clock','playable_drought_month','shared_drought_basin','actual_coupled_opening','opening_handover'}
    assert expected.issubset(data),sorted(expected-set(data))
    assert set(map(int,data['input_receipts']))=={6068,6067,6070,6062,6320}
    assert {'linked','control','coherent','marker'}.issubset(data['matched_existing_mountain_lake'])
    with np.load(HERE/'geometry.npz') as f:
        for label,item in data['drainage'].items():
            if 'graph_key' in item:
                k=item['graph_key'];area=f[k+'_a'].copy();delta=f[k+'_rcv'];recv=np.where(delta!=0,np.arange(len(area))+delta,-1)
                indegree=np.bincount(recv[recv>=0],minlength=len(area));todo=deque(np.flatnonzero(indegree==0));visits=0
                while todo:
                    i=todo.popleft();visits+=1
                    j=recv[i]
                    if j<0:continue
                    area[j]+=area[i];indegree[j]-=1
                    if not indegree[j]:todo.append(j)
                assert visits==len(area)
                roots=np.flatnonzero(recv<0);ranking=roots[np.argsort(-area[roots])];np.testing.assert_allclose(item['outlet_top5_km2'],area[ranking[:5]]*1e-6,atol=1e-6)
                np.testing.assert_allclose(item['island_km2'],area[roots].sum()*1e-6,atol=1e-6)
                if item['gauge_node'] is not None:np.testing.assert_allclose(item['fixed_area_km2'],area[item['gauge_node']]*1e-6,atol=1e-6)
                main=f[k+'_main'];assert main[0]==ranking[0];np.testing.assert_array_equal(recv[main[1:]],main[:-1])
                maximum=np.zeros(len(area));valid=recv>=0;np.maximum.at(maximum,recv[valid],area[valid]);np.testing.assert_allclose(area[main[1:]],maximum[main[:-1]],atol=1e-5)
                on=np.zeros(len(recv),bool);on[main]=True
                incoming=np.flatnonzero((recv>=0)&on[np.maximum(0,recv)]&~on)
                for limit,count in item['largest']['independent_tributaries_at_area_km2'].items():assert count==int((area[incoming]>=float(limit)*1e6).sum())
            if 'solid' in item:
                l=item['solid'];e=l['fluvial']+l['weather']+l['failed']-l['bed_out']-l['fines_out']-l['dissolved']-(l['soil1']-l['soil0'])
                np.testing.assert_allclose(e,l['residual'],atol=1e-4);assert abs(e)<1e-8*max(1.,l['bed_out']+l['fines_out']+l['dissolved'])
                if 'structural_fraction' in l:assert l['structural_fraction']==1.
        def deep(key,m):
            a=lambda name:f[key+'_'+name]
            checked.witnesses(a('triangle_xy'),a('triangle_bed'),a('head'),a('chords'),a('gate_xy'),a('gate_width'),m['certified_horizontal_lower_bound_m'],m['constructed_deep_path_m'])
        for key,mouth in data['actual_mouths'].items():
            if 'actual_dominant_trunk' in mouth:deep(key,mouth['actual_dominant_trunk']['witness'])
        for item in data['water'].values():
            if 'native_witness' in item:deep(item['witness_key'],item['native_witness'])
            if item.get('above_spill',{}).get('gauged'):deep(item['witness_key']+'_open',item['above_spill']['witness'])
            if not item.get('connection_proof'):continue
            array=lambda name:f[item['witness_key']+'_connection_'+name];p=np.arange(int(array('triangle_count')[0]))
            def root(a):
                while p[a]!=a:p[a]=p[p[a]];a=p[a]
                return a
            for a,b in array('triangle_pairs')[array('edge_head')>array('edge_bed')+1e-8]:p[root(a)]=root(b)
            waterway={root(i) for i in array('gauge_tri')}
            for name,report in item['anchored_connectivity'].items():
                q=lambda tag:array(name+'_'+tag);np.testing.assert_allclose(volume(q('bed'),q('head'),q('area')),report['retained_m3'],rtol=1e-9,atol=1e-5)
                assert bool(waterway.intersection(root(i) for i in q('tri')))==report['surface_connected']
        for path,rec in data['calendars'].items():
            if rec['days']!=2016:continue
            a=f['clock_'+path.replace('/','_')];np.testing.assert_array_equal(a[:,0],np.arange(2016));start=1008;q=abs(a[start:,1]);med=start+int(np.argmin(abs(q-np.median(q))));dry=start+int(np.argmin(np.convolve(q,np.ones(30)/30,'valid')))+15
            assert med==rec['selected']['normal']['day'] and dry==rec['selected']['dry']['day']
        if 'playable_clock' in data:
            rec=data['playable_clock'];a=f['playable_clock'];np.testing.assert_array_equal(a[:,0],np.arange(85,421));q=abs(a[:,1]);middle=int(a[np.argmin(abs(q-np.median(q))),0]);dry=int(a[np.argmin(np.convolve(q,np.ones(30)/30,'valid'))+15,0]);assert middle==rec['selected']['normal']['day'] and dry==rec['selected']['dry']['day']
            wet=data['playable_drought_month'];assert wet['first_day']==dry-15 and wet['last_day']==dry+14
            np.testing.assert_array_equal([s['day'] for s in wet['days']],np.arange(dry-15,dry+15))
            np.testing.assert_allclose([r['q'] for r in wet['days']],a[(a[:,0]>=dry-15)&(a[:,0]<dry+15),1],atol=1e-8)
            for name,expected in wet['summary'].items():
                obs=[r['ponds'][name] for r in wet['days']];vol=[v['retained_m3'] for v in obs];assert sum(x>0 for x in vol)==expected['retained_days']
                np.testing.assert_allclose([min(vol),max(vol)],expected['storage_range_m3'])
                assert sum(bool(v['surface_connected']) for v in obs)==expected['days_with_joined_surface']
                assert sum(v['point_wet'] for v in obs)==expected['days_with_wet_anchor']
                assert sum(v['point_surface_to_gauge'] for v in obs)==expected['days_with_surface_from_exact_point']
                assert sum(any(q['bottleneck_m3s']>1e-9 for q in v['directed_exchange'].values()) for v in obs)==expected['days_with_flow']
            common=data['shared_drought_basin'];assert common['shared_days']==sum(p['shared_body'] for p in common['days']);assert len(common['days'])==30
            for row,p in zip(wet['days'],common['days']):
                assert row['day']==p['day'] and p['additional_disconnected_portions_m3']>=-1e-5
                if p['shared_body']:np.testing.assert_allclose([row['ponds'][n]['retained_m3'] for n in ('front','nearby')],p['point_connected_body_m3'],rtol=1e-9,atol=1e-5)
            prefix='6068/marker/weather/6068/'+data['registration']['playable_opening_source']+'/native-85.3125/first-playable-year/'
            assert data['water'][prefix+'normal-acceptance.json']['day']==middle
            assert data['water'][prefix+'dry-acceptance.json']['day']==dry
            assert data['water'][prefix+'dry-acceptance.json']['connection_proof']
            h=data['opening_handover'];np.testing.assert_allclose(h['physical_initial_m3'],h['new_bed_total_m3'],rtol=1e-12,atol=1e-5)
            budget=data['playable_water_budget'];np.testing.assert_allclose(budget['first'],h['new_bed_total_m3'],rtol=1e-12,atol=1e-5)
            assert budget['continuity_error']<1e-5 and abs(budget['residual'])<1e-8*max(1.,budget['input'])
        if 'actual_coupled_opening' in data:
            r=data['actual_coupled_opening'];a=f['opening_transfers'];np.testing.assert_allclose(a[:,1].sum(),85.3125*86400,atol=1e-5);np.testing.assert_allclose(a[-1,0],85.3125)
            event_days={v['end_day'] for v in r['gravity_events']};assert event_days==set(a[a[:,2]>.200001,0]);assert abs(r['sediment_residual_m3'])<1e-4 and abs(r['outer_residual_m3'])<1e-5
            for v in r['gravity_events']:
                assert 0<v['bracket_seconds']<=60.000001 and v['preexisting_repose_m']>.2 and max(v['hydraulically_induced_m'],v['transport_bed_change_m'])<=.200001
            np.testing.assert_allclose(a[:,3:5].sum(0),[r['sediment_in_m3'],r['sediment_out_m3']],atol=1e-6)
    source=json.loads((HERE/'replay-manifest.json').read_text(encoding='utf8'))
    with zipfile.ZipFile(HERE/'replay.zip') as z:
        assert set(z.namelist())==set(source['files'])
        for k,h in source['files'].items():assert hashlib.sha256(z.read(k)).hexdigest()==h
    print(len(data['drainage']),'terrain audits;',len(data['water']),'water observations checked.')
if __name__=='__main__':main()
