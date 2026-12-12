"""按游戏天气检查 ZIB1 全岛河口、截图湿面和 2 m 湖床。输出 JSON 和不通过的检查项。"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import math
from pathlib import Path
import sys

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build/island-body-6068"
DAYS = (72, 85, 86, 87, 94, 177)


def survey_box(body, state, bounds):
    a, b, c, d = bounds
    z, x = np.mgrid[2*math.floor(b/2):d+1:2, 2*math.floor(a/2):c+1:2]
    points = np.column_stack((x.ravel(), z.ravel())).astype(float)
    # ground, channel cut, closest reach, stage, signed depth, lake before river compositing, chainage
    data = body.survey_water(points, state).reshape(*x.shape, 7)
    return x, z, data


def interior(mask):
    # 距 2 m 网格上任意非本湖点 > 15 m。逐行取圆盘内所有偏移，不以深度代替岸距。
    inside = mask.copy()
    padded = np.pad(mask, 7)
    h, w = mask.shape
    for dz in range(-7, 8):
        dx = math.floor(math.sqrt(15**2 - (2*dz)**2)/2)
        for k in range(7-dx, 8+dx):
            inside &= padded[7+dz:7+dz+h, k:k+w]
    return inside


def lake_bed(body, state, lake):
    x, z, grid = survey_box(body, state, lake["bounds"])
    flooded = grid[:, :, 5] == lake["id"]
    mask = interior(flooded)
    above = grid[:, :, 3][flooded] - state.lake_stage_m[lake["id"]]
    cuts = np.where(mask, grid[:, :, 1], 0.)
    i = np.unravel_index(cuts.argmax(), x.shape)
    return dict(day=state.day, lake=lake["id"], interior=int(mask.sum()), wet=int(flooded.sum()),
                wall=int((above > .01).sum()), excess=float(above.max(initial=0.)),
                cut=float(cuts[i]), over_5cm=int((cuts > .05).sum()),
                worst=[int(x[i]), int(z[i]), int(grid[i][2])] if cuts[i] else None)


def screen(body, state):
    x, z, grid = survey_box(body, state, (23380, -34680, 23500, -34420))
    level = state.lake_stage_m[25]
    wet = grid[:, :, 4] > 0
    lake = (grid[:, :, 5] == 25) & wet
    stage = grid[:, :, 3]
    worst = np.max(np.abs(np.diff(np.where(wet, stage, np.nan), axis=0)), initial=0., where=wet[1:] & wet[:-1])
    worst = max(worst, np.max(np.abs(np.diff(stage, axis=1)), initial=0., where=wet[:, 1:] & wet[:, :-1]))
    return dict(day=state.day, lake_stage=level, points=int(lake.sum()),
                excess=float(np.max(stage[lake]-level)), wet_step=float(worst),
                wet_excess=float(np.max(stage[wet]-level)),
                interior_cut=float(np.max(grid[:, :, 1][interior(lake)], initial=0.)))


def inlets(body, state, reaches):
    levels = state.reach_stage_m
    flow = state.reach_flow_m3s
    rows = []
    for r in reaches:
        lid = r["into_lake"]
        if lid < 0:
            continue
        rid = r["id"]
        h = state.lake_stage_m[lid]
        s = r["stations"]
        stages = np.asarray(levels[rid])
        drowned = np.logical_and.accumulate((r["station_ground_m"] <= h + .05)[::-1])[::-1]
        # 断面中心与两侧平岸带，含岸外。独立识别被河面覆盖的湖水。
        xy = s[:, :2]
        normal = np.gradient(xy, axis=0)[:, ::-1] * [-1., 1.]
        normal /= np.maximum(1.e-9, np.linalg.norm(normal, axis=1, keepdims=True))
        points = np.concatenate([xy + normal * f * s[:, 3:4] for f in (-1., -.5, -.25, 0., .25, .5, 1.)])
        obs = body.survey_water(points, state)
        lake = (obs[:, 5] == lid) & (obs[:, 4] > 0)
        shoal = (s[:, 4] <= .15) & (r["station_ground_m"] > h+.05) & (np.asarray(flow[rid]) > 1.e-4)
        center_depth = obs[3*len(s):4*len(s), 4]
        rows.append(dict(day=state.day, reach=rid, lake=lid, drowned=int(drowned.sum()),
                         exposed_shoals=int(shoal.sum()), dry_shoals=int((center_depth[shoal] <= 0.).sum()),
                         terminal_error=abs(float(stages[-1])-h),
                         excess=float(np.max(stages[drowned]-h, initial=0.)),
                         rises=int((np.diff(stages)>1.e-7).sum()), max_rise=float(np.max(np.diff(stages), initial=0.)),
                         overlap=int(lake.sum()), surface_excess=float(np.max(obs[lake, 3]-h, initial=0.))))
    return rows


def section_normals(stations):
    normal = np.gradient(stations[:, :2], axis=0)[:, ::-1] * [-1., 1.]
    return normal / np.maximum(1.e-9, np.linalg.norm(normal, axis=1, keepdims=True))


def thalweg_samples(reach):
    # 按 v1 的偏心量在断面附近布探针。实床和水深一律取原生点查，避开岩溶塌陷与湖盆。
    st = reach["stations"]
    offset = .28 * reach["sections"][:, 5:6] * st[:, 3:4]
    return st[:, :2] + section_normals(st) * offset


def geometry(body, reaches, states):
    lakes = body.summary()["lakes"]
    trunk, tributaries, radii, pools = [], [], [], []
    mouths = []
    bank_slopes, delta_slopes = [], []
    for r in reaches:
        s, sec = r["stations"], r["sections"]
        width, mean, curvature = s[:, 3], sec[:, 1], np.abs(sec[:, 4])
        radii.append(1./np.maximum(1.e-12, curvature*width))
        if r["is_ephemeral"]:
            continue
        # 湖口过渡从高水岸线上游开始，不能把横向展开的浅滩当成陆上平岸断面。
        free = (sec[:, 0] > 180.) & (sec[-1, 0]-sec[:, 0] > 180.)
        lid = r["into_lake"]
        if lid < 0 and r["down_reach"] >= 0 and r["down_station"] >= 0:
            receiver = reaches[r["down_reach"]]
            dst = receiver["into_lake"]
            if dst >= 0 and receiver["station_ground_m"][r["down_station"]] <= lakes[dst]["level_curve_m"][-1]:
                lid = dst  # 在消落带内接入的支流也有喇叭口，但不重复统计入湖数。
        if lid >= 0:
            lake = lakes[lid]
            ground = r["station_ground_m"]
            def crossing(level):
                dry = np.flatnonzero(ground > level)
                if not dry.size:
                    return 0.
                i = dry[-1]
                if i == len(s)-1:
                    return sec[-1, 0]
                t = (ground[i]-level)/(ground[i]-ground[i+1])
                return sec[i, 0] + t*(sec[i+1, 0]-sec[i, 0])
            free &= sec[:, 0] < crossing(lake["level_curve_m"][-1])-180.
        if r["into_lake"] >= 0:
            shore = crossing(lake["spill_m"])
            mouth = sec[:, 0] >= shore
            mouths.append(dict(reach=r["id"], lake=r["into_lake"], end_width=width[-1],
                               spill_tail=sec[-1, 0]-shore,
                               shore_cut=float(np.max(ground[mouth]-s[mouth, 2], initial=0.)),
                               end_cut=float(ground[-1]-s[-1, 2]),
                               depth72=states[72].lake_stage_m[r["into_lake"]]-ground[-1]))
        for group, select in ((trunk, free & (s[:, 5] >= 3.)), (tributaries, free & (s[:, 5] < 3.))):
            if np.any(select):
                group.append(np.stack([width[select], mean[select], width[select]/mean[select], s[select, 4]], axis=1))
        # 直接量 3D 实床坡度，含纵坡、基岩和邻近地貌的影响。按两侧深泓至岸顶的实际宽度布点。
        normal = section_normals(s)
        for k in np.flatnonzero(free & (s[:, 5] >= 3.)):
            offset = .28*sec[k, 5]
            for side in (-.5, .5):
                for t in (.1, .25, .375, .5, .625, .75, .9):
                    xy = s[k, :2] + normal[k]*width[k]*(offset+t*(side-offset))
                    sf = body.sample_surface(*xy)
                    if sf["reach_id"] == r["id"] and sf["zone"] == 1 and sf["soil_m"] >= .08:
                        bank_slopes.append(sf["slope_deg"])
        if r["into_lake"] >= 0:
            for k in np.flatnonzero(ground <= min(lake["spill_m"]+.70, lake["level_curve_m"][-1])):
                for side in (-.5, -.25, 0., .25, .5):
                    xy = s[k, :2] + normal[k]*width[k]*side
                    delta_slopes.append(body.sample_surface(*xy)["slope_deg"])
        if not r["is_main_stem"] or not np.any(free):
            continue
        xy = thalweg_samples(r)[free]
        rain, dry = (body.survey_water(xy, states[d]) for d in (85, 72))
        valid = (rain[:, 5] < 0) & (dry[:, 5] < 0) & (rain[:, 2] == r["id"]) & (dry[:, 2] == r["id"])
        valid &= np.array([body.sample_surface(*p)["zone"] == 1 for p in xy])
        if np.any(valid):
            i = np.argmax(np.where(valid, rain[:, 4], -np.inf))
            k = np.flatnonzero(free)[i]
            pools.append(dict(reach=r["id"], x=xy[i, 0], z=xy[i, 1], depth85=rain[i, 4], depth72=dry[i, 4],
                              width=width[k], mean=mean[k], max_depth=s[k, 4], curvature=sec[k, 4],
                              flow_ratio=s[k, 5]/max(.01, s[max(0,k-6), 5]),
                              persistent=int((valid & (rain[:, 4]>3) & (dry[:, 4]>2.8)).sum())))
    def stats(group):
        values = np.concatenate(group)
        result = dict(zip(("width", "mean_depth", "ratio", "max_depth"),
                          np.percentile(values, (0, 50, 100), axis=0).T.tolist()))
        # 以各站的半个量化单位检验 [6,14]，不把 v1 的厘米宽度与 2 mm 深度取整误作超限。
        w, d = values[:, 0], values[:, 1]
        result["outside_ratio"] = int(((w+.005 < 6*(d-.001)) | (w-.005 > 14*(d+.001))).sum())
        result["count"] = len(values)
        return result
    return dict(trunk=stats(trunk), other=stats(tributaries), min_radius_width=float(np.min(np.concatenate(radii))),
                bank_degrees_p50_p95_max=np.percentile(bank_slopes, (50, 95, 100)).tolist(),
                delta_degrees_p50_p95_max=np.percentile(delta_slopes, (50, 95, 100)).tolist(),
                pools=pools, mouths=mouths)


def dry_ditches(body, reaches, state):
    tested = false_water = 0
    for r in reaches:
        if not r["is_ephemeral"]:
            continue
        xy = r["stations"][:, :2].copy()
        obs = body.survey_water(xy, state)
        dry = (np.asarray(state.reach_flow_m3s[r["id"]]) <= 1.e-5) & (obs[:, 4] <= 0) & (obs[:, 2] == r["id"])
        for i in np.flatnonzero(dry):
            tested += 1
            false_water += int(body.evaluate_water_at(*xy[i], state, obs[i, 0]-3.)["depth_m"] > 0.)
    return dict(tested=tested, false_water=false_water)


def parallel_valleys(body, reaches, state):
    # 对照生成器的同谷水平、垂直及分水梁判据。逐站寻找另一条河上最近的同向站。
    bins = {}
    neighbors = {}
    for r in reaches:
        xy = r["stations"][:, :2]
        directions = np.gradient(xy, axis=0)
        directions /= np.maximum(1.e-9, np.linalg.norm(directions, axis=1, keepdims=True))
        for i, (x, z) in enumerate(xy):
            col, row = math.floor(x/110), math.floor(z/110)
            y, arc = r["station_ground_m"][i], r["sections"][i, 0]
            tx, tz = directions[i]
            for u in range(col-1, col+2):
                for v in range(row-1, row+2):
                    for rid, a, b, h, dx, dz, along in bins.get((u,v), ()):
                        if rid == r["id"] or abs(h-y)>7.5 or dx*tx+dz*tz < math.cos(math.pi/6):
                            continue
                        d2 = (x-a)**2+(z-b)**2
                        if d2 >= 110**2:
                            continue
                        pair = neighbors.setdefault((r["id"], rid), {})
                        if i not in pair or d2 < pair[i][0]:
                            pair[i] = d2, arc, along, max(h,y), (x,z), (a,b)
            bins.setdefault((col,row), []).append((r["id"],x,z,y,tx,tz,arc))
    same = []
    for ids, matches in neighbors.items():
        starts = list(matches)
        if starts[-1]-starts[0] < 2:
            continue
        bridge = np.array([[np.add(np.multiply(p, 1-f), np.multiply(q, f)) for f in (.2,.4,.6,.8)]
                           for _, _, _, _, p, q in matches.values()])
        bed = body.survey_water(bridge.reshape(-1, 2), state)
        ridges = (bed[:, 0]+bed[:, 1]).reshape(-1, 4).max(axis=1)
        start = None
        length = 0.
        for j, (i, (_, arc, along, height, _, _)) in enumerate(matches.items()):
            if ridges[j] > height+.30:
                start = None
                continue
            # 最近投影从一个弯道跳到下一个弯道，不能把中间未伴流的距离计入。
            if (start is None or i > starts[j-1]+2 or
                    abs(along-prev_along) > 2*(arc-prev_arc)):
                start = arc, along
            prev_along, prev_arc = along, arc
            # 两条轴线都必须向下游延伸。多站朝同一个汇口收束不构成并行河。
            length = max(length, min(arc-start[0], along-start[1]))
        if length >= 90:
            same.append(dict(reaches=ids, length=length))
    return same


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, default=WORK/"native")
    parser.add_argument("--zib", type=Path, default=WORK/"island-1.zib")
    parser.add_argument("--group", type=Path, default=WORK/"game/groups/6068")
    parser.add_argument("--report", type=Path, default=WORK/"inlet-audit.json")
    args = parser.parse_args()
    sys.path.insert(0, str(ROOT/"extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(args.native.resolve()))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    assert Path(_core.__file__).parent == args.native.resolve()
    sig = json.loads((args.group/"stamp.json").read_bytes())["run"]["island_sha1"]
    weather = published_weather(Archive(args.group/"watershed/weather.bin", b"ZWW1", 6068, sig))
    raw = args.zib.read_bytes()
    body, ms = _core.IslandBody3D.deserialize_zib1(raw)
    assert (body.seed, body.node_id, body.island_id) == (42, 6068, 1)
    summary = body.summary()
    states = {d:body.solve_water_moment(weather, d, .3125*weather["day_seconds"])[0] for d in DAYS}
    reaches = summary["reaches"]
    report = dict(sha256=hashlib.sha256(raw).hexdigest(), bytes=len(raw), decode_ms=ms,
                  geometry=geometry(body, reaches, states),
                  ditches=dry_ditches(body, reaches, states[72]),
                  parallel=parallel_valleys(body, reaches, states[85]),
                  screen=[screen(body, states[d]) for d in (86, 87)])
    print(json.dumps(report["screen"]), flush=True)
    with ThreadPoolExecutor(max_workers=6) as pool:
        rows = sum(pool.map(lambda w: inlets(body, w, reaches), states.values()), [])
        report["inlets"] = rows
        print("inlets", len(rows), "excess/rise/overlap", *(max(r[k] for r in rows)
              for k in ("excess", "max_rise", "surface_excess")), flush=True)
        jobs = [(states[d], lake) for d in (85, 86) for lake in summary["lakes"]]
        beds = list(pool.map(lambda p: lake_bed(body, *p), jobs))
    report["beds"] = beds
    failed = []
    if len(raw) > 1.8*1024**2 or ms >= 70:
        failed.append("archive")
    if len(rows) != 24*len(DAYS) or any(r["terminal_error"]>1.e-7 or r["rises"] or r["excess"]>.005 or
                                         r["surface_excess"]>.01 for r in rows):
        failed.append("inlets")
    if any(r["dry_shoals"] for r in rows):
        failed.append("dry_shoals")
    if any(m["spill_tail"]>22. or m["depth72"]<.20 or m["shore_cut"]>.15 or m["end_cut"]>0.
           for m in report["geometry"]["mouths"]):
        failed.append("mouths")
    if len(beds) != 60 or any(r["cut"]>.05 for r in beds):
        failed.append("incision")
    if any(r["wall"] for r in beds):
        failed.append("walls")
    if report["parallel"] or report["ditches"]["false_water"] or not report["ditches"]["tested"]:
        failed.append("valleys")
    if report["geometry"]["min_radius_width"] < 2.2:
        failed.append("bends")
    if any(report["geometry"][key]["outside_ratio"] for key in ("trunk", "other")):
        failed.append("bankfull")
    if any(r["excess"]>.01 or r["wet_step"]>.04 for r in report["screen"]):
        failed.append("window")
    if not any(r["persistent"] for r in report["geometry"]["pools"]):
        failed.append("pools")
    report["failed"] = failed
    args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2)+"\n", "utf-8")
    print("beds", len(beds), sum(r["interior"] for r in beds), max(r["cut"] for r in beds), "failed", failed)
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
