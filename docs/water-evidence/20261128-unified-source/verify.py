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
from skyisle_gen.island import generate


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


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--run", required=True, type=Path, help="保存原始行星阶段的 seed42 目录")
    args.add_argument("--node", required=True, type=int, choices=SAMPLES)
    args.add_argument("--opening", action="store_true", help="完成二十万年演化与真实开局回放")
    args.add_argument("--output", type=Path)
    options = args.parse_args()
    island, points = SAMPLES[options.node]
    ctx = _ctx_from_run(str(options.run))
    if ctx.seed != 42:
        args.error("测点属于种子 42")

    profile = [
        "watershed.regional_folds=true", "watershed.fold_coupled=true", "watershed.fold_inherited_phase=true",
        "watershed.fold_growth_years=100000", "surface.karst=1", "surface.window_yr=200000", "surface.dt_yr=250",
        "local.loose_repose=1", "local.submerged_bedload=1", "local.passage_side_m=1.21",
        "local.passage_manning_n=0.035", "local.covered_flux_m_s=0.0000065", "local.survey_wetted_width=1",
        "local.lateral_mode=2", "local.lateral_ratio=1", "local.lateral_support_m=100", "local.water_threads=3",
    ]
    formation = {}
    if options.opening:
        formation = dict(watershed_formation_spinup=3, watershed_detail_refinement=4, watershed_replay=dict(
            day=85, seconds=7.5 * 3600, max_step_seconds=10800., specific_yield=.2,
            ground_speed_m_s=230. / 3600.,
            seep_m_day=[0., np.sqrt(1e-9 * 6e-6) * 86400., np.sqrt(1.66e-10 * 1.06e-8) * 86400., .03, .03, 0.]))
    group = generate(ctx, options.node, steps=4, write=False,
                     sets=["island." + entry for entry in profile] + ["engine.threads=3"],
                     watershed_rock_islands=[island], watershed_refinement=2, watershed_years=6, **formation)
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
    output = json.dumps(report, indent=2, ensure_ascii=False)
    if options.output:
        options.output.write_text(output + "\n", encoding="utf8")
    print(output, flush=True)


if __name__ == "__main__":
    main()
