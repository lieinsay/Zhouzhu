"""固定原位湖面高程，对照两份源三角床面上的相通低地。"""
import argparse
from collections import deque
import hashlib
import json
from pathlib import Path
import sys

import numpy as np
from matplotlib.tri import LinearTriInterpolator, Triangulation

from audit_shape import EVIDENCE, footprint, read_config


def sample_bed(group, x, z):
    from skyisle_gen.web.water_source import Archive, published_bed
    folder = group/'watershed'
    path = folder/'bed-1.bin'
    signature = json.loads((group/'stamp.json').read_bytes())['run']['island_sha1']
    source = published_bed(Archive(path, b'ZWB1', 6068, signature), 1, read_config(folder)).view_mesh()
    xyz, triangles = source['xyz'], source['triangles'][:, :3]
    cover = ((xyz[:,0] > x.min()-150) & (xyz[:,0] < x.max()+150) &
             (xyz[:,2] > z.min()-150) & (xyz[:,2] < z.max()+150))
    inside = triangles[cover[triangles].all(axis=1)]
    ids, local = np.unique(inside, return_inverse=True)
    plane = Triangulation(xyz[ids,0], xyz[ids,2], local.reshape(-1,3))
    heights = LinearTriInterpolator(plane, xyz[ids,1])(x,z).filled(np.nan)
    triangles = xyz[inside][:,:,[0,2]]
    longest = np.linalg.norm(triangles-np.roll(triangles,1,axis=1),axis=2).max(axis=1)
    containing = plane.get_trifinder()(x,z)
    resolution = np.where(containing>=0, longest[containing], np.nan)
    with path.open('rb') as stream:
        return heights, resolution, hashlib.file_digest(stream,'sha256').hexdigest()


def connected(wet, seed):
    result = np.zeros(wet.shape, bool)
    if not wet[seed]:
        return result
    result[seed] = True
    pending = deque([seed])
    while pending:
        row, col = pending.popleft()
        for y, x in ((row-1,col), (row+1,col), (row,col-1), (row,col+1)):
            if 0 <= y < wet.shape[0] and 0 <= x < wet.shape[1] and wet[y,x] and not result[y,x]:
                result[y,x] = True
                pending.append((y,x))
    return result


def main():
    from prepare import GEN,OUTPUT
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(OUTPUT/"native-final"))
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path); parser.add_argument('trial', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args=parser.parse_args()
    level=json.loads((EVIDENCE/'lake.json').read_bytes())[0]['view_head_median']
    camera=json.loads((EVIDENCE/'registration.json').read_bytes())
    # Survey the registered view with a buffer connecting its arms. Keep the
    # same physical point inside the lake across every resolution experiment.
    step=2
    x,z=np.meshgrid(np.arange(23200.,24601.,step),np.arange(-33000.,-31749.,step))
    seed_x,seed_z=23800.,-32600.
    seed=(int((seed_z-z[0,0])/step),int((seed_x-x[0,0])/step))
    view=footprint(np.column_stack((x.ravel(),np.zeros(x.size),z.ravel())),camera).reshape(x.shape)
    old,old_spacing,old_hash=sample_bed(args.reference,x,z)
    new,new_spacing,new_hash=sample_bed(args.trial,x,z)
    if np.any(~np.isfinite(old[view]+new[view])):
        raise ValueError('截图范围内有未测床面')
    connected_old=connected(old<level,seed)
    a=connected_old & view; b=connected(new<level,seed) & view
    union=int((a|b).sum()); switched=int((a^b).sum())
    shore=np.zeros_like(view)
    for axis in (0,1):
        for sign in (-1,1):
            shore |= a & ~np.roll(connected_old,sign,axis=axis)
    result=dict(reference_bed_sha256=old_hash,trial_bed_sha256=new_hash,seed_xz_m=[seed_x,seed_z],
                sampling_m=step,held_stage_m=level,reference_connected_sublevel_m2=int(a.sum())*step**2,
                trial_connected_sublevel_m2=int(b.sum())*step**2,switched_m2=switched*step**2,
                union_m2=union*step**2,union_switched_fraction=switched/union if union else None,
                view_bed_abs_difference_m_p50_p90_p99=np.percentile(np.abs(new-old)[view],[50,90,99]).tolist())
    if np.any(shore):
        result['reference_shore_samples']=int(shore.sum())
        result['shore_samples_on_shorter_triangle_fraction']=float(np.mean(new_spacing[shore]<old_spacing[shore]-1e-6))
        result['reference_shore_triangle_long_edge_m_p10_p50_p90']=np.percentile(old_spacing[shore],[10,50,90]).tolist()
        result['trial_shore_triangle_long_edge_m_p10_p50_p90']=np.percentile(new_spacing[shore],[10,50,90]).tolist()
    args.output.write_text(json.dumps(result,indent=2)+'\n',encoding='utf8')
    print(args.output)


if __name__=='__main__':
    main()
