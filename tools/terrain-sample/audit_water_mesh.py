"""核验网页实际导出的共边、河湖过渡带面质量和沿河湿边。"""
import argparse
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from audit_body3d import ROOT, DAYS, WORK


def quality(summary, points, triangles):
    # 8 m 空间桶按中心距加半对角线。向外多一在岸采样间距，覆盖穿过缓冲区的面。
    low = points.min(axis=0) - 8.
    mask = np.zeros(tuple(np.ceil((points.max(axis=0)-low)/8).astype(int)+2), bool)

    def mark(x, z, radius):
        i, j = ((np.array([x, z]) - low) / 8).astype(int)
        n = int(np.ceil(radius/8))+2
        u = slice(max(0, i-n), min(mask.shape[0], i+n+1))
        v = slice(max(0, j-n), min(mask.shape[1], j+n+1))
        a, b = np.ogrid[u, v]
        mask[u, v] |= ((a+.5)*8+low[0]-x)**2+((b+.5)*8+low[1]-z)**2 <= (radius+12)**2

    for lake in summary['lakes']:
        for loop in lake["shore_loops"]:
            for x, z in loop:
                mark(x, z, 40.)
    for r in summary["reaches"]:
        if r["into_lake"] >= 0:
            h = summary["lakes"][r["into_lake"]]["spill_m"]
            for p, y in zip(r["stations"][::-1], r["station_ground_m"][::-1]):
                mark(*p[:2], 150.)
                if y > h:
                    break
        if r["from_lake"] >= 0:
            s = summary["lakes"][r["from_lake"]]["outlet_crest_s_m"]
            mark(*r["stations"][np.argmin(abs(r["sections"][:, 0]-s)), :2], 150.)
            mark(*r["stations"][0, :2], 150.)
    check = mask[tuple(((points-low)/8).astype(int).T)]
    tri = points[triangles[check[triangles].any(axis=1)]]
    lens = np.linalg.norm(tri-np.roll(tri, 1, axis=1), axis=2)
    a, b, c = np.sort(lens, axis=1).T
    angle = np.degrees(np.arccos(np.clip((b*b+c*c-a*a)/(2*b*c), -1., 1.)))
    bad = (angle < 25.) | (c > 8.)
    return dict(triangles=len(c), max_edge=float(c.max()), min_angle=float(angle.min()),
                bad=int(bad.sum()), examples=tri[bad][:5].tolist())


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sample", required=True, type=Path)
    ap.add_argument("--report", required=True, type=Path)
    args = ap.parse_args()
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    native = (args.sample / "native").resolve()
    skyisle_gen.__path__.insert(0, str(native))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    assert Path(_core.__file__).parent == native
    group = WORK / "baseline/groups/6068"
    sig = json.loads((group / "stamp.json").read_bytes())["run"]["island_sha1"]
    weather = published_weather(Archive(group/"watershed/weather.bin", b"ZWW1", 6068, sig))
    raw = (args.sample / "island-1.zib").read_bytes()
    body, _ = _core.IslandBody3D.deserialize_zib1(raw)
    base = body.build_whole_island_base(8, 512.)
    print("mesh", base.vertex_count, base.triangle_count, base.build_ms, flush=True)
    n = base.vertex_count
    buf = base.export_water_terrain_bytes()
    pts = np.frombuffer(buf, "<f4", 3*n).reshape(-1, 3) + base.origin
    tris = np.frombuffer(buf, "<u4", 3*base.triangle_count, 12*n).reshape(-1, 3)
    edges = base.channel_samples()
    q = quality(body.summary(), pts[:, [0,2]], tris)
    print(q, flush=True)
    report = dict(bytes=len(raw), sha256=hashlib.sha256(raw).hexdigest(),
                  vertices=n, triangles=base.triangle_count, quality=q, days=[])
    for day in DAYS:
        state, _ = body.solve_water_moment(weather, day, 27000.)
        frame = body.evaluate_water_view_frame(base, state, weather["rain_mm"][day])
        rows = np.frombuffer(frame["surface_bytes"], [('id','<u4'), ('depth','<f4'), ('meta','<u4')],
                             frame["water_vertices"])
        depth = np.full(n, -np.inf, dtype=np.float32)
        depth[rows["id"]] = rows["depth"]
        assert (depth[rows["id"]] == rows["depth"]).all(), "共顶点水深不一致"
        # 连通性按正水深顶点检查。任一湿顶点所属的所有邻面都应保留。
        wet = depth > 0.
        assert int(wet[tris].any(axis=1).sum())*3 == len(rows), "湿面被逐片丢弃"
        flows = state.reach_flow_m3s
        moving = np.array([flows[r][s] > .05 for r, s in edges[:, 2:]])
        missing = edges[moving & ~wet[edges[:, :2]].all(axis=1)]
        ids = np.unique(missing[:, :2][~wet[missing[:, :2]]])
        rec = dict(day=day, faces=len(rows)//3, shallow_faces=int((rows["depth"].reshape(-1,3).max(1)<.08).sum()),
                   channel_vertices=len(ids), reaches=np.unique(missing[:, 2]).tolist(),
                   examples=pts[ids[:10]].tolist())
        report["days"].append(rec)
        print(day, len(ids), rec["reaches"], rec["shallow_faces"], flush=True)
    args.report.write_text(json.dumps(report, indent=2), "utf-8")
    return int(q["bad"] > 0 or any(t["channel_vertices"] for t in report["days"]))


if __name__ == "__main__":
    sys.exit(main())
