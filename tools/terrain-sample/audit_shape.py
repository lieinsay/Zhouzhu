"""用截图登记的机位，复核两份随游戏提供的源床面、第 85 天湿面和地形河网。"""
import argparse
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from prepare import ROOT, OUTPUT, SHIPPED, PREVIOUS

EVIDENCE = ROOT/'docs/water-evidence/20261202-terrain-shapes'


def wet_triangle(depth):
    """线性三角面正水深所占面积比例，以及全三角形面积上的平均正水深。"""
    a, b, c = np.sort(depth, axis=1).T
    fraction = ((a >= 0) & (c > 0)).astype(float)
    mean = np.maximum(0., (a+b+c)/3.)
    one = (b <= 0) & (c > 0)
    fraction[one] = (c[one]/(c[one]-a[one])) * (c[one]/(c[one]-b[one]))
    mean[one] = fraction[one]*c[one]/3.
    two = (a < 0) & (b > 0)
    f = b[two]/(b[two]-a[two])
    g = c[two]/(c[two]-a[two])
    fraction[two] = 1.-(1.-f)*(1.-g)
    mean[two] = (g*(b[two]+c[two])+(1.-g)*f*b[two])/3.
    return fraction, mean


def footprint(xyz, camera):
    # 用原溢流高程的水平面登记同一地理范围，床高变化不会移动所量的边界。
    origin = np.array(camera['eye'])
    yaw, pitch = camera['yaw'], camera['pitch']
    s, c = np.sin(yaw), np.cos(yaw)
    t, v = np.sin(pitch), np.cos(pitch)
    world = xyz.copy()
    world[:, 1] = camera['bed_reference'][1]
    world -= origin
    forward = world @ [-s*v, -t, -c*v]
    x, y, right, bottom = camera['rect']
    focal = .5*(bottom-y)/np.tan(np.deg2rad(camera['vertical_fov_degrees']*.5))
    pixel_x = .5*(x+right) + focal*(world @ [c, 0., -s])/forward
    pixel_y = .5*(y+bottom) - focal*(world @ [-s*t, v, -c*t])/forward
    return (pixel_x >= x) & (pixel_x < right) & (pixel_y >= y) & (pixel_y < bottom)


def cycles(edges):
    parent = {}
    def root(v):
        parent.setdefault(v, v)
        while parent[v] != v:
            parent[v] = parent[parent[v]]
            v = parent[v]
        return v
    count = 0
    for a, b in edges:
        x, y = root(int(a)), root(int(b))
        if x == y:
            count += 1
        else:
            parent[x] = y
    return count


def read_config(folder):
    flat = {'num': {}, 'vec': {}}
    for line in (folder/'config.tsv').read_text('utf-8').splitlines():
        if line.startswith('island\t'):
            _, kind, key, value = line.split('\t', 3)
            if kind == 'num':
                flat[kind][key] = float(value)
            elif kind == 'vec':
                flat[kind][key] = [float(x) for x in value.split(',') if x]
    return flat


def retained_water(points, depths, surface, faces):
    """分别裁到当刻的湿岸和岩土溢流面，统计截在画幅内的实际蓄水。"""
    def clip(poly, field):
        result = []
        previous = poly[-1]
        for current in poly:
            a, b = previous[field], current[field]
            if (a > 0) != (b > 0):
                result.append(previous+(current-previous)*(a/(a-b)))
            if b > 0:
                result.append(current)
            previous = current
        return result

    ids, areas, counts = surface['body'], {}, {}
    whole = np.isin(surface['kind'], [2, 4])
    split = np.isfinite(surface['spill'])
    for i in np.flatnonzero(faces & (ids >= 0) & (whole | split) & (depths.max(axis=1)>0)):
        xyz = points[i]
        retained_depth = surface['spill'][i]-xyz[:, 1] if split[i] else np.zeros(3)
        poly = clip(np.column_stack((xyz[:, 0], xyz[:, 2], depths[i], retained_depth)), 2)
        if len(poly) < 3:
            continue
        if not whole[i]:
            poly = clip(poly, 3)
            if len(poly) < 3:
                continue
        xy = np.asarray(poly)[:, :2] - poly[0][:2]
        area = .5*abs(np.sum(xy[:, 0]*np.roll(xy[:, 1], -1)-xy[:, 1]*np.roll(xy[:, 0], -1)))
        if area > 0:
            basin = int(ids[i])
            areas[basin] = areas.get(basin, 0.) + area
            counts[basin] = counts.get(basin, 0) + 1
    small = [i for i in areas if surface['lakes'][i, 1]<surface['lake_area_m2']]
    return dict(small_basins=len(small), small_basin_wet_m2=sum(areas[i] for i in small),
                small_basins_at_least_1m2=int(sum(areas[i]>=1. for i in small)),
                small_basins_at_least_25m2=int(sum(areas[i]>=25. for i in small)),
                small_basins_at_least_100m2=int(sum(areas[i]>=100. for i in small)),
                small_basins_touching_one_face=sum(counts[i]==1 for i in small),
                lakes=len(areas)-len(small), lake_wet_m2=sum(areas.values())-sum(areas[i] for i in small))


def class_edge_at_spill(corners, xyz, surface, faces, full_edges=None):
    """量溢口等高的湿面分类共边。额外登记覆盖整条共边的部分，用于量真实相接的转角。"""
    def positive(a, b):
        if max(a,b)<=0: return 0.,0.
        if min(a,b)>=0: return 0.,1.
        cut=a/(a-b)
        return (0.,cut) if a>0 else (cut,1.)

    depth, kind, body = surface['depth'], surface['kind'], surface['body']
    found = np.unique(body[faces & (kind==2) & (depth.max(axis=1)>0)])
    total = 0.
    for lake in found[found>=0]:
        spill = surface['lakes'][lake,3]
        level = np.abs(xyz[:,1]-spill)<1e-7
        edge = {}
        for i in np.flatnonzero(faces & (level[corners].sum(axis=1)>=2)):
            for a,b in ((0,1),(1,2),(2,0)):
                u,v = corners[i,[a,b]]
                if not (level[u] and level[v]): continue
                if u>v: u,v,a,b=v,u,b,a
                wet = positive(depth[i,a],depth[i,b])
                blue = (0.,0.)
                if body[i]==lake and kind[i]==2:
                    blue = wet
                elif body[i]==lake and np.isfinite(surface['spill'][i]):
                    lo,hi = positive(surface['spill'][i]-xyz[u,1],surface['spill'][i]-xyz[v,1])
                    blue = max(lo,wet[0]),min(hi,wet[1])
                if (u,v) not in edge:
                    edge[u,v]=(wet,blue,i)
                    continue
                other, old, previous = edge.pop((u,v))
                reach = max(0.,min(old[1],blue[1])-max(old[0],blue[0]))
                length = np.linalg.norm((xyz[v]-xyz[u])[[0,2]])
                covered = 0.
                for tint, neighbor in ((blue,other),(old,wet)):
                    shared = max(0.,min(tint[1],neighbor[1])-max(tint[0],neighbor[0]))
                    fraction = max(0.,shared-reach)
                    total += length*fraction
                    covered += fraction
                if full_edges is not None and abs(1.-covered)<=1e-9:
                    full_edges.append((int(lake),int(u),int(v),int(previous),int(i)))
    return float(total)


def spill_edge_turns(mesh, xyz, corners, edges, center):
    """俯视转角只取同一湖体恰有两条完整边的顶点。岩面和覆土按相同源点索引读取。"""
    neighbors = {}
    bearings = {}
    lengths = []
    for body,u,v,_,_ in edges:
        neighbors.setdefault((body,u),[]).append(v)
        neighbors.setdefault((body,v),[]).append(u)
        dx,dz = (xyz[v]-xyz[u])[[0,2]]
        lengths.append(float(np.hypot(dx,dz)))
        degrees = round(float(np.degrees(np.arctan2(dz,dx))),6)%180.
        bearings[degrees] = bearings.get(degrees,0)+1

    right_angles = []
    turns = []
    for (body,mid),ends in neighbors.items():
        if len(ends)!=2:
            continue
        u,v = sorted(ends)
        incoming = (xyz[mid]-xyz[u])[[0,2]]
        outgoing = (xyz[v]-xyz[mid])[[0,2]]
        cross = incoming[0]*outgoing[1]-incoming[1]*outgoing[0]
        angle = float(np.degrees(np.arctan2(abs(cross),incoming@outgoing)))
        turns.append(angle)
        if abs(angle-90.)<=1e-6:
            right_angles.append((body,u,mid,v))

    result = dict(full_edges=len(edges), through_vertices=len(turns), right_angle_vertices=len(right_angles),
                  bearings_xz_deg=[dict(degrees=k,edges=n) for k,n in sorted(bearings.items())])
    if not edges:
        return result
    ids = np.unique([node for _,node in neighbors])
    columns = mesh.state()['nodes']
    result.update(unique_vertices=len(ids),edge_length_range_m=[min(lengths),max(lengths)],
                  cover_depth_range_m=[float(columns[ids,3].min()),float(columns[ids,3].max())])
    face_nodes = corners[np.array([edge[3:] for edge in edges])]
    points = xyz[face_nodes]
    for field, heights in (('surface',xyz[:,1]),('rock',columns[:,2])):
        points[:,:,:,1] = heights[face_nodes]
        normals = np.cross(points[:,:,1]-points[:,:,0],points[:,:,2]-points[:,:,0])
        normals *= np.sign(normals[:,:,1,None])
        a,b = normals[:,0],normals[:,1]
        angles = np.degrees(np.arctan2(np.linalg.norm(np.cross(a,b),axis=1),(a*b).sum(axis=1)))
        result[field+'_face_angle_deg_median_max'] = [float(np.median(angles)),float(angles.max())]
    if right_angles:
        body,u,mid,v = min(right_angles,key=lambda corner: np.linalg.norm(xyz[corner[2],[0,2]]-center))
        result['nearest_right_angle'] = dict(body=body, vertices=[u,mid,v], xz_m=xyz[[u,mid,v]][:,[0,2]].tolist(),
                                            surface_m=xyz[[u,mid,v],1].tolist(), rock_m=columns[[u,mid,v],2].tolist(),
                                            cover_m=columns[[u,mid,v],3].tolist())
    return result


def measure(mesh, frame, cfg, camera, marks, surface=None):
    topo = mesh.view_mesh()
    xyz, tri = topo['xyz'], topo['triangles']
    corners, cells = tri[:, :3], tri[:, 3]
    if surface is None:
        surface = mesh.water_view_surface(cfg, frame['moment_stage'], frame['moment_volume'], frame['moment_flow'])
    inside = footprint(xyz, camera)
    faces = inside[corners].all(axis=1)
    edges = surface['channels']
    local = edges[inside[edges].all(axis=1)]
    bed = xyz[:, 1]
    fall = bed[local[:, 0]]-bed[local[:, 1]]
    adjacent = np.full(len(bed), np.inf)
    for u, v in ((0,1), (1,2), (2,0)):
        np.minimum.at(adjacent, corners[:, u], bed[corners[:, v]])
        np.minimum.at(adjacent, corners[:, v], bed[corners[:, u]])
    centers = np.unique(corners[:, 0])
    centers = centers[inside[centers]]
    pits = adjacent[centers] - bed[centers]
    a, b, c = xyz[corners].transpose(1, 0, 2)
    area = .5*np.abs((b[:,0]-a[:,0])*(c[:,2]-a[:,2])-(b[:,2]-a[:,2])*(c[:,0]-a[:,0]))
    depth = surface['depth']
    fraction, mean = wet_triangle(depth)
    volume = frame['moment_volume']
    restored = np.bincount(cells, weights=area*mean, minlength=len(volume))
    runoff = faces & (surface['body'] < 0) & (surface['kind'] == 3) & (fraction > 0)
    full = runoff & (depth.min(axis=1) > 0)
    full_edges = []
    spill_contact = class_edge_at_spill(corners,xyz,surface,faces,full_edges)
    turns = spill_edge_turns(mesh,xyz,corners,full_edges,np.array(camera['bed_reference'])[[0,2]])
    films = []
    if marks:
        sorted_ids = np.sort(corners, axis=1)
        for item in camera['matched']:
            i, = np.flatnonzero((sorted_ids == sorted(item['source_ids'])).all(axis=1))
            films.append(dict(cell=int(cells[i]), area_m2=area[i], wet_m2=fraction[i]*area[i], stock_m3=volume[cells[i]]))
    return dict(view=dict(faces=int(faces.sum()), edges=len(local), cycles=cycles(local),
                          flat_edges=int((np.abs(fall)<1e-7).sum()), uphill_edges=int((fall < -1e-7).sum()),
                          fan_centers_deeper_than_1m=int((pits>1.).sum()), deepest_fan_m=float(pits.max()),
                          wet_faces=int((faces & (fraction>0)).sum()), exposed_runoff_faces=int(runoff.sum()),
                          full_runoff_faces=int(full.sum()), full_runoff_m2=float(area[full].sum()),
                          retained=retained_water(xyz[corners], depth, surface, faces),
                          lake_to_other_wet_class_at_spill_m=spill_contact, full_spill_edge_shape=turns),
                island=dict(cells=len(volume), surveyed_edges=len(edges),
                            surveyed_length_m=float(np.linalg.norm((xyz[edges[:, 0]]-xyz[edges[:, 1]])[:, [0,2]],axis=1).sum()),
                            longest_continuous_channel_m=max((x['longest_channel_m'] for x in surface['catchments']),default=0.),
                            surface_stock_m3=float(volume.sum()), max_cell_volume_error_m3=float(np.abs(restored-volume).max())),
                original_marked_faces=films)


def main():
    sys.path.insert(0, str(ROOT/'extern/skyisle-gen'))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(OUTPUT/'native-final'))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import published_frame
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--group', type=Path, default=SHIPPED)
    parser.add_argument('--output', type=Path, default=OUTPUT/'shape-audit.json')
    args = parser.parse_args()
    camera = json.loads((EVIDENCE/'registration.json').read_bytes())
    results = {}
    for label, group in [('original', PREVIOUS), ('revised', args.group)]:
        folder = group/'watershed'
        flat = read_config(folder)
        signature=json.loads((group/'stamp.json').read_bytes())['run']['island_sha1']
        mesh, frame, _, _, cfg = published_frame(folder, signature, flat, 6068, 1, 85, 27000., lambda _: None, None)
        results[label] = measure(mesh, frame, cfg, camera, label=='original')
        files = {}
        for name in ('bed-1.bin', 'weather.bin', 'state-1.bin'):
            file = folder/name
            with file.open('rb') as stream:
                files[name] = dict(bytes=file.stat().st_size, sha256=hashlib.file_digest(stream, 'sha256').hexdigest())
        source = dict(seed=42, group=6068, island=1, day=85, seconds=27000., island_sha1=signature, files=files,
                      package_bytes=sum(p.stat().st_size for p in group.rglob('*') if p.is_file()))
        results[label]['source'] = source
        if label=='original':
            flat['num']['watershed.direct_formation'] = 2.
            results['original_stock_reconstructed'] = measure(mesh, frame, _core.make_config(flat), camera, True)
            results['original_stock_reconstructed']['source'] = source
    args.output.write_text(json.dumps(results, indent=2, ensure_ascii=False)+'\n', encoding='utf-8')
    print(args.output)


if __name__ == '__main__':
    main()
