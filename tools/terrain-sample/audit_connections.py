"""6068 岛 1 河湖通路复测。测线和报告均在独立样板目录，读取实际 ZWW1 天气。"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from audit_body3d import DAYS, ROOT, WORK, dry_ditches, parallel_valleys, thalweg_samples


def intervals(mask, s):
    edges = np.flatnonzero(np.diff(np.r_[False, mask, False]))
    return [[round(float(s[i]), 3), round(float(s[j-1]), 3)] for i, j in edges.reshape(-1, 2)]


def trace(body, reach):
    arc = reach["sections"][:, 0]
    s = np.linspace(0., arc[-1], 1 + int(np.ceil(arc[-1] / .5)))
    # 旧版扩展没有沿样条取样接口，保留原站间折线量测以复现旧档。
    if hasattr(body, "river_axis"):
        xy = body.river_axis(reach["id"], s)[:, :2].copy()
        # 自由出口的端盖放在岛外。湿断面量到最后一个陆上采样点，另查切穿余量。
        if reach["down_reach"] < 0 and reach["into_lake"] < 0:
            n = len(s)
            while n and not body.sample_surface(*xy[n-1])["land"]:
                n -= 1
            if not n:
                raise ValueError("整段河道都在岛外")
            s, xy = s[:n], xy[:n]
    else:
        xy = np.column_stack([np.interp(s, arc, v) for v in thalweg_samples(reach).T])
    return s, xy


def lake_tracks(body, summary):
    if not hasattr(body, "lake_profile_path"):
        return {}
    tracks = {}
    for r in summary["reaches"]:
        for end, j in (("into_lake", -1), ("from_lake", 0)):
            lid = r[end]
            if lid < 0:
                continue
            xy = body.river_axis(r["id"], np.array([r["sections"][j, 0]]))[0, :2]
            pts = np.asarray(body.lake_profile_path(lid, *xy))
            tracks[r["id"], end] = np.vstack([
                np.linspace(a, b, 1 + max(1, int(np.ceil(np.linalg.norm(b-a)/.5))))
                for a, b in zip(pts, pts[1:])])
    return tracks


def inlet_shoulders(body, summary):
    # 以常年岸线与母床的交点确定断面，用真实曲线法线在两侧平岸宽端点量坡。
    # 取和 sample_surface 法线相同的中心差分跨度，区分横向滩坡与山谷总坡度。
    rows, submerged = [], []
    for r in summary["reaches"]:
        if r["into_lake"] < 0:
            continue
        spill = summary["lakes"][r["into_lake"]]["spill_m"]
        ground = r["station_ground_m"]
        above = np.flatnonzero(ground > spill)
        if not len(above):
            submerged.append(r["id"])
            continue
        i = above[-1]
        assert i+1 < len(ground), "河口未进入湖盆"
        t = (ground[i]-spill) / (ground[i]-ground[i+1])
        arc = r["sections"][:, 0]
        pos = arc[i] + t*(arc[i+1]-arc[i])
        axis = body.river_axis(r["id"], np.array([pos]))[0]
        width = r["stations"][:, 3]
        half = .5*(width[i] + t*(width[i+1]-width[i]))
        for side in (-1., 1.):
            normal = side * axis[2:]
            xy = axis[:2] + normal * half
            y0, y1 = (body.sample_surface(*(xy + normal*u))["ground_y"] for u in (-.75, .75))
            grade = float(np.degrees(np.arctan2(y1-y0, 1.5)))
            rows.append(dict(reach=r["id"], lake=r["into_lake"], s_m=pos, offset_m=side*half,
                             x=xy[0], z=xy[1], lateral_deg=grade,
                             slope_deg=body.sample_surface(*xy)["slope_deg"]))
    return dict(submerged=submerged, banks=rows)


def measure(body, summary, traces, state, anchors, tracks):
    flows, stages = state.reach_flow_m3s, state.reach_stage_m
    lake_levels, spill = state.lake_stage_m, state.lake_outflow_m3s
    mouths, gaps, lengths = [], [], []
    for r, (s, xy) in zip(summary["reaches"], traces):
        rid = r["id"]
        q = np.interp(s, r["sections"][:, 0], flows[rid])
        survey = body.survey_water(xy, state)
        depths = survey[:, 4]
        moving = q > .05
        # 旧的 0.05 口径保留以便对照。同时核验超过求解器干流量阈值的每个断面。
        active = q > 1.e-4
        dry = (depths <= 0) & active
        flux = np.asarray(flows[rid])
        pairs = np.minimum(flux[1:], flux[:-1]) > 1.e-4
        rise = np.diff(stages[rid])[pairs]
        if dry.any():
            gaps.append(dict(reach=rid, ephemeral=r["is_ephemeral"], dry_m=intervals(dry, s)))
        lengths.append(dict(reach=rid, ephemeral=r["is_ephemeral"], samples=len(s),
                            moving=int(moving.sum()), active=int(active.sum()), wet=int((depths > 0).sum()),
                            dry=int(dry.sum()), pairs=int(pairs.sum()), rises=int((rise > 1.e-6).sum()),
                            max_rise_m=float(rise.max(initial=0.))))
        for end in ("from_lake", "into_lake"):
            lid = r[end]
            if lid < 0:
                continue
            outlet = end == "from_lake"
            lake = summary["lakes"][lid]
            origin = lake["outlet_crest_s_m"] if outlet else s[-1]
            part = (s <= origin+150.) if outlet else (s >= origin-150.)
            flow = spill[lid] if outlet else q[-1]
            gaps_here = intervals(part & (depths <= 0) & (q > 0.), s)
            h = np.array(stages[rid])
            core = tracks.get((rid, end))
            minimum = None
            if core is not None:
                minimum = float(body.water_profile(core, state)[:, 3].min())
                if not outlet:
                    above = np.flatnonzero(r["station_ground_m"] > lake["spill_m"])
                    j = min(above[-1]+1 if len(above) else 0, len(h)-1)
                    minimum = min(minimum, float(depths[s >= r["sections"][j, 0]].min()))
            rise, under, arrival = None, None, None
            if core is not None:
                # 入湖沿整段深泓，出湖从湖内至堰后 150 米，检查站间支流、溢口与湖湾的接缝。
                # 流动样本的干断单独计入 gaps，静水湾沿用湖水位。
                section = survey[part] if outlet else survey
                level = section[:, 3]
                wet = section[:, 4] > 0.
                increase = np.where(wet, level - np.minimum.accumulate(np.where(wet, level, np.inf)), 0.)
                rise = float(increase.max(initial=0.))
                if outlet:
                    h = h[r["sections"][:, 0] <= origin+150.]
                else:
                    under = float(np.max(lake_levels[lid]-level[wet], initial=0.))
                    arrival = float(abs(level[-1]-lake_levels[lid]))
            mouths.append(dict(reach=rid, end=end, lake=lid, flow=float(flow),
                               profile_rise_m=rise, below_lake_m=under, terminal_error_m=arrival,
                               spill_head=lake_levels[lid]-lake["spill_m"], dry_m=gaps_here,
                               terminal_depth=float(depths[0 if outlet else -1]),
                               min_depth=float(depths[part].min()), core_min_depth=minimum,
                               reverse_m=float(np.diff(h).max(initial=0.)) if not outlet or core is not None else None))
    fixed = [body.evaluate_water_at(p["x"], p["z"], state)["depth_m"] for p in anchors]
    pool = body.survey_rivers(state, anchors[0]["x"], anchors[0]["z"])["deep_pool"] if anchors else {}
    return dict(day=state.day, seconds=state.seconds, mouths=mouths, gaps=gaps, lengths=lengths, pool=pool, anchors=fixed)


def reversals(summary, states):
    rows = []
    # 比较同一实床、同一测站。只选择来水及尾水均增加的日期对，逐站检查。
    for i, a in enumerate(states):
        for b in states[i+1:]:
            for low, high in ((a, b), (b, a)):
                q0, q1 = low.reach_flow_m3s, high.reach_flow_m3s
                h0, h1 = low.reach_stage_m, high.reach_stage_m
                for r in summary["reaches"]:
                    k = r["id"]
                    arc = r["sections"][:, 0]
                    for end in ("into_lake", "from_lake"):
                        lid = r[end]
                        if lid < 0 or high.lake_stage_m[lid] <= low.lake_stage_m[lid]:
                            continue
                        drop = np.subtract(h0[k], h1[k])
                        bad = (drop > 1.e-6) & (np.subtract(q1[k], q0[k]) > 0.)
                        if end == "from_lake":
                            bad &= arc <= summary["lakes"][lid]["outlet_crest_s_m"]+150.
                        for j in np.flatnonzero(bad):
                            # 解回水时，每站的下游边界为下一站。在有侧向入流或地下
                            # 分流的河道，本站来水增大不保证下游各站来水也在增大。
                            dv = np.subtract(q1[k][j:], q0[k][j:])
                            tail = r["into_lake"]
                            dh = high.lake_stage_m[tail] - low.lake_stage_m[tail] if tail >= 0 else None
                            j1 = min(j+1, len(arc)-1)
                            rows.append(dict(days=[low.day, high.day], seconds=[low.seconds, high.seconds],
                                             reach=k, station=int(j), end=end, lake=lid, s_m=arc[j],
                                             drop_m=drop[j], below_m=h1[k][j1]-h0[k][j1],
                                             min_downstream_dq_m3s=float(dv.min()), tailwater_dh_m=dh))
    return rows


def backwater_changes(raw):
    """保留全部双日命中。仅在下一站水位及实际下游强迫同时降低时，单列为回水变化。"""
    return [m for m in raw if m["below_m"] < 0 and
            (m["min_downstream_dq_m3s"] < 0 or (m["tailwater_dh_m"] or 0) < 0)]


def lake_mapping(summary, reference):
    centers = np.array([l["center"] for l in reference["lakes"]])
    ids = [int(np.argmin(np.linalg.norm(centers-l["center"], axis=1))) for l in summary["lakes"]]
    if sorted(ids) != list(range(len(centers))):
        raise ValueError("新旧湖盆中心不能一一对应")
    return ids


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sample", type=Path, required=True)
    ap.add_argument("--source", type=Path, default=WORK)
    ap.add_argument("--reference", type=Path, help="旧样板岛体，按湖盆中心匹配库容排序变化")
    ap.add_argument("--report", type=Path, required=True)
    args = ap.parse_args()
    # 阶段六封存的同源底包在 original 下，连通拓扑以阶段六交付版登记为准。
    original = args.source / "original" if (args.source / "original/baseline").is_dir() else args.source
    group = original / "baseline/groups/6068"
    native = (args.sample / "native").resolve()
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(native))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    assert Path(_core.__file__).parent == native
    sig = json.loads((group / "stamp.json").read_bytes())["run"]["island_sha1"]
    path = group / "watershed/weather.bin"
    weather = published_weather(Archive(path, b"ZWW1", 6068, sig))
    data = (args.sample / "island-1.zib").read_bytes()
    body, ms = _core.IslandBody3D.deserialize_zib1(data)
    assert (body.seed, body.node_id, body.island_id) == (42, 6068, 1)
    review = json.loads((args.source / "game/groups/6068/terrain_review.json").read_bytes())
    assert review["island_sha1"] == sig and len(review["points"]) == 4
    summary = body.summary()
    traces = [trace(body, r) for r in summary["reaches"]]
    tracks = lake_tracks(body, summary)
    states = [body.solve_water_moment(weather, d, 27000)[0] for d in DAYS]
    with ThreadPoolExecutor(max_workers=len(DAYS)) as workers:
        rows = list(workers.map(lambda t: measure(body, summary, traces, t, review["points"], tracks), states))
    raw = reversals(summary, states)
    changes = backwater_changes(raw)
    drops = [m for m in raw if m not in changes]
    ids = list(range(len(summary["lakes"])))
    if args.reference:
        baseline, _ = _core.IslandBody3D.deserialize_zib1(args.reference.read_bytes())
        ids = lake_mapping(summary, baseline.summary())
    old = {(m["reach"], m["end"], m["lake"]) for m in review["regression"]["mouths"]}
    failures = set()
    geometry = {}
    if tracks:
        reaches = summary["reaches"]
        dates = {s.day:s for s in states}
        geometry["shoulders"] = inlet_shoulders(body, summary)
        slopes = [p["lateral_deg"] for p in geometry["shoulders"]["banks"]]
        if not slopes or min(slopes) < 1. or max(slopes) > 4.:
            failures.add("inlet_shoulders")
        geometry["ditches"] = dry_ditches(body, reaches, dates[72])
        geometry["parallel"] = parallel_valleys(body, reaches, dates[85])
        geometry["min_radius_width"] = 1./max(np.max(abs(r["stations"][:, 3]*r["sections"][:, 4])) for r in reaches)
        if geometry["ditches"]["false_water"] or not geometry["ditches"]["tested"] or geometry["parallel"]:
            failures.add("valleys")
        if geometry["min_radius_width"] < 2.2:
            failures.add("bends")
    for row in rows:
        mouths = row["mouths"]
        if old != {(m["reach"], m["end"], ids[m["lake"]]) for m in mouths}:
            failures.add("topology")
        dry = [m for m in mouths if m["flow"] > 0 and m["dry_m"]]
        if tracks and any(m["flow"] > 0 and m["core_min_depth"] <= 0. for m in mouths):
            failures.add("lake_core")
        if tracks and row["day"] == 72 and any(m["flow"] > 0 and m["end"] == "into_lake" and
                m["core_min_depth"] < .35 for m in mouths):
            failures.add("inlet_to_core")
        if dry or row["gaps"]:
            failures.add("gaps")
        if any(v is not None and v > 1.e-6 for m in mouths for v in (
                m["reverse_m"], m["profile_rise_m"], m["below_lake_m"], m["terminal_error_m"])):
            failures.add("reverse")
        if row["day"] == 72 and (row["anchors"][3] < .35 or
                any(m["end"] == "into_lake" and m["flow"] > 0 and m["terminal_depth"] < .35 for m in mouths)):
            failures.add("inlet_depth")
        if min(row["pool"].values()) <= 0:
            failures.add("pool")
        print(row["day"], "dry mouths", len(dry), "broken reaches", len(row["gaps"]),
              "pool/inlet", round(row["anchors"][0], 3), round(row["anchors"][3], 3))
    if drops:
        failures.add("falling_stage")
    report = dict(bytes=len(data), decode_ms=ms, sha256=hashlib.sha256(data).hexdigest(),
                  weather_sha256=hashlib.sha256(path.read_bytes()).hexdigest(), year=0, seconds=27000,
                  axis="spline" if hasattr(body, "river_axis") else "station chords",
                  geometry=geometry, days=rows, old_lake_ids=ids, raw_reversals=raw,
                  backwater_changes=changes, falling_stage=drops, failed=sorted(failures))
    args.report.write_text(json.dumps(report, indent=2, allow_nan=False), "utf-8")
    print("drops", len(drops), "failed", sorted(failures))
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
