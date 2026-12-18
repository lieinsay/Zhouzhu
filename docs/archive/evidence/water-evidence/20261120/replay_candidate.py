"""从原始岩土和真实天气重算指定试验。用生成器 venv 运行。"""
import argparse
import hashlib
import json
from pathlib import Path
import sys

import numpy as np


EVIDENCE = Path(__file__).resolve().parent
ROOT = EVIDENCE.parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from local_watershed_kernel import core
from skyisle_gen.island.engine import flat_config


def read(path):
    return json.loads(path.read_text(encoding='utf8'))


def projected_cover(parent, finer, mapping, owners):
    source = parent.state()['nodes']
    target = finer.state()['nodes']
    vertices, basis = mapping['vertices'], mapping['weights']
    node_map = np.full(len(source), -1, dtype=int)
    child, corner = np.where(basis == 1.)
    node_map[vertices[child, corner]] = child
    if np.any(node_map < 0):
        raise ValueError('细分遗漏母地形顶点')
    np.testing.assert_allclose(target[node_map, :2], source[:, :2], rtol=0., atol=1e-7)
    patch = owners[vertices]
    node, corner = np.where((patch >= 0) & (basis > 0))
    if not len(node):
        return node_map, {}
    portal = patch[node, corner]
    weight = basis[node, corner]
    soil = weight * source[vertices[node, corner], 3]
    order = np.lexsort((node, portal))
    node, portal = node[order], portal[order]
    boundary = np.flatnonzero(np.r_[True, (node[1:] != node[:-1]) | (portal[1:] != portal[:-1])])
    weight = np.add.reduceat(weight[order], boundary)
    soil = np.add.reduceat(soil[order], boundary)
    node, portal = node[boundary], portal[boundary]
    material = {}
    for key in np.unique(portal):
        selected = portal == key
        raw = owners == key
        affected = node[selected]
        np.testing.assert_allclose(target[affected, 6] @ weight[selected], source[raw, 6].sum(), rtol=1e-11, atol=1e-6)
        np.testing.assert_allclose(target[affected, 6] @ soil[selected], source[raw, 6] @ source[raw, 3], rtol=1e-11, atol=1e-6)
        material[int(key)] = dict(covered_nodes=affected.tolist(), covered_weights=weight[selected].tolist(),
                                  covered_soil_per_area=soil[selected].tolist())
    return node_map, material


def evolve(case, source, levels, beds, water_levels=None):
    meta = read(source / 'source.json')
    raster = meta['island_metadata']['raster']
    with np.load(source / 'initial.npz') as archive:
        fields = dict(archive)
    island = meta['island']
    origin = dict(res_m=raster['res_m'], x0_km=raster['origin_km'][0], y0_km=raster['origin_km'][1])
    mesh = core.local_mesh_create(fields, dict(levels=levels), meta['strat_raw'][island], island, int(levels.max()), origin)
    cfg = flat_config(meta['config'])
    cfg['num'].update({'surface.karst': 1., 'surface.window_yr': case['years'], 'surface.dt_yr': case['step'],
                       'local.loose_repose': 1., 'local.passage_side_m': case['side_m'],
                       'local.passage_manning_n': case['manning_n'], 'local.seconds_per_year': 336 * 86400.})
    weather = read(source / 'weather-source.json')
    with np.load(source / 'weather.npz') as series:
        for dest, key in [('rain_mm', 'precip_mm'), ('temp_c', 'temp_c')]:
            weather[dest] = np.concatenate([series[f'{key}_{year}'] for year in range(6)]).tolist()
        weather['reference_temp_c'] = series['reference_temp_c'].tolist()
    daily = np.asarray(mesh.forming_daily_factors(weather, core.make_config(cfg)))
    sample = np.sort(daily[3 * 336:])
    edges = (np.array([0., .25, .5, .75, .9, .97, .99, .997, 1.]) * len(sample)).astype(int)
    factors = [float(sample[i:j].mean()) for i, j in zip(edges, edges[1:])]
    weights = np.diff(edges) / len(sample)
    np.testing.assert_allclose(factors, case['regimes']['factors'], rtol=1e-10)
    cfg['vec'].update({'local.forming_flow_factors': factors, 'local.forming_flow_weights': weights.tolist()})
    if 'covered_flux_m_s' in case:
        cfg['num'].update({'local.covered_flux_m_s': case['covered_flux_m_s'], 'local.survey_wetted_width': 1.})
    cfg = core.make_config(cfg)
    ledger = mesh.evolve(cfg, 42)
    routing = mesh.passage_routing(cfg)
    entrances = np.flatnonzero(routing['destination'] >= 0)
    node_map = np.arange(len(routing['destination']))
    material = {}
    if water_levels is not None:
        fine = core.local_mesh_create(fields, dict(levels=water_levels), meta['strat_raw'][island], island,
                                      int(water_levels.max()), origin)
        mapping = fine.project_terrain(mesh)
        node_map, material = projected_cover(mesh, fine, mapping, routing['cover_owner'])
        mesh = fine
    portals = node_map[np.unique(np.r_[entrances, routing['destination'][entrances]])]
    pipes = []
    for i in entrances:
        pipe = dict(inlet_node=int(node_map[i]), spring_node=int(node_map[routing['destination'][i]]),
                    mapped_length_m=float(routing['length_m'][i]), side_m=case['side_m'], manning_n=case['manning_n'])
        if 'covered_flux_m_s' in case and routing['covered_inlet'][i]:
            footprint = material[int(i)] if water_levels is not None else dict(covered_nodes=np.flatnonzero(routing['cover_owner'] == i).tolist())
            pipe.update(covered_flux_m_s=case['covered_flux_m_s'], specific_yield=case['specific_yield'],
                        ground_speed_m_s=case['ground_speed_m_s'], **footprint)
        pipes.append(pipe)
    if beds:
        state = mesh.state()
        np.savez_compressed(beds, nodes=state['nodes'], triangles=state['triangles'])
    return mesh.hydraulic_mesh(portals.tolist()), weather, cfg, pipes, ledger


def story_section(state, head, volume):
    observation = read(EVIDENCE.parent / '20261118' / '6068-story-weather-matched-fine.json')
    center = np.asarray(observation['trial_year0_section']['center_xz_m'])
    tangent = np.asarray(observation['shipped_year0_section']['tangent'])
    normal = np.array([-tangent[1], tangent[0]])
    nodes = state['nodes']
    relative = nodes[:, :2] - center
    nearby = np.max(np.abs(relative), axis=1) <= 200. + state['source_res']
    triangles = state['triangles']
    selected = triangles[np.any(nearby[triangles[:, :3]], axis=1)]
    ground = nodes[:, 2] + nodes[:, 3]
    widths = []
    deepest = 0.
    for a, b, c, cell in selected:
        if volume[cell] <= 0:
            continue
        crossings = []
        for i, j in ((a, b), (b, c), (c, a)):
            lo, hi = relative[i] @ tangent, relative[j] @ tangent
            if (lo <= 0 < hi) or (hi <= 0 < lo):
                alpha = -lo / (hi - lo)
                offset = ((1. - alpha) * relative[i] + alpha * relative[j]) @ normal
                depth = head[cell] - ((1. - alpha) * ground[i] + alpha * ground[j])
                crossings.append((offset, depth))
        if len(crossings) != 2:
            continue
        (left, dl), (right, dr) = sorted(crossings)
        begin, end = max(-200., left), min(200., right)
        if end <= begin:
            continue
        dl, dr = np.interp([begin, end], [left, right], [dl, dr])
        deepest = max(deepest, dl, dr)
        if max(dl, dr) <= 0:
            continue
        fraction = 1. if min(dl, dr) >= 0 else max(dl, dr) / abs(dr - dl)
        widths.append(fraction * (end - begin))
    return dict(total_wet_width_m=float(sum(widths)), maximum_depth_m=float(deepest))


def western_lake(mesh, head, volume):
    """在固定湖址寻找真实溢口，积分有水且低于该溢口的原生面。"""
    state = mesh.state()
    nodes = state['nodes']
    position = np.array([6387.5, -14487.5])
    probe = int(np.linalg.norm(nodes[:, :2] - position, axis=1).argmin())
    np.testing.assert_allclose(nodes[probe, :2], position, atol=1e-6, rtol=0.)
    basin = mesh.depression_at(probe)
    inside = np.zeros(len(nodes), dtype=bool)
    inside[np.asarray(basin['nodes'], dtype=int)] = True
    triangles = state['triangles']
    selected = triangles[inside[triangles[:, :3]].any(axis=1) & (volume[triangles[:, 3]] > 0)]
    vertices = selected[:, :3]
    surfaces = np.zeros((len(selected), 14))
    surfaces[:, 1] = 1.
    surfaces[:, 2::4] = nodes[vertices, 0]
    surfaces[:, 3::4] = nodes[vertices, 1]
    surfaces[:, 4::4] = nodes[vertices, 2] + nodes[vertices, 3]
    surfaces[:, 5::4] = np.minimum(head[selected[:, 3]], basin['spill_level_m'])[:, None]
    wet = core.watershed_wet_faces(surfaces)[:, 2:].reshape(-1, 3, 4)
    sides = wet[:, 1:, :2] - wet[:, :1, :2]
    area = .5 * abs(sides[:, 0, 0] * sides[:, 1, 1] - sides[:, 0, 1] * sides[:, 1, 0])
    depth = (wet[:, :, 3] - wet[:, :, 2]).mean(axis=1)
    return dict(probe_xz_m=position.tolist(), sill_m=basin['spill_level_m'],
                actual_wet_area_m2=float(area.sum()), actual_below_sill_m3=float(area @ depth))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('case', choices=['6068-covered', '4398-covered', '6068-valley', '6068-inherited', '4398-main',
                                         '4398-inherited'])
    parser.add_argument('--source', type=Path, required=True, help='含 initial.npz、source.json 与六年天气的岛群目录')
    parser.add_argument('--save-bed', type=Path, help='可选的新文件，保存原生顶点与三角面')
    args = parser.parse_args()
    if args.save_bed and args.save_bed.exists():
        parser.error('请选择尚不存在的床面文件名')
    with np.load(EVIDENCE / 'trial-layouts.npz') as layouts:
        levels = layouts[args.case]
        water_levels = layouts[args.case+'-water'] if args.case+'-water' in layouts else None
    case = read(EVIDENCE / f'{args.case}-formation.json')
    initial_hash = hashlib.sha256((args.source / 'initial.npz').read_bytes()).hexdigest()
    if initial_hash != case['initial_sha256']:
        parser.error('原始岩土文件指纹与该次实验不同')
    mesh, weather, cfg, pipes, ledger = evolve(case, args.source, levels, args.save_bed, water_levels)
    node = case['node']
    day, seconds = (85, 27000.) if node == 6068 else (1, 43200.)
    weather.update(rain_mm=weather['rain_mm'][:day+1], temp_c=weather['temp_c'][:day+1], evaluation_start_day=day,
                   moment_day=day, moment_seconds=seconds, duration_seconds=day*86400.+seconds,
                   study_points=[], source_passages=True, finite_pipes=pipes, resolve_surface=False,
                   seep_m_day=(np.array([0., np.sqrt(1e-9*6e-6), np.sqrt(1.66e-10*1.06e-8), .03/86400., .03/86400., 0.])*86400.).tolist())
    result = mesh.water(weather, cfg, [], max_step_seconds=5400.)
    output = dict(node=node, day=day, seconds=seconds, formation_years=ledger['years'], solid_residual_m3=ledger['residual'],
                  water_residual_m3=result['residual'], water_inventory_m3=result['final'], outlet_m3=result['outlet'])
    if node == 6068:
        output['section'] = story_section(mesh.state(), result['moment_stage'], result['moment_volume'])
    if args.case in ('4398-main', '4398-inherited'):
        output['western_lake'] = western_lake(mesh, result['moment_stage'], result['moment_volume'])
    print(json.dumps(output, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
