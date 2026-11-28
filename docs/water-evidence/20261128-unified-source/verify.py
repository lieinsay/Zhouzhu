"""复算固定测点。岛号与坐标只选择要量的地方。"""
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
from skyisle_gen.island import generate, with_island_profile


SAMPLES = {
    6068: (1, [(24790., -32330.), (24150., -32150.), (24167., -32174.)]),
    6320: (0, [(-8706.25, -6056.25), (-9275., -6475.)]),
    6312: (0, []),
    3773: (0, [(-10800., -6600.)]),
}


def measure(mesh, points):
    vertices = mesh.state()["nodes"]
    results = []
    for x, z in points:
        k = int(np.argmin((vertices[:, 0] - x)**2 + (vertices[:, 1] - z)**2))
        basin = mesh.depression_at(k)
        results.append(dict(xz=[x, z], nearest_xz=vertices[k, :2].tolist(),
                            rock_m=vertices[k, 2], soil_m=vertices[k, 3],
                            floor_m=basin["bottom_m"], spill_m=basin["spill_level_m"]))
    return results


def retained_lake(mesh, state, stage, volume, point):
    """按固定测点所在的地形洼地、真实水头和过水边积分坎下库存。"""
    nodes = state["nodes"]
    ground = nodes[:, 2] + nodes[:, 3]
    tri = state["triangles"]
    anchor = int(np.argmin(np.sum((nodes[:, :2] - point)**2, axis=1)))
    depression = mesh.depression_at(anchor)
    spill = depression["spill_level_m"]
    report = dict(point=list(point), vertex=nodes[anchor, :2].tolist(), spill_m=spill,
                  relief_m=spill - ground[anchor], capacity_m3=0., retained_at_vertex_m3=0.,
                  basin_water_below_spill_m3=0., connected_wet_area_m2=0.)
    if not len(depression["nodes"]):
        return report
    member = np.zeros(len(nodes), dtype=bool)
    member[depression["nodes"]] = True
    faces = tri[member[tri[:, :3]].any(axis=1)]
    owner = faces[:, 3]
    corners = faces[:, :3]
    raw = np.zeros((len(faces), 14))
    raw[:, 0] = owner  # 透传单元号，供积分归属
    raw[:, 1] = 2
    vertices = raw[:, 2:].reshape(-1, 3, 4)
    vertices[:, :, :2] = nodes[corners, :2]
    vertices[:, :, 2] = ground[corners]

    def integrate(head):
        vertices[:, :, 3] = head
        wet = core.watershed_wet_faces(raw)
        pts = wet[:, 2:].reshape(-1, 3, 4)
        a, b, c = pts.transpose(1, 0, 2)
        area = .5 * np.abs((b[:, 0]-a[:, 0])*(c[:, 1]-a[:, 1]) - (b[:, 1]-a[:, 1])*(c[:, 0]-a[:, 0]))
        depth = (pts[:, :, 3] - pts[:, :, 2]).mean(axis=1)
        cells = wet[:, 0].astype(int)
        return (np.bincount(cells, weights=area*depth, minlength=len(stage)),
                np.bincount(cells, weights=area, minlength=len(stage)))

    capacity, _ = integrate(spill)
    capped = np.minimum(stage, spill)
    water, wet_area = integrate(np.where(volume[owner] > 0, capped[owner], ground[corners].min(axis=1))[:, None])
    np.testing.assert_array_less(water, np.minimum(capacity, volume) + 1e-6 + 1e-9 * volume)
    report.update(capacity_m3=float(capacity.sum()), basin_water_below_spill_m3=float(water.sum()))
    a, b, u, v = state["faces"].T
    inner = (b >= 0) & (member[u] | member[v])
    a, b, u, v = a[inner], b[inner], u[inner], v[inner]
    open_edge = ((water[a] > 0) & (water[b] > 0) &
                 (np.minimum(capped[a], capped[b]) > np.minimum(ground[u], ground[v]) + 1e-9))
    adjacent = {}
    for left, right in zip(a[open_edge], b[open_edge]):
        adjacent.setdefault(left, []).append(right)
        adjacent.setdefault(right, []).append(left)
    touching = np.unique(owner[np.any(corners == anchor, axis=1)])
    visited = set()
    for start in touching[(water[touching] > 0) & (capped[touching] > ground[anchor] + 1e-9)]:
        if start in visited:
            continue
        pending, component = [start], []
        visited.add(start)
        while pending:
            cell = pending.pop()
            component.append(cell)
            for other in adjacent.get(cell, ()):
                if other not in visited:
                    visited.add(other)
                    pending.append(other)
        stock = float(water[component].sum())
        if stock > report["retained_at_vertex_m3"]:
            report.update(retained_at_vertex_m3=stock, connected_wet_area_m2=float(wet_area[component].sum()))
    return report


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--run", required=True, type=Path, help="保存原始行星阶段的 seed42 目录")
    args.add_argument("--node", required=True, type=int, choices=SAMPLES)
    args.add_argument("--opening", action="store_true", help="完成二十万年演化与真实开局回放")
    args.add_argument("--output", type=Path)
    options = args.parse_args()
    island, points = SAMPLES[options.node]
    ctx = with_island_profile(_ctx_from_run(str(options.run)), CONFIG_DIR / "watershed_group.toml")
    if ctx.seed != 42:
        args.error("测点属于种子 42")

    profile = ctx.cfg["island"]["watershed"]
    if options.opening:
        formation = dict(watershed_replay=dict(day=85, seconds=7.5 * 3600))
    else:
        formation = dict(watershed_refinement=profile["group_refinement"], watershed_years=profile["weather_years"])
    group = generate(ctx, options.node, steps=4, write=False,
                     sets=["engine.threads=3", "island.local.water_threads=3"],
                     watershed_rock_islands=[island], **formation)
    mesh, = group["watershed_initial"]
    a, b = group["watershed_rock"][0]
    support = a["native_support"] & b["native_support"]
    report = dict(node=options.node, island=island, raw=measure(mesh, points),
                  climate_mm=group["watershed_weather"]["climate_rain_mm"], observed_nodes=int(support.sum()))
    mesh.common_early_rock(a["subgrid"], b["subgrid"])
    before = mesh.state()["nodes"]
    ledger = mesh.condition_exposed_source_rock(a["native_band"], b["native_band"],
                                               group["island_config"]["surface"]["h_star_m"], support)
    after = mesh.state()["nodes"]
    change = after[:, 2] - before[:, 2]
    np.testing.assert_array_equal(change[support == 0], 0.)
    np.testing.assert_array_equal(after[:, 3:], before[:, 3:])
    residual = np.bincount(before[:, 11].astype(int), weights=before[:, 6] * change)
    np.testing.assert_allclose(residual, 0., atol=1e-6)
    report.update(registered=measure(mesh, points), rock_ledger=ledger,
                  maximum_column_residual_m3=float(np.max(abs(residual))))

    if options.opening:
        bed, = group["watershed_beds"]
        water, = group["watershed_replays"]
        assert bed["years"] == 200000 and bed["steps"] >= 800 and abs(bed["residual_m3"]) < 10
        assert water["day"] == 85 and water["seconds"] == 7.5 * 3600
        assert np.isfinite(water["moment_volume"]).all() and (water["moment_volume"] >= 0).all()
        assert abs(water["residual_m3"]) < 1e-5 + 1e-8 * water["input_m3"]
        report.update(formed=measure(bed["terrain"], points), years=bed["years"],
                      rock_budget_residual_m3=bed["residual_m3"],
                      water_budget={k: water[k] for k in ("day", "seconds", "input_m3", "final_m3", "outlet_m3", "residual_m3")})
        if points:
            raster = group["json"]["raster"]
            spacing = raster["res_m"]
            x, z = np.array(raster["origin_km"]) * [1000., -1000.] + spacing / 2
            faces = water["terrain"].flow_surface_geometry(water["moment_stage"], water["moment_volume"],
                                                          water["moment_flow"])
            probes = np.array([[px, pz, island] for px, pz in points])
            sampled = core.watershed_geometry_probe(np.ascontiguousarray(group["height"]),
                np.ascontiguousarray(group["island_id"]), x, z, spacing, faces, probes)
            report["opening"] = [dict(xz=list(p), bed_m=ground, depth_m=max(0., stage-ground))
                                 for p, (ground, stage) in zip(points, sampled)]
            state = water["terrain"].state()
            report["retention"] = [retained_lake(water["terrain"], state, water["moment_stage"], water["moment_volume"], p)
                                   for p in points]
    output = json.dumps(report, indent=2, ensure_ascii=False)
    if options.output:
        options.output.write_text(output + "\n", encoding="utf8")
    print(output, flush=True)


if __name__ == "__main__":
    main()
