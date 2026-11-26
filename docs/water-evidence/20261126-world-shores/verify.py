"""独立核对全星球逐群记录、实机读回、平水深河段和最枯三十天。"""
import csv
import gzip
import hashlib
import importlib.util
import json
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent


def main():
    result = json.loads((HERE / 'results.json').read_text('utf8'))
    world = result['world']
    inventory = HERE / 'world-groups.tsv.gz'
    assert hashlib.sha256(inventory.read_bytes()).hexdigest() == world['per_group_table_sha256']
    with gzip.open(inventory, 'rt', encoding='utf8') as source:
        rows = list(csv.DictReader(source, delimiter='\t'))
    near = world['near']
    assert len(rows) == near['groups'] == world['lods']['groups'] == 8000
    assert [int(row['node']) for row in rows] == list(range(len(rows)))
    for key in ('islands', 'land_cells', 'river_stems', 'river_points', 'basins', 'drawn_lakes',
                'flow_basins', 'daily_flow_samples', 'invalid_ground', 'invalid_river', 'invalid_lake',
                'invalid_basin_references', 'invalid_daily_flow', 'cycles_cut'):
        assert sum(int(row[key]) for row in rows) == near[key]
    assert all(int(row['daily_flow_samples']) == 336 * int(row['flow_basins']) for row in rows)
    assert not near['violations'] and not near['missing']
    for group in result['actual_ordinary_lake_meshes']:
        assert group['dry_vertices'] == 0 and group['overlap_m2'] < 1e-5
        assert group['drawn'] == group['actual_resolvable']
        assert group['raised_source_centres'] == group['lowered_source_centres'] == 0
        assert group['largest_interpolation_excess_m'] < 1e-7
    for phase in ('opening', 'normal', 'dry'):
        assert result['fixed_original_bed_shared_edges']['connected'][phase]['jumps_over_5cm'] == 0
        assert result['playable']['water_and_ground_geometry'][phase]['max_control_water_error_m3'] < 1e-5
    assert not result['playable']['game']['failures']
    source = json.loads((HERE / 'playable-sources.json').read_text('utf8'))
    for phase, row in source['snapshots'].items():
        actual = result['playable']['packs'][phase]
        assert (row['day'], row['source_water_sha256'], row['source_bed_sha256']) == (
            actual['day'], actual['water_sha256'], actual['bed_sha256'])
    verifier = HERE.parent / '20261124-deep-channel/verify.py'
    spec = importlib.util.spec_from_file_location('deep_route', verifier)
    deep = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(deep)
    route = result['physical_deep_route']
    with np.load(HERE / 'normal-deep-witness.npz') as proof:
        deep.witnesses(proof['triangle_xy'], proof['triangle_bed'], proof['head'], proof['chords'],
                       proof['gate_xy'], proof['gate_width'], route['certified_horizontal_lower_bound_m'], route['constructed_deep_path_m'])
        # With both bed and stage linear inside a game triangle, checking both ends
        # proves the depth along the entire straight part of the path.
        deep.witnesses(proof['triangle_xy'], proof['triangle_bed']-proof['game_head'], np.zeros_like(proof['head']),
                       proof['chords'], proof['gate_xy'], proof['gate_width'], route['certified_horizontal_lower_bound_m'], route['constructed_deep_path_m'])
    dry = result['dry_connections']
    assert len(dry['days']) == 30
    for anchor, count in dry['days_joined'].items():
        assert sum(row['joined_to_river'][anchor] for row in dry['days']) == count
    lower = result['photographed_lake_drought']
    assert len(lower['samples']) == lower['days'] == 30
    for name, count in lower['continuous_pool_days'].items():
        assert sum(row['pool_contact_in_source_and_game'][name] for row in lower['samples']) == count
    assert sum(row['directional_water_exchange']['from_registered_river']['bottleneck_m3s'] > 1e-9
               for row in lower['samples']) == lower['days_receiving_surface_flow']
    print(f"核对了 {len(rows)} 个岛群、{len(result['actual_ordinary_lake_meshes'])} 个实景湖岸包和三种实机水位。")
    print(f"6068 平水连续深过 3 米的水平长度为 {route['certified_horizontal_lower_bound_m']:.1f} 米。")


if __name__ == '__main__':
    main()
