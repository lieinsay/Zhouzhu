"""逐岛对照原生岸线与统一生成入口实际给流域网格分配的母格。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np

root = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(root / "tools"))
from local_watershed_kernel import core
from skyisle_gen.cli import _ctx_from_run
from skyisle_gen.config import CONFIG_DIR
from skyisle_gen.island import _node_inputs, resolve_island_settings, with_island_profile
from skyisle_gen.island.engine import flat_config, inputs, planet_obj


def check(ctx, node):
    inp = inputs(ctx, node, _node_inputs(ctx, node), full=True)
    config = flat_config(resolve_island_settings(ctx).island)
    result = core.generate(inp, planet_obj(ctx), config, 0, 2, 0., 2, watershed_refinement=1)
    owner = result["terrain"]["island_id"]
    north_west = owner[:-1, :-1]
    valid = ((north_west >= 0) & (north_west == owner[1:, :-1]) &
             (north_west == owner[:-1, 1:]) & (north_west == owner[1:, 1:]))
    rows, cols = np.nonzero(valid)
    islands = north_west[rows, cols]
    cell_ids = rows * owner.shape[1] + cols
    expected = {int(i): cell_ids[islands == i] for i in np.unique(islands)}
    found = {}
    for mesh in result["watershed_initial"]:
        state = mesh.state()
        island = int(state["island"])
        assert island not in found
        cells = state["cell_metrics"][:, 3]
        np.testing.assert_array_equal(np.sort(cells), expected[island])
        found[island] = len(cells)
    assert set(found) == set(expected)
    return dict(seed=ctx.seed, group=node, islands=len(found),
                native_land_vertices=int((owner >= 0).sum()), matched_flow_cells=sum(found.values()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--node", type=int, nargs="+", required=True)
    args = parser.parse_args()
    ctx = with_island_profile(_ctx_from_run(str(args.run)), CONFIG_DIR / "watershed_group.toml")
    for node in args.node:
        print(json.dumps(check(ctx, node)), flush=True)
