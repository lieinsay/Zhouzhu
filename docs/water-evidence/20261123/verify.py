"""从归档原图与逐日量测独立复核开局、平水、枯水和可见性。"""
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image, ImageDraw


EVIDENCE = Path(__file__).resolve().parent


def verify_weather(data):
    path = EVIDENCE / "6068-evaluation-noons.npz"
    assert sha256(path.read_bytes()).hexdigest() == data["seasonal_array_sha256"]
    series = data["full_6068"]
    with np.load(path, allow_pickle=False) as obs:
        days = obs["day"]
        flow = obs["gauge_m3s"]
        np.testing.assert_array_equal(days, np.arange(1008, 2016))
        assert (flow > 0).sum() == series["positive_noons"]
        assert (obs["path_gt3_m"] > 0).sum() == series["noons_with_any_gt3m"]
        offsets = {
            "normal": np.abs(flow - np.median(flow)).argmin(),
            "dry": np.convolve(flow, np.ones(30) / 30, "valid").argmin() + 15,
            "peak": flow.argmax(),
        }
        for phase, offset in offsets.items():
            chosen = series["selected"][phase]
            assert days[offset] == chosen["day"]
            for key in ("width_m", "section_max_depth_m", "gauge_m3s", "path_gt3_m"):
                np.testing.assert_allclose(obs[key][offset], chosen[key], rtol=1e-10)
        assert (obs["visible_pocket_control_stock_m3"] > 1e-8).sum() == (
            series["pockets"]["patches"]["visible_bank"]["wet_noons"]
        )


def verify_pixels(data):
    displayed = (EVIDENCE / "6068-opening.png").read_bytes()
    measurement = data["pixels"]
    frames = [displayed]
    with ZipFile(EVIDENCE / "6068-render-controls.zip") as controls:
        raw = json.loads(controls.read("result.json"))
        for key in ("reference", "repeat"):
            frames.append(controls.read(key + ".png"))
    for name, frame in zip(("on", "reference", "repeat"), frames):
        assert sha256(frame).hexdigest() == measurement["image_hashes"][name]
    visible, hidden, repeated = (
        np.asarray(Image.open(BytesIO(frame)).convert("RGB"), dtype=np.int16) for frame in frames
    )
    height, width = visible.shape[:2]
    scale = 4
    coverage = Image.new("L", (width * scale, height * scale))
    draw = ImageDraw.Draw(coverage)
    for triangle in raw["target_screen_triangles"]:
        draw.polygon([tuple(scale * v for v in p) for p in triangle], fill=255)
    fraction = np.asarray(coverage).reshape(height, scale, width, scale).mean(axis=(1, 3)) / 255
    target = fraction >= .75
    from_hidden = visible - hidden
    again_from_hidden = repeated - hidden
    signal = np.minimum(abs(from_hidden).max(axis=2), abs(again_from_hidden).max(axis=2))
    noise = abs(visible - repeated).max(axis=2)
    consistent = np.sum(from_hidden.astype(np.int32) * again_from_hidden, axis=2) > 0
    changed = target & consistent & (signal >= 16) & (signal >= 2 * noise + 2)
    assert target.sum() == measurement["patch"]["pixels"]
    assert changed.sum() == measurement["patch"]["water_toggle_effect_pixels_by_minimum_dn"]["16"]
    np.testing.assert_array_equal(measurement["eye"], measurement["original_first_eye"])
    assert measurement["clock"] == [85, 7.5] and measurement["weather"] == "大雨"
    assert len(measurement["original_probe_pixels"]) == 3
    for point in measurement["original_probe_pixels"]:
        assert changed[point["y"], point["x"]]


def longest_deep_run(distance, depth):
    """沿已量得的河床纵断面线性内插深度阈值的交点。"""
    start = None
    longest = 0.
    for index, (left, right) in enumerate(zip(depth[:-1], depth[1:])):
        a, b = distance[index:index + 2]
        if max(left, right) <= 3.:
            start = None
            continue
        if start is None or left <= 3.:
            start = a if left > 3. else a + (b-a) * (3.-left) / (right-left)
        end = b if right > 3. else a + (b-a) * (3.-left) / (right-left)
        longest = max(longest, end-start)
        if right <= 3.:
            start = None
    return longest


def connected_deep_edges(obs, exclude_lake):
    """只连接两侧都淹没到三米以上且实际过水的相邻断面。"""
    bed = obs["edge_beds_m"]
    low = bed.min(axis=1)
    high = bed.max(axis=1)
    available = obs["edge_low_water_head_m"] - 3. - low
    deep = (available > 0) & obs["edge_both_wet"] & (abs(obs["edge_signed_flux_m3s"]) > 1e-10)
    if exclude_lake:
        deep &= ~obs["edge_lake_mask"]
    ids = np.flatnonzero(deep)
    if not len(ids):
        return 0.
    fraction = np.minimum(1., np.divide(np.maximum(0., available), high-low, out=np.ones_like(low), where=high>low))
    mid = np.where(bed[:, 0] <= bed[:, 1], .5 * fraction, 1. - .5 * fraction)
    points = obs["edge_xz_a"] + mid[:, None] * (obs["edge_xz_b"] - obs["edge_xz_a"])
    groups = np.split(ids, np.flatnonzero(np.diff(ids) > 1) + 1)
    return max(np.linalg.norm(np.diff(points[group], axis=0), axis=1).sum() for group in groups)


def lake_width(rows, minimum_depth):
    """在原始纵坐标和水位上重新裁切，取最长的单条连续湿宽。"""
    intervals = []
    for left, right, bed_left, bed_right, surface, wet in rows:
        dl = surface - bed_left - minimum_depth
        dr = surface - bed_right - minimum_depth
        if not wet or max(dl, dr) <= 0:
            continue
        if min(dl, dr) < 0:
            shoreline = left + (right-left) * dl / (dl-dr)
            if dl > 0:
                right = shoreline
            else:
                left = shoreline
        intervals.append((left, right))
    longest = 0.
    end = -np.inf
    for left, right in sorted(intervals):
        if left > end + 1e-6:
            start = left
        end = max(end, right)
        longest = max(longest, end-start)
    return longest


def verify_wet_island(records):
    control = records["wet_control"]
    path = EVIDENCE / "4398-ordinary-river.npz"
    assert sha256(path.read_bytes()).hexdigest() == control["ordinary_profile_sha256"]
    phase = "antecedent-normal-observed-7d-10800s"
    result = next(r for r in control["ordinary_outside_lake_surveys"] if r["label"] == phase)
    native = control["bathymetry_and_connected_depth"][0]["gates"]["measurements"]
    interfaces = next(r for r in native if r["label"] == phase)
    with np.load(path, allow_pickle=False) as obs:
        depth = obs["wet_depth_m"]
        for key, series in (("full_path", depth), ("outside_registered_lake", np.where(obs["lake_envelope"], 0., depth))):
            np.testing.assert_allclose(longest_deep_run(obs["distance_m"], series), result[key]["continuous_gt3_m"])
        for exclude, key in ((False, "physical_gates"), (True, "excluding_large_lake_controls")):
            np.testing.assert_allclose(connected_deep_edges(obs, exclude), interfaces[key]["certified_along_route_m"])
        floor, crest = (np.flatnonzero(np.linalg.norm(obs["xz"] - p, axis=1) < 1e-6) for p in (
            (5675., -15762.5), (5625., -15762.5)
        ))
        assert len(floor) == 1 and len(crest) == 1 and crest[0] > floor[0]
        residual = obs["bed_m"][crest[0]] - obs["bed_m"][floor[0]]
        expected = control["nested_same_basin"]["geometry"]["outside_lake_pool"]
        for grid in ("parent", "fine"):
            np.testing.assert_allclose(residual, expected[grid]["depth_to_lowest_spill_m"], atol=1e-7)
    same_scheme = control["same_opening_scheme"]
    home = records["selected_opening"]["source_physics"]
    for key in ("years", "step", "side_m", "covered_flux_m_s", "specific_yield", "ground_speed_m_s",
                "valley_subdivision", "hydraulic_subdivision", "additional_geomorph_years"):
        assert same_scheme["source"][key] == home[key]
    clipped = {r["day"]: r for r in control["same_scheme_independent_triangle_clipping"]}
    assert set(clipped) == {1326, 1434}
    for observation in same_scheme["dated_snapshots"]:
        np.testing.assert_allclose(observation["below_sill_m3"], clipped[observation["day"]]["actual_below_sill_m3"])
    survey = next(r for r in same_scheme["widths"]["rows"] if r["state"] == "fixed-west-normal-empty-7d-10800s")
    section_file = EVIDENCE / "4398-same-scheme-lake-cuts.npz"
    assert sha256(section_file.read_bytes()).hexdigest() == control["same_scheme_lake_cuts_sha256"]
    with np.load(section_file, allow_pickle=False) as sections:
        for depth in (0, 1, 3):
            measured = lake_width(sections[f"section_{depth}"], depth + float(sections["margin_m"]))
            np.testing.assert_allclose(measured, survey["widths"][str(float(depth))]["maximum_contiguous_cross_width_m"], atol=1e-6)
    same_flow = next(r for r in control["same_scheme_flow"][0]["phases"] if r["phase"] == "normal")
    flux_file = EVIDENCE / "4398-same-scheme-ordinary.npz"
    assert sha256(flux_file.read_bytes()).hexdigest() == control["same_scheme_profile_sha256"]
    with np.load(flux_file, allow_pickle=False) as obs:
        for exclude, key in ((False, "whole"), (True, "outside_lake")):
            np.testing.assert_allclose(connected_deep_edges(obs, exclude), same_flow[key]["interfaces"]["certified_along_route_m"])
    first = control["basin_formation_at_the_same_lake"]
    by_step = {r["step_years"]: r for r in first if "-r8-" in r["case"] and "-ranked-" in r["case"]}
    assert set(by_step) == {250, 500}
    assert by_step[250]["initial_sha256"] == by_step[500]["initial_sha256"]
    assert by_step[250]["support_sha256"] == by_step[500]["support_sha256"]


def verify_cases(data):
    assert len(data["opening"]) == 3
    for case in data["opening"]:
        assert len(case["wet_intervals_m"]) == 1
        start, end = case["wet_intervals_m"][0]
        np.testing.assert_allclose(end-start, case["width_m"], rtol=1e-9)
        assert len(case["visible_probe_distances_m"]) == 3
    reference = data["independent_replay"]["section"]
    np.testing.assert_allclose(reference["total_wet_width_m"], data["opening"][0]["width_m"], atol=1e-8, rtol=0)
    np.testing.assert_allclose(reference["maximum_depth_m"], data["opening"][0]["depth_m"], atol=1e-8, rtol=0)
    plan = data["independent_sampling"]
    scheduled = sorted(map(tuple, plan["six_new_region_rule"]["cases"]))
    assert scheduled == sorted((c["seed"], c["node"]) for c in plan["new_regions"])
    assert all(c["formed_outlet"] is not None for c in plan["new_regions"])
    restarts = data["conservative_water_restarts"]
    assert len(restarts) == 2
    for run in restarts:
        assert abs(run["absolute_surface_volume_transfer_error_m3"]) < 1e-6
        assert abs(run["selected_pore_inventory_total_error_m3"]) < 1e-6
    entire = data["full_6068"]["whole_island_restart"]
    local = next(r for r in restarts if r["bed"] == entire["bed"])
    assert entire["complete_island"] and entire["modeled_km2"] > 700
    for phase in ("dry", "normal"):
        for key in ("width_m", "section_depth_m", "gauge_m3s", "lake_below_sill_m3"):
            np.testing.assert_allclose(entire["measurements"][phase][key], local["measurements"][phase][key], rtol=1e-8)


if __name__ == "__main__":
    records = json.loads((EVIDENCE / "measurements.json").read_text(encoding="utf8"))
    verify_weather(records)
    verify_pixels(records)
    verify_wet_island(records)
    verify_cases(records)
    print("三种开局、1008 个正午、原镜头像素、湿岛河塘、跨岛登记与库存交接复核通过")
