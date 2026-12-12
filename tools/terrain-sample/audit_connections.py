"""6068 岛 1 河湖通路复测。测线和报告均在独立样板目录，读取实际 ZWW1 天气。"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from audit_body3d import DAYS, ROOT, WORK, thalweg_samples


def intervals(mask, s):
    edges = np.flatnonzero(np.diff(np.r_[False, mask, False]))
    return [[round(float(s[i]), 3), round(float(s[j-1]), 3)] for i, j in edges.reshape(-1, 2)]


def trace(body, reach):
    arc = reach["sections"][:, 0]
    s = np.linspace(0., arc[-1], 1 + int(np.ceil(arc[-1] / .5)))
    # 旧版扩展没有沿样条取样接口，保留原站间折线量测以复现旧档。
    if hasattr(body, "river_axis"):
        xy = body.river_axis(reach["id"], s)[:, :2].copy()
    else:
        xy = np.column_stack([np.interp(s, arc, v) for v in thalweg_samples(reach).T])
    return s, xy


def measure(body, summary, traces, state, anchors):
    flows, stages = state.reach_flow_m3s, state.reach_stage_m
    lake_levels, spill = state.lake_stage_m, state.lake_outflow_m3s
    mouths, gaps, lengths = [], [], []
    for r, (s, xy) in zip(summary["reaches"], traces):
        rid = r["id"]
        q = np.interp(s, r["sections"][:, 0], flows[rid])
        depths = body.survey_water(xy, state)[:, 4]
        moving = q > .05
        dry = (depths <= 0) & moving
        if dry.any():
            gaps.append(dict(reach=rid, ephemeral=r["is_ephemeral"], dry_m=intervals(dry, s)))
        lengths.append(dict(reach=rid, ephemeral=r["is_ephemeral"], samples=len(s),
                            moving=int(moving.sum()), wet=int((depths > 0).sum()), dry=int(dry.sum())))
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
            mouths.append(dict(reach=rid, end=end, lake=lid, flow=float(flow),
                               spill_head=lake_levels[lid]-lake["spill_m"], dry_m=gaps_here,
                               terminal_depth=float(depths[0 if outlet else -1]),
                               min_depth=float(depths[part].min()),
                               reverse_m=float(np.diff(h).max(initial=0.)) if not outlet else None))
    fixed = [body.evaluate_water_at(p["x"], p["z"], state)["depth_m"] for p in anchors]
    pool = body.survey_rivers(state, anchors[0]["x"], anchors[0]["z"])["deep_pool"]
    return dict(day=state.day, mouths=mouths, gaps=gaps, lengths=lengths, pool=pool, anchors=fixed)


def reversals(summary, states):
    rows = []
    # 比较同一实床、同一测站。只选择来水及尾水均增加的日期对，逐站检查。
    for i, a in enumerate(states):
        for b in states[i+1:]:
            for low, high in ((a, b), (b, a)):
                q0, q1 = low.reach_flow_m3s, high.reach_flow_m3s
                h0, h1 = low.reach_stage_m, high.reach_stage_m
                for r in summary["reaches"]:
                    k, lid = r["id"], r["into_lake"]
                    if lid < 0 or high.lake_stage_m[lid] <= low.lake_stage_m[lid]:
                        continue
                    drop = np.subtract(h0[k], h1[k])
                    bad = (drop > 1.e-6) & (np.subtract(q1[k], q0[k]) > 0.)
                    for j in np.flatnonzero(bad):
                        rows.append(dict(days=[low.day, high.day], reach=k, station=int(j),
                                         s_m=r["sections"][j, 0], drop_m=drop[j]))
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sample", type=Path, required=True)
    ap.add_argument("--source", type=Path, default=WORK)
    ap.add_argument("--report", type=Path, required=True)
    args = ap.parse_args()
    group = args.source / "baseline/groups/6068"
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
    states = [body.solve_water_moment(weather, d, 27000)[0] for d in DAYS]
    with ThreadPoolExecutor(max_workers=len(DAYS)) as workers:
        rows = list(workers.map(lambda t: measure(body, summary, traces, t, review["points"]), states))
    drops = reversals(summary, states)
    old = {(m["reach"], m["end"], m["lake"]) for m in review["regression"]["mouths"]}
    failures = set()
    for row in rows:
        mouths = row["mouths"]
        if old != {(m["reach"], m["end"], m["lake"]) for m in mouths}:
            failures.add("topology")
        dry = [m for m in mouths if m["flow"] > 0 and m["dry_m"]]
        if dry or row["gaps"]:
            failures.add("gaps")
        if any(m["reverse_m"] and m["reverse_m"] > 1.e-6 for m in mouths):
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
                  days=rows, falling_stage=drops, failed=sorted(failures))
    args.report.write_text(json.dumps(report, indent=2, allow_nan=False), "utf-8")
    print("drops", len(drops), "failed", sorted(failures))
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
