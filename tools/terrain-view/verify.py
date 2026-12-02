"""从正在运行的地形台读取真实网格，并独立核对测点、剖面、切面和有限覆土。"""
import argparse
import gzip
import hashlib
import json
import math
from pathlib import Path
import struct
import urllib.error
import urllib.parse
import urllib.request

import numpy as np

from serve import ROOT,DEFAULT


def verify(host):
    http=urllib.request.build_opener(urllib.request.ProxyHandler({}))
    selection=dict(source=DEFAULT,node=6068,island=1)
    def fetch(path,query,binary=False):
        url=host+'/api/'+path+'?'+urllib.parse.urlencode(query)
        with http.open(urllib.request.Request(url,headers={'Accept-Encoding':'gzip'}),timeout=90) as response:
            raw=response.read()
            if response.headers.get('Content-Encoding')=='gzip': raw=gzip.decompress(raw)
        return raw if binary else json.loads(raw)
    def call(path,**kwargs):
        return fetch(path,dict(selection,**kwargs),path=='mesh')
    catalog=fetch('catalog',{})
    assert catalog['service']=='zhouzhu-terrain'
    scene=call('scene')
    stations={s['id']:s for s in scene['stations']}
    assert {'corner','mantle','blind-cover','rock','shore','outlet','depression','island'}<=stations.keys()
    folder=ROOT/'game/planet/terrain-sample-v3/groups/6068/watershed'
    with (folder/'bed-1.bin').open('rb') as f:
        assert hashlib.file_digest(f,'sha256').hexdigest()==scene['sha256']
    assert not call('probe',x=0,z=0)['inside']
    measurements={}
    for ident in ('corner','mantle','blind-cover','rock','shore','depression'):
        st=stations[ident]; x,z=st['x'],st['z']; level=scene['level']
        args=dict(mode='detail',x=x,z=z,span=st['span'],level=level)
        data=call('mesh',**args);magic,size=struct.unpack_from('<4sI',data)
        assert magic==b'ZTV1'
        meta=json.loads(data[8:8+size]);offset=8+(size+3)//4*4
        assert meta['source']==scene['sha256'] and meta['stride']==7 and not meta['overview']
        n=meta['vertices'];v=np.frombuffer(data,dtype='<f4',count=n*7,offset=offset).reshape(-1,7).astype(float)
        t=np.frombuffer(data,dtype='<u4',offset=offset+28*n).reshape(-1,3)
        assert len(t)==meta['triangles']==36*meta['parents'] and n==28*meta['parents']
        q=v[t]; a,b,c=q.transpose(1,0,2)
        area=.5*np.abs((b[:,0]-a[:,0])*(c[:,1]-a[:,1])-(c[:,0]-a[:,0])*(b[:,1]-a[:,1]))
        assert np.min(v[:,2]+v[:,3]-v[:,4])>=-.0005
        # Equal-area source microtriangles close the stock independently of
        # float32 world-coordinate rounding on the displayed mesh.
        parent_area=area.reshape(-1,36).sum(axis=1)
        error=(q[:,:,3].mean(axis=1).reshape(-1,36).mean(axis=1)*parent_area)
        assert np.abs(error).max()<2e-4 and meta['max_volume_error']<1e-7
        checks=[]
        for trial in (False,True):
            depths=-(q[:,:,6]+(q[:,:,3] if trial else 0.))
            fraction,mean=wet_triangle(depths)
            measured=[float(fraction@area),float(mean@area)]
            expected=meta['trial_slice' if trial else 'reference_slice']
            np.testing.assert_allclose(measured,expected,atol=.06,rtol=5e-5)
            checks.append(expected)
        largest=0.
        for tri in q[np.linspace(0,len(q)-1,19,dtype=int)]:
            centroid=tri.mean(axis=0);px,pz=centroid[:2]+np.array(meta['origin'])[[0,2]]
            probe=call('probe',x=px,z=pz)
            assert probe['inside']
            largest=max(largest,abs(probe['trial']-(centroid[2]+centroid[3]+meta['origin'][1])))
        assert largest<.002,largest
        section=call('section',line=';'.join(','.join(map(str,p)) for p in st['line']),count=101)
        for i,p in enumerate((st['line'][0],st['line'][-1])):
            probe=call('probe',x=p[0],z=p[1]);pt=section['samples'][0 if i==0 else -1]
            np.testing.assert_allclose(pt,[probe['reference'],probe['trial'],probe['rock'],probe['delta']],atol=1e-9,rtol=0)
        outlet=call('outlet',x=x,z=z,span=200)
        if 'measured_departure_m' in st:
            probe=call('probe',x=x,z=z)
            assert abs(st['trial_departure_m']-probe['delta'])<1e-8
        if ident=='blind-cover':
            assert (math.floor((x+1e-7)/100)+2*math.floor((z+1e-7)/100))%5==0
        if ident=='depression':
            assert outlet['reference_depth']>.5 and abs(outlet['reference']-outlet['trial'])<.001
        measurements[ident]=dict(parents=meta['parents'],triangles=len(t),max_change_m=meta['max_change'],
                                  max_native_volume_error_m3=meta['max_volume_error'],mesh_probe_max_error_m=largest,
                                  reference_slice=checks[0],trial_slice=checks[1],outlet=outlet)
    assert scene['benchmark']['edges']==36 and scene['benchmark']['right_angles']==7
    assert scene['benchmark']['anchors_error']<1e-7
    fine_corners=scene['benchmark']['fine_corners']
    assert len(fine_corners)==7
    corner=stations['corner']
    witness=next(c for c in fine_corners if np.allclose(c['xz_m'],[corner['x'],corner['z']],rtol=0,atol=1e-7))
    assert len(corner['fine_section_m'])==5
    np.testing.assert_allclose(np.ptp(corner['fine_section_m']),witness['fine_relief_m'],atol=1e-9)
    assert 0<scene['observations']['held_out']<scene['observations']['registered']
    bad=host+'/api/probe?'+urllib.parse.urlencode(dict(selection,x='nan',z=0))
    try: http.open(bad,timeout=5)
    except urllib.error.HTTPError as error: assert error.code==400
    else: raise AssertionError('非有限坐标应当报告错误')
    # Read a second real archive through the same entry point.
    story=next(d for d in catalog['datasets'] if d['id']=='seed42')
    group=story['groups'][0]
    sample=next(i['id'] for i in group['islands'] if i['ready'])
    other=fetch('scene',dict(source='seed42',node=group['node'],island=sample))
    assert other['sha256']!=scene['sha256'] and other['observations'] is None
    call('scene')
    return dict(sha256=scene['sha256'],algorithm=scene['algorithm'],sources=[d['id'] for d in catalog['datasets']],
                available_archives=sum(len(g['islands']) for d in catalog['datasets'] for g in d['groups']),
                source_bytes=scene['bytes'],counts=scene['counts'],observations=scene['observations'],
                feedback={k:v for k,v in scene['benchmark'].items() if k!='traces'},stations=measurements,
                registered_sections=[s for s in scene['stations'] if s['id'] in ('corner','mantle','blind-cover','steep-cover','depression','rock')],
                other_source=dict(node=group['node'],island=sample,sha256=other['sha256']))


# Reuse the repository's independent positive-depth triangle integral.
import sys
sys.path.insert(0,str(ROOT/'extern/skyisle-gen'))
import skyisle_gen
skyisle_gen.__path__.insert(0,str(ROOT/'build/terrain-lab/native-final'))
sys.path.insert(0,str(ROOT/'tools/terrain-sample'))
from audit_shape import wet_triangle


def verify_fine_corners(group,result):
    from skyisle_gen.web.water_source import Archive,published_bed
    path=group/'watershed/bed-1.bin'
    with path.open('rb') as stream:
        sha=hashlib.file_digest(stream,'sha256').hexdigest()
    if sha!=result['observations']['fine_sha256']:
        raise ValueError('细档床面与本次独立复算指纹不匹配')
    stamp=json.loads((group/'stamp.json').read_bytes())
    bed=published_bed(Archive(path,b'ZWB1',stamp['node'],stamp['run']['island_sha1']),1,{'num':{},'vec':{}})
    xyz=bed.view_mesh()['xyz']
    controls=json.loads((ROOT/'tools/terrain-view/spill-contacts.json').read_bytes())['edges_xz_m']
    endpoint_ranges=[]
    checked=0
    for corner in result['feedback']['fine_corners']:
        ends=[]
        for edge,profile in zip(corner['edge_ids'],corner['profiles'],strict=True):
            a,b=np.asarray(controls[edge])
            for (x,z),stored in zip((a,(a+b)*.5,b),profile['fine_heights_m'],strict=True):
                actual=xyz[(np.abs(xyz[:,0]-x)<1e-7)&(np.abs(xyz[:,2]-z)<1e-7),1]
                assert len(actual)==1 and actual[0]==stored
                checked+=1
            ends.extend(profile['fine_heights_m'][::2])
        if corner['candidate_still_level']:
            endpoint_ranges.append(float(np.ptp(ends)))
    return dict(fine_sha256=sha,matched_vertex_readings=checked,retained_corner_endpoint_ranges_m=endpoint_ranges)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--url',default='http://127.0.0.1:8648')
    p.add_argument('--output',type=Path,default=ROOT/'build/terrain-lab/verified.json')
    p.add_argument('--fine-group',type=Path,help='从独立细档床面原始顶点复查七个直角')
    a=p.parse_args();result=verify(a.url.rstrip('/'));a.output.parent.mkdir(parents=True,exist_ok=True)
    if a.fine_group: result['fine_corner_archive']=verify_fine_corners(a.fine_group,result)
    a.output.write_text(json.dumps(result,indent=2,ensure_ascii=False)+'\n',encoding='utf8')
    print(a.output,flush=True)
