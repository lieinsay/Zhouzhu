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
SAMPLES_BY_SEED = {42: SAMPLES, 2026: {6312: (0, [(12150., 16650.), (8500., 16900.)])}}


def boundary_discharge(state, flux):
    """当刻穿过真实水力网格边界的有向面流量。单条边长与河道横断湿宽分别量取。"""
    faces = state["faces"]
    flux = np.asarray(flux)
    if len(flux) != len(faces) or not np.isfinite(flux).all():
        raise ValueError("缺少当刻的水力面流量")
    boundary = np.flatnonzero(faces[:, 1] < 0)
    q = flux[boundary]
    outgoing = np.flatnonzero(q > 0.)
    result = dict(boundary_faces=len(boundary), outflow_faces=len(outgoing),
                  surface_outflow_m3_s=float(q[q > 0.].sum()), surface_inflow_m3_s=float((-q[q < 0.]).sum()))
    if len(outgoing):
        face = boundary[outgoing[np.argmax(q[outgoing])]]
        ends = state["nodes"][faces[face, 2:4], :2]
        result["strongest_outlet_face"] = dict(midpoint_xz_m=ends.mean(axis=0).tolist(),
                                               edge_length_m=float(np.linalg.norm(ends[1] - ends[0])),
                                               outflow_m3_s=float(flux[face]))
    return result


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


def locate_point(state, point):
    """取固定世界坐标上的岩土及所有相接三角形，兼容点落在共享边或顶点上。"""
    nodes = state["nodes"]
    triangles = state["triangles"]
    xy = nodes[:, :2]
    near = np.all(np.abs(xy - point) <= 2 * state["source_res"], axis=1)
    candidates = np.flatnonzero(near[triangles[:, :3]].all(axis=1))
    vertices = triangles[candidates, :3]
    a, b, c = xy[vertices].transpose(1, 0, 2)
    ab, ac, ap = b - a, c - a, point - a

    def cross(u, v):
        return u[:, 0] * v[:, 1] - u[:, 1] * v[:, 0]

    det = cross(ab, ac)
    wb, wc = cross(ap, ac) / det, cross(ab, ap) / det
    weights = np.column_stack((1. - wb - wc, wb, wc))
    inside = np.flatnonzero(weights.min(axis=1) >= -1e-9)
    if not len(inside):
        raise ValueError(f"测点 {point} 落在地形三角网之外")
    first = inside[0]
    rock, soil = weights[first] @ nodes[vertices[first], 2:4]
    return candidates[inside], float(rock), float(soil)


def point_basin(mesh, state, point):
    touching_faces, rock, soil = locate_point(state, np.asarray(point))
    # 三角面内任意点都能沿下坡直达最低角。通往外界的最低水头还须越过测点自身。
    corners = np.unique(state["triangles"][touching_faces, :3])
    anchor = int(corners[np.argmin(state["nodes"][corners, 2:4].sum(axis=1))])
    return touching_faces, rock, soil, mesh.depression_at(anchor)


def lakes_in_point_basin(mesh, state, point, lakes):
    """从整岛实测中找出原测点所在溢口内的水面，原点在观测时可以是干岸。"""
    _, rock, soil, basin = point_basin(mesh, state, point)
    spill = basin["spill_level_m"]
    if rock + soil >= spill - 1e-9:
        return []
    inside = np.zeros(len(state["nodes"]), dtype=bool)
    inside[basin["nodes"]] = True
    triangles = state["triangles"]
    # 水面编号是其首个有效源三角面的编号。同高的两个独立洼地仍须根据所属地形区分。
    bodies = [lake for lake in lakes if abs(lake["spill_m"]-spill) < 1e-7
              and inside[triangles[lake["id"], :3]].any()]
    return sorted(bodies, key=lambda lake: -lake["volume_m3"])


def retained_lake(mesh, state, stage, volume, point):
    """按固定测点所在的地形洼地、真实水头和过水边积分坎下库存。"""
    nodes = state["nodes"]
    ground = nodes[:, 2] + nodes[:, 3]
    tri = state["triangles"]
    touching_faces, rock, soil, depression = point_basin(mesh, state, point)
    point_ground = rock + soil
    spill = max(point_ground, depression["spill_level_m"])
    report = dict(point=list(point), rock_m=rock, soil_m=soil, ground_m=point_ground, spill_m=spill,
                  relief_m=spill - point_ground, capacity_m3=0., retained_at_point_m3=0.,
                  basin_water_below_spill_m3=0., connected_wet_area_m2=0.)
    if spill <= point_ground + 1e-9 or not len(depression["nodes"]):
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
    touching = np.unique(tri[touching_faces, 3])
    visited = set()
    for start in touching[(water[touching] > 0) & (capped[touching] > point_ground + 1e-9)]:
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
        if stock > report["retained_at_point_m3"]:
            report.update(retained_at_point_m3=stock, connected_wet_area_m2=float(wet_area[component].sum()))
    return report


def columns_at_points(state, alluvium, points):
    """保留成熟基岩及三角网，单独量岩盆高差和原位仍有直接河积标签的层厚。"""
    columns = dict(state, nodes=state["nodes"].copy())
    columns["nodes"][:, 3] = 0.
    bare = core.local_mesh_restore(columns)
    relief = []
    for point in points:
        _, rock, _, basin = point_basin(bare, columns, point)
        relief.append(max(0., basin["spill_level_m"] - rock))
    del bare
    columns["nodes"][:, 3] = alluvium
    return [dict(bedrock_only_relief_m=depth, retained_direct_fluvial_deposit_m=locate_point(columns, np.asarray(p))[2])
            for p, depth in zip(points, relief)]


def sediment_budget(bed, points):
    """地貌末步按成熟洼地的节点控制体计量跨界固体，全程登记仍留在原位的直接河积物。"""
    mesh = bed["terrain"]
    state = mesh.state()
    nodes = state["nodes"]
    alluvium = bed["direct_alluvium_m"]
    np.testing.assert_array_less(alluvium, nodes[:, 3] + 1e-7)
    assert np.all(alluvium >= 0)
    solid_area = nodes[:, 6] * (1. - state["porosity"])
    stored = float(alluvium @ solid_area)
    np.testing.assert_allclose(bed["labeled_solid_added_m3"], bed["labeled_solid_removed_m3"] + stored,
                               rtol=1e-7, atol=1e-5)
    exports = bed["final_bed_solid_out_m3yr"]
    fraction = bed.get("final_sediment_secondary_fraction")
    paths = [(bed["final_sediment_receiver"], exports if fraction is None else exports * (1 - fraction))]
    if fraction is not None:
        paths.append((bed["final_sediment_secondary"], exports * fraction))
    samples = []
    for point, column in zip(points, columns_at_points(state, alluvium, points)):
        _, rock, soil, dep = point_basin(mesh, state, point)
        inside = np.zeros(len(nodes), dtype=bool)
        if rock + soil < dep["spill_level_m"] - 1e-9:
            inside[dep["nodes"]] = True
        incoming = outgoing = 0.
        for receivers, loads in paths:
            dest_inside = (receivers >= 0) & inside[receivers.clip(0)]
            incoming += float(loads[~inside & dest_inside].sum())
            outgoing += float(loads[inside & ~dest_inside].sum())
        samples.append(dict(point=list(point), **column, control_area_m2=float(nodes[inside, 6].sum()),
                            loose_solid_m3=float(nodes[inside, 3] @ solid_area[inside]),
                            stored_direct_alluvium_solid_m3=float(alluvium[inside] @ solid_area[inside]),
                            last_in_m3yr=incoming, last_out_m3yr=outgoing))
    return dict(island_direct_alluvium_solid_m3=stored, samples=samples)


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--run", required=True, type=Path, help="保存该样本原始行星阶段的目录")
    args.add_argument("--node", required=True, type=int, choices=SAMPLES)
    args.add_argument("--opening", action="store_true", help="完成二十万年演化与真实开局回放")
    args.add_argument("--sediment", action="store_true", help="随开局演化追踪原位河积物与最后一步的跨盆输沙")
    args.add_argument("--output", type=Path)
    options = args.parse_args()
    if options.sediment and not options.opening:
        args.error("--sediment 需与 --opening 合用")
    ctx = with_island_profile(_ctx_from_run(str(options.run)), CONFIG_DIR / "watershed_group.toml")
    samples = SAMPLES_BY_SEED.get(ctx.seed, {})
    if options.node not in samples:
        args.error(f"种子 {ctx.seed} 没有登记岛群 {options.node} 的历史测点")
    island, points = samples[options.node]

    profile = ctx.cfg["island"]["watershed"]
    if options.opening:
        formation = dict(watershed_replay=dict(day=85, seconds=7.5 * 3600))
    else:
        formation = dict(watershed_refinement=profile["group_refinement"], watershed_years=profile["weather_years"])
    settings = ["engine.threads=3", "island.local.water_threads=3"]
    if options.sediment:
        settings += ["island.local.trace_direct_alluvium=1", "island.local.record_final_bedload=1"]
    group = generate(ctx, options.node, steps=4, write=False, sets=settings,
                     watershed_rock_islands=[island], **formation)
    mesh, = group["watershed_initial"]
    a, b = group["watershed_rock"][0]
    support = a["native_support"] & b["native_support"]
    report = dict(seed=ctx.seed, node=options.node, island=island, raw=measure(mesh, points),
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
        rain = np.asarray(group["watershed_weather"]["rain_mm"])
        day, seconds = water["day"], water["seconds"]
        rain_at_observation = rain[:day].sum() + rain[day] * seconds / group["watershed_weather"]["day_seconds"]
        report.update(formed=measure(bed["terrain"], points), years=bed["years"],
                      rock_budget_residual_m3=bed["residual_m3"],
                      precipitation_through_observation_mm=float(rain_at_observation),
                      water_budget={k: water[k] for k in ("day", "seconds", "input_m3", "final_m3", "outlet_m3", "residual_m3")})
        surface_stock = float(np.sum(water["moment_volume"], dtype=np.float64))
        assert surface_stock <= water["final_m3"] + 1e-5
        report["water_budget"].update(final_surface_from_cells_m3=surface_stock,
                                    final_subsurface_by_difference_m3=water["final_m3"] - surface_stock)
        if options.sediment:
            report["sediment"] = sediment_budget(bed, points)
        state = water["terrain"].state()
        report["boundary_discharge"] = boundary_discharge(state, water["moment_flow"])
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
            report["retention"] = [retained_lake(water["terrain"], state, water["moment_stage"], water["moment_volume"], p)
                                   for p in points]
            lakes = water["terrain"].retained_lakes(water["moment_stage"], water["moment_volume"], water["moment_flow"])
            report["basin_lakes"] = []
            for point in points:
                bodies = lakes_in_point_basin(water["terrain"], state, point, lakes)
                report["basin_lakes"].append(dict(xz=list(point), count=len(bodies),
                    volume_m3=sum(lake["volume_m3"] for lake in bodies), largest=bodies[:3]))
    output = json.dumps(report, indent=2, ensure_ascii=False)
    if options.output:
        options.output.write_text(output + "\n", encoding="utf8")
    print(output, flush=True)


if __name__ == "__main__":
    main()
