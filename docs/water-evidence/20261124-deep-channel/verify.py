"""Recompute proven depths and lengths from exported triangles, independently of the generator."""
import hashlib
import json
from pathlib import Path
import zipfile
import numpy as np

HERE=Path(__file__).resolve().parent

def sum_spans(spans):
    merged=[]
    for a,b in sorted(spans):
        if b<=a+1e-10:continue
        if merged and a<=merged[-1][1]+1e-7:merged[-1][1]=max(b,merged[-1][1])
        else:merged.append([a,b])
    return max((b-a for a,b in merged),default=0.)

def fixed_extent(path,xy,bed,head,wet):
    e1=xy[:,1]-xy[:,0];e2=xy[:,2]-xy[:,0];det=e1[:,0]*e2[:,1]-e1[:,1]*e2[:,0];sign=np.sign(det);delta_z=bed[:,1:]-bed[:,:1];gradient=np.linalg.solve(np.stack((e1,e2),axis=1),delta_z[:,:,None])[:,:,0];spans=[];distance=0.
    for a,b in zip(path,path[1:]):
        length=np.linalg.norm(b-a)
        if length<1e-9:continue
        begin=[];finish=[]
        for j in range(3):
            edge=xy[:,(j+1)%3]-xy[:,j];a0=a-xy[:,j];b0=b-xy[:,j];begin.append(sign*(edge[:,0]*a0[:,1]-edge[:,1]*a0[:,0])+1e-10*abs(det));finish.append(sign*(edge[:,0]*b0[:,1]-edge[:,1]*b0[:,0])+1e-10*abs(det))
        begin.append(head-3.-bed[:,0]-((a-xy[:,0])*gradient).sum(1));finish.append(head-3.-bed[:,0]-((b-xy[:,0])*gradient).sum(1));left=np.zeros(len(xy));right=np.ones(len(xy));ok=wet.copy()
        for u,v in zip(begin,finish):
            change=v-u;small=abs(change)<1e-13;ok&=~(small&(u<=0));cross=np.divide(-u,change,out=np.zeros_like(u),where=~small);left=np.where(change>1e-13,np.maximum(left,cross),left);right=np.where(change<-1e-13,np.minimum(right,cross),right)
        good=ok&(right>left);spans.extend(zip(distance+left[good]*length,distance+right[good]*length));distance+=length
    return sum_spans(spans)

def witnesses(tri,z,h,segments,gates,width,claimed,walked,endpoint_span=False):
    if not len(segments):assert claimed==walked==0.;return
    assert len(gates)>1
    if width is not None:assert np.all(width>0.)
    np.testing.assert_allclose(segments[:-1,1],segments[1:,0],rtol=0.,atol=1e-7);np.testing.assert_allclose([segments[0,0],segments[-1,1]],gates[[0,-1]],rtol=0.,atol=1e-7)
    actual=np.linalg.norm(segments[:,1]-segments[:,0],axis=1).sum();lower=np.linalg.norm(gates[-1]-gates[0]) if endpoint_span else np.linalg.norm(np.diff(gates,axis=0),axis=1).sum();np.testing.assert_allclose([lower,actual],[claimed,walked],atol=1e-6);assert actual+1e-6>=lower
    basis=np.stack([tri[:,1]-tri[:,0],tri[:,2]-tri[:,0]],axis=2)
    for points in (segments[:,0],segments[:,1]):
        coords=np.linalg.solve(basis,(points-tri[:,0])[:,:,None])[:,:,0];w=np.c_[1.-coords.sum(1),coords];assert w.min()>-2e-7 and np.all(h-(z*w).sum(1)>3.-1e-8)

def main():
    data=json.loads((HERE/'observations.json').read_text(encoding='utf8'));cases=data['cases'];nodes=(6068,6067,6070,6062,6320);assert {s['island'] for s in data['registration']['sites']}==set(nodes)
    with np.load(HERE/'geometry.npz') as geom:
        for key,case in cases.items():
            source=lambda name:geom[key+'__'+name];m=case['main'];witnesses(source('triangle_xy'),source('triangle_bed'),source('head'),source('chords'),source('gate_xy'),source('gate_width'),m['certified_horizontal_lower_bound_m'],m['constructed_deep_path_m'])
            if 'fixed_carrying_lanes' in case:
                look=case['fixed_carrying_lanes'];minimum=abs(look['flow_m3s'])*look['minimum_whole_interface_share']
                for limit,row in look['rows'].items():
                    f=lambda name:source('band_w'+f'{float(limit):g}'+'_'+name);width=f('gate_width');witnesses(f('xy'),f('bed'),f('head'),f('path'),f('gate_xy'),width,row['span_m'],row['actual_path_m'],True);assert not len(width) or (width.min()>=float(limit)-1e-8 and row['min_connection_m3s']>=minimum-1e-8)
            if 'fixed_location' in case:
                path=geom[case['fixed_reference_name']+'_path'];span=fixed_extent(path,source('local_triangle_xy'),source('local_triangle_bed'),source('local_cell_stage'),source('local_cell_wet'));np.testing.assert_allclose(span,case['fixed_location']['fixed_continuous_m'],rtol=0.,atol=1e-5)
            if 'second_fixed_site' in case:
                path=geom['player_original_path'];span=fixed_extent(path,source('near_triangle_xy'),source('near_triangle_bed'),source('near_cell_stage'),source('near_cell_wet'));np.testing.assert_allclose(span,case['second_fixed_site']['fixed_continuous_m'],rtol=0.,atol=1e-5)
            for number,group in enumerate(case.get('fixed_flow_sections',{}).get('groups',[])):
                edges=source('cut_edges_'+str(number))
                for station,lower,upper in group['slices']:
                    selected=edges[edges[:,0]==station];whole=selected[:,3]!=0
                    assert len(selected)==len(np.unique(selected[:,1]))
                    carried=selected[whole,2].sum();pieces=selected[~whole,2]
                    np.testing.assert_allclose([carried+pieces[pieces<0].sum(),carried+pieces[pieces>0].sum()],[lower,upper],atol=1e-9)
            if 'water_above_escape' in case:
                info=case['water_above_escape'];a=source('escape_faces');wet=a[:,1]>0
                depth=np.where(wet,np.maximum(0.,a[:,2]-a[:,3]),0.);extra=np.where(wet,np.maximum(0.,a[:,2]-a[:,4]),0.)
                np.testing.assert_allclose(np.c_[depth,extra],a[:,5:7],atol=1e-8)
                assert info['actual_deep_interfaces']==int((depth>3.).sum()) and info['above_escape_deep_interfaces']==int((extra>3.).sum())
                np.testing.assert_allclose(info['maximum_depth_above_escape_m'],extra.max(),atol=1e-8)
            if 'player_distance' in case:
                limits=case['player_distance'];centre=np.array(limits['player_xz']);j=source('spawn_joins')
                line=source('spawn_lines');owners=source('spawn_piece_join')
                tri=source('spawn_xy');z=source('spawn_bed');h=source('spawn_height')
                for i,row in enumerate(j):
                    ii=owners==i;points=line[ii];gates=points[[0,-1],[0,1]]
                    walked=np.linalg.norm(points[:,1]-points[:,0],axis=1).sum()
                    witnesses(tri[ii],z[ii],h[ii],points,gates,None,row[2],walked,True)
                    np.testing.assert_allclose(np.linalg.norm(points-centre,axis=2).max(),row[3],atol=1e-6)
                for radius,claim in limits['main_length_wholly_inside_radius_m'].items():
                    previous=-1;running=maximum=0.
                    for start,end,segment,r in j:
                        if start!=previous:running=0.
                        running=running+segment if r<=float(radius) else 0.
                        previous=end;maximum=max(maximum,running)
                    np.testing.assert_allclose(maximum,claim,atol=1e-5)
            ledger=case.get('solid_budget',{});
            for name in ('gravel_residual','solid_residual_m3','gravel_residual_m3','sediment_residual_m3','outer_residual_m3','external_residual_m3','external_source_residual_m3'):
                if name in ledger:assert abs(ledger[name])<1e-5,(key,name,ledger[name])
        for node in nodes:
            stock=[cases[f'{node}-{mode}']['solid_budget']['gravel_in'] for mode in ('section_mean','mixed_strips','stream_tubes')];np.testing.assert_allclose(stock,stock[0],rtol=1e-10,atol=1e-6)
        for mode,trace in data['forming_days'].items():
            a=geom['sediment_days_'+mode];np.testing.assert_allclose(a[:,0],np.arange(1,1009),rtol=0,atol=1e-6)
            on=a[:,8]>=trace['length_ruler_m'];expected=np.zeros(len(a),bool)
            for start,stop in trace['runs_of_days']:expected[start-1:stop]=True
            np.testing.assert_array_equal(on,expected);assert trace['equal_final_bed'] and int(on.sum())==trace['days_with_geometric_20m_storage']
            ledger=cases['6068-'+mode]['solid_budget'];np.testing.assert_allclose(a[:,2:4].sum(axis=0),[ledger['gravel_in'],ledger['gravel_out']],rtol=1e-10,atol=1e-6)
        assert set(data['flood_experiments'])=={'true-control','true-tubes','registered-counterfactual'}
        for key,item in data['flood_experiments'].items():
            a=geom['flood_'+key];np.testing.assert_allclose(a[:,1].sum(),.3125*86400.,atol=1e-5);np.testing.assert_allclose(a[-1,0],85.3125);assert (a[:,3]<=a[:,6]+1e-7).all() and (a[:,6]<=a[:,5]+1e-7).all();assert abs(item['sediment_residual_m3'])<1e-5 and abs(item['outer_residual_m3'])<1e-5
        hydro=geom['candidate_hydrograph'];np.testing.assert_array_equal(hydro[:,0],np.arange(2016));q=abs(hydro[1008:,1]);p50=np.median(q);day=1008+int(np.argmin(abs(q-p50)));matched=cases['6068-registered-own-median'];assert matched['day']==day;np.testing.assert_allclose(hydro[day,1],matched['discharge_m3s'],atol=1e-8);band=data['flow_seasons']['6068-candidate'];assert band['days_in_ordinary_band']==int((abs(q/p50-1)<=.05).sum())
        for name,band_key in (('candidate','6068-candidate'),('retained','6068')):
            sample=data['ordinary_days_proved'][name];rows=sample['days'];season=data['flow_seasons'][band_key];dates={r['day'] for r in season['rows'] if r['ordinary']};assert {r['day'] for r in rows}==dates and len(rows)==len(dates)
            for row in rows:
                f=lambda k:geom['season_'+name+'_d'+str(row['day'])+'_'+k]
                witnesses(f('triangle_xy'),f('triangle_bed'),f('head'),f('chords'),f('gate_xy'),f('gate_width'),row['main'],row['walked'])
            np.testing.assert_allclose(sample['range_m'],[min(r['main'] for r in rows),max(r['main'] for r in rows)],atol=1e-7)
    manifest=json.loads((HERE/'source-manifest.json').read_text(encoding='utf8'))
    with zipfile.ZipFile(HERE/'experiment-code.zip') as code:
        assert code.testzip() is None and set(code.namelist())==set(manifest['new_drivers'])
        for path,sha in manifest['new_drivers'].items():assert hashlib.sha256(code.read(path)).hexdigest()==sha
    print(f'已复算 {len(cases)} 个状态的深水路径、固定地点过流、五个流域的同量来沙、逐日河床、三次二维过洪及六年的平水选日。')
if __name__=='__main__':main()
