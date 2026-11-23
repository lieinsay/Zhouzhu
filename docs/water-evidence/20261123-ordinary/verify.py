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


def main():
    facts = json.loads((HERE/'observations.json').read_text(encoding='utf8'))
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
            pool = observation['pond'];tri = field('pond_triangles');level = np.minimum(tri[:,3],pool['sill_m'])
            volume = triangle_volume(tri[:,:3],level,tri[:,5])*(tri[:,4]>0)
            np.testing.assert_allclose([volume.sum(),volume @ tri[:,6]],[pool['below_sill_m3'],pool['connected_volume_m3']],atol=1e-6)
            flux=field('pond_envelope_outflow')
            assert flux[flux>0].sum()>0 and -flux[flux<0].sum()>0
    for name in ('normal','opening'):
        image=HERE/('6068-'+name+'.png');meta=facts['graphics']['wider_'+name]
        assert hashlib.sha256(image.read_bytes()).hexdigest()==meta['source_image_sha256']
        assert meta['missing_in_view']==0 and meta['maximum_readback_error_m']<.001
    assert len(facts['registrations'])==5
    print('已复算六个同谷状态的河宽、水深、深槽长度、潭内水量、连通水量及两幅原镜头图。')


if __name__=='__main__': main()
