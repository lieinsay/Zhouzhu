"""六日逐湖扫描全部岸环两侧和登记的入湖机位。原始双点判据与连续床复查分栏报告。"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from audit_body3d import DAYS, ROOT, WORK


def band(loops):
    """世界原点对齐的 2 m 格。逐段算点到线距离，含首尾闭合边及内环。"""
    lines = [np.asarray(line, dtype=float) for line in loops if len(line) > 1]
    points = np.vstack(lines)
    lo = np.floor((points.min(axis=0) - 32.) / 2).astype(int)
    hi = np.ceil((points.max(axis=0) + 32.) / 2).astype(int)
    mask = np.zeros((hi[1]-lo[1]+1, hi[0]-lo[0]+1), dtype=bool)
    for line in lines:
        for a, b in zip(line, np.roll(line, -1, axis=0)):
            x0, z0 = np.ceil((np.minimum(a, b) - 32.) / 2).astype(int) - lo
            x1, z1 = np.floor((np.maximum(a, b) + 32.) / 2).astype(int) - lo
            z, x = np.ogrid[z0:z1+1, x0:x1+1]
            dx, dz = b - a
            u, v = (x+lo[0])*2-a[0], (z+lo[1])*2-a[1]
            t = np.clip((u*dx + v*dz) / max(dx*dx + dz*dz, 1.e-18), 0., 1.)
            mask[z0:z1+1, x0:x1+1] |= (u-dx*t)**2 + (v-dz*t)**2 <= 32.**2
    return grid(mask, lo * 2.)


def grid(mask, origin):
    rows, cols = mask.nonzero()
    xy = np.column_stack((cols, rows))*2. + origin
    index = np.full(mask.shape, -1, dtype=np.int32)
    index[rows, cols] = np.arange(len(rows))
    pairs = []
    for left, right in ((index[:, :-1], index[:, 1:]), (index[:-1], index[1:])):
        both = (left >= 0) & (right >= 0)
        pairs.append(np.stack((left[both], right[both])))
    return xy, np.hstack(pairs)


def inspect(body, state, name, mesh):
    xy, (i, j) = mesh
    # 实床、解析坡度、河段、水面、带符号水深、实际静水湖、重叠湖数（取最大水位之前计数）
    data = body.survey_shores(xy, state)
    if not np.isfinite(data).all():
        raise ValueError("岸带出现非有限值")
    d = data[:, 4]
    change = (d[i] > 0.) != (d[j] > 0.)
    p, q = i[change], j[change]
    wet, dry = np.where(d[p] > 0., p, q), np.where(d[p] > 0., q, p)
    hit = (d[wet] > .25) & (data[wet, 1] < 55.)
    a, b = wet[hit], dry[hit]
    # 双点本身会命中真岸坡（2 m 上升 0.25 m 的平均坡度仅 7.13°）。
    # 保持原始计数，另在每条命中边上二分定位实际干湿分界至 1 mm 以内。
    left, right = xy[a].copy(), xy[b].copy()
    w, h = data[a].copy(), data[b].copy()
    if len(a):
        for _ in range(11):
            mid = .5*(left+right)
            m = body.survey_shores(mid, state)
            water = m[:, 4] > 0.
            left[water], w[water] = mid[water], m[water]
            right[~water], h[~water] = mid[~water], m[~water]
    residual = w[:, 3]-h[:, 0]
    cutoff = w[:, 4] > .25
    pairs = np.column_stack((xy[a], xy[b], data[a, 1:6], data[b, 0], data[b, 4],
                             left, w[:, 4], residual, cutoff))
    return dict(day=state.day, zone=name, points=len(xy), neighbors=len(i), transitions=len(wet),
                raw_hits=len(a), submerged_dry_end=int(np.sum(data[a, 3] > data[b, 0])),
                cutoff=int(cutoff.sum()), max_edge_depth_m=float(w[:, 4].max(initial=0.)),
                overlaps=int(np.sum(data[:, 6] > 1))), pairs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sample", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--days", nargs="+", type=int, default=DAYS)
    args = parser.parse_args()
    sample = args.sample.resolve()
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(sample / "native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    assert Path(_core.__file__).parent == sample / "native"
    raw = (sample / "island-1.zib").read_bytes()
    body, _ = _core.IslandBody3D.deserialize_zib1(raw)
    src = json.loads((sample / "sources.json").read_bytes())["runs"]["seed42-body3d"]
    group = WORK / "baseline/groups" / str(body.node_id)
    stamp = json.loads((group / "stamp.json").read_bytes())["run"]["island_sha1"]
    path = group / "watershed/weather.bin"
    weather = published_weather(Archive(path, b"ZWW1", body.node_id, stamp))
    lakes = body.summary()["lakes"]
    assert len(lakes) == 30
    p = src["review"]["points"][3]
    zones = {"station4": grid(np.ones((151, 151), bool), [p["x"]-150., p["z"]-150.])}
    curves = []
    for lake in lakes:
        zones[str(lake["id"])] = band(lake["shore_loops"])
        curves.append({k: lake[k] for k in ("id", "level_curve_m", "area_curve_m2", "vol_curve_m3",
                                            "natural_flood_ceiling_m", "max_volume_m3")})
    failed = set()
    if any(min(np.diff(c["level_curve_m"])) <= 0 or min(np.diff(c["area_curve_m2"])) < 0 or
           min(np.diff(c["vol_curve_m3"])) <= 0 or c["vol_curve_m3"][7] != c["max_volume_m3"] for c in curves):
        failed.add("integrals")
    rows, days = [], []
    fields = "wet_x wet_z dry_x dry_z slope_deg reach stage depth lake dry_bed dry_signed_depth edge_x edge_z edge_depth edge_head_minus_bed cutoff"
    with ThreadPoolExecutor(max_workers=10) as pool, args.report.with_suffix(".csv").open("w", encoding="utf-8") as csv:
        csv.write("day,zone," + fields.replace(" ", ",") + "\n")
        for day in args.days:
            state = body.solve_water_moment(weather, day, 27000)[0]
            stages = np.array(state.lake_stage_m)
            if not np.isfinite(stages).all() or any(y > c["natural_flood_ceiling_m"] + 1.e-6 for y, c in zip(stages, curves)):
                failed.add("stage")
            futures = [pool.submit(inspect, body, state, name, mesh) for name, mesh in
                       sorted(zones.items(), key=lambda it: -len(it[1][0]))]
            current = []
            for future in futures:
                row, pairs = future.result()
                current.append(row)
                np.savetxt(csv, pairs, fmt=f"{day},{row['zone']}," + ",".join(["%.14g"] * pairs.shape[1]))
            rows.extend(current)
            totals = {key: sum(r[key] for r in current if r["zone"] != "station4")
                      for key in ("points", "neighbors", "transitions", "raw_hits", "submerged_dry_end", "cutoff", "overlaps")}
            print(day, totals, "station4", next(r for r in current if r["zone"] == "station4"), flush=True)
            days.append(dict(day=day, **totals, stages=stages.tolist()))
    # 双点命中全部留档。验收只计亚毫米分界的湿端仍保留超过 25 cm 水柱的边。
    for key in ("cutoff", "overlaps"):
        if any(r[key] for r in rows):
            failed.add(key)
    report = dict(sha256=hashlib.sha256(raw).hexdigest(), weather_sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                  seconds=27000, grid_m=2, shore_buffer_m=32, bisection_steps=11, max_bracket_m=2/2048,
                  depth_threshold_m=.25, slope_below_deg=55, levels=curves, rows=rows, days=days, failed=sorted(failed))
    args.report.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", "utf-8")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
