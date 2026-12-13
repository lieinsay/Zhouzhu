"""动态湖盆和河口复核。分查毫米阶跃、原始 2 m 干床撞水和同断面悬水。"""
from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import sys
import tomllib

import numpy as np

from audit_body3d import DAYS, ROOT, WORK
from audit_connections import (backwater_changes, inlet_shoulders, lake_mapping, lake_tracks,
                               measure, reversals, trace)
from audit_subsurface import check_shell


def grade_events(body, summary, state, xy, data, idx, other, flows):
    """门禁 A 在原始 2 m 边判定。毫米二分不能豁免连续的陡降。"""
    wet, dry = np.where(data[idx, 4] > 0., [idx, other], [other, idx])
    take = ((data[wet, 4] > .25) & (data[dry, 4] <= 0.) &
            (data[wet, 3] - data[dry, 0] > .15))
    hits = []
    for i, j in zip(wet[take], dry[take]):
        p, q = data[i], data[j]
        event = dict(wet=xy[i].tolist(), dry=xy[j].tolist(), stage_m=p[3], depth_m=p[4],
                     dry_bed_m=q[0], gap_m=p[3]-q[0], fall=False)
        # 河岸面可在 2 m 内先隆起再落下。逐 6.25 cm 取实床，核对参与合成的
        # 同一河段、当地未裁剪的水力线与来水，不以地表标签或坡度阈值代替水头证明。
        path = body.survey_shores(np.linspace(xy[i], xy[j], 33), state, True, True)
        rid = int(path[0, 10])
        event["source"] = rid
        if rid >= 0:
            reach = summary["reaches"][rid]
            arc = path[:, 11]
            h = path[:, 13]
            flow = np.interp(arc, reach["sections"][:, 0], flows[rid])
            bed = np.interp(arc, reach["sections"][:, 0], reach["stations"][:, 2])
            connected = (path[:, 10] == rid) & (flow > 1.e-4)
            # 真岸坎需有露出水力线的实床脊。急坡需同一水力线沿程实际下降、
            # 槽底向下且干端自然露床。两者的湿端均不得高于本断面水力线。
            exposed = (path[:, 0] >= h) & (path[:, 4] <= 0.)
            lip = np.flatnonzero(exposed & np.logical_and.accumulate(connected) &
                                 (path[:, 0] - p[0] > .25))
            rapid = (connected.all() and arc[-1] > arc[0] and bed[0] > bed[-1] and
                     h[0]-h[-1] > .15 and q[0] >= h[-1])
            event.update(arc_m=arc[[0,-1]].tolist(), channel_m=h[[0,-1]].tolist(),
                         thalweg_drop_m=bed[0]-bed[-1], min_flow_m3s=float(flow.min()),
                         ridge=[int(lip[0]), path[lip[0], 0], h[lip[0]]] if len(lip) else None,
                         rapid=bool(rapid), fall=bool(p[3] <= h[0]+.002 and (rapid or len(lip))))
        hits.append(event)
    return hits


def outlet_grade(body, summary, state, xy, data, i, j, flows):
    """同时保存原始极值和剔除可证实天然急降后的极值，不影响阶跃硬判。"""
    wet = (data[i, 4] > 0.) & (data[j, 4] > 0.)
    if not wet.any():
        return None
    a, b = i[wet], j[wet]
    dh = np.abs(data[a, 3]-data[b, 3])
    # 只剔除实测落差、沿程水力线和深泓同向下降的有流量断面。
    # 含湖侧、跨河或超过水力线降幅的边均保留，不能用陡水坡本身证明跌水。
    falling = np.zeros(len(a), dtype=bool)
    candidates = np.flatnonzero(dh > .15)
    if len(candidates):
        edges = np.column_stack((a[candidates], b[candidates]))
        reverse = data[edges[:, 0], 3] < data[edges[:, 1], 3]
        edges[reverse] = edges[reverse, ::-1]
        src = body.survey_shores(xy[edges.ravel()], state, True, True).reshape(-1, 2, 14)
        for rid in np.unique(src[:, 0, 10]).astype(int):
            if rid < 0:
                continue
            same = np.flatnonzero((src[:, :, 10] == rid).all(axis=1))
            arc = src[same, :, 11]
            head = src[same, :, 13]
            r = summary["reaches"][rid]
            flow = np.interp(arc, r["sections"][:, 0], flows[rid])
            bed = np.interp(arc, r["sections"][:, 0], r["stations"][:, 2])
            falling[candidates[same]] = ((flow > 1.e-4).all(axis=1) & (arc[:, 1] > arc[:, 0]) &
                                         (bed[:, 0] > bed[:, 1]) &
                                         (head[:, 0]-head[:, 1] >= dh[candidates[same]]-.002) &
                                         (np.abs(src[same, :, 3]-head) <= .002).all(axis=1))

    def peak(k):
        pair = [a[k], b[k]]
        return dict(drop_m=dh[k], grade=dh[k]/2., degrees=np.degrees(np.arctan(dh[k]/2.)),
                    xy=xy[pair].tolist(), bed_m=data[pair, 0].tolist(), stage_m=data[pair, 3].tolist())
    raw = peak(np.argmax(dh))
    nonfall = peak(np.argmax(np.where(falling, -1., dh))) if not falling.all() else None
    return raw, nonfall, int(falling.sum())


def outlet_banks(body, summary, state, reach):
    """沿真实样条逐断面查两侧水面。覆盖槛顶至全段末站和两侧成槽接坡带。"""
    k, lid = reach["id"], reach["from_lake"]
    crest = summary["lakes"][lid]["outlet_crest_s_m"]
    stations = reach["sections"][:, 0]
    # 若鞍部就是岛缘末站，仍查该断面并登记有效下游长度为 0。
    arc = np.unique(np.r_[np.arange(crest, stations[-1], 2.), stations[-1]])
    axis = body.river_axis(k, arc)
    half = .5*np.interp(arc, stations, reach["stations"][:, 3])
    shift = .56*half*np.interp(arc, stations, reach["sections"][:, 5])
    span = .5*np.interp(arc, stations, reach["sections"][:, 2]) + 10.
    # river_axis 返回偏心深泓。先恢复几何中心，再沿法线延伸，不能依据测点
    # 自报的 reach_id 裁掉旧版最容易漏水的地表标记外部，也不丢弃浅水。
    count = int(np.ceil(span.max()/2.))
    offsets = span[:, None]*np.linspace(-1., 1., 2*count+1)
    offset = offsets - shift[:, None]
    xy = axis[:, None, :2] + axis[:, None, 2:]*offset[:, :, None]
    side = body.survey_shores(xy.reshape(-1, 2), state, True).reshape(len(arc), -1, 10)
    channel = body.survey_shores(axis[:, :2].copy(), state, True)
    if not np.isfinite(channel).all() or not np.isfinite(side).all():
        raise ValueError("河谷断面出现非有限值")
    # 深泓暂干时仍以求解水线为上限，不能因主槽判干跳过悬水。
    center = np.where(channel[:, 4] > 0., channel[:, 3],
                      np.interp(arc, stations, state.reach_stage_m[k]))
    delta = side[:, :, 3] - center[:, None]
    wet = side[:, :, 4] > 0.
    high = wet & (delta > .15)
    # 河谷交汇处，实床最近河段和实际供水支路经常不同。只在当日确有流量、
    # 与被测河段直接相连、供水断面自身深泓和水力线都能支撑该水位时单列。
    # 支流也以实测深泓上方 0.15 m 为限，并核对所算水头（床高量化 2 mm）。
    # 湖源及没有明确供水断面的候选仍按悬水检查。
    foreign = np.zeros_like(high)
    evidence = []
    a,b = np.where(high)
    if len(a):
        sources = body.survey_shores(xy[a,b], state, True, True)
        for rid in np.unique(sources[:, 10]).astype(int):
            if rid < 0 or rid == k:
                continue
            r = summary["reaches"][rid]
            if r["down_reach"] != k and reach["down_reach"] != rid:
                continue
            indices = np.flatnonzero(sources[:, 10] == rid)
            rows = sources[indices]
            s = rows[:, 11]
            other = body.survey_shores(body.river_axis(rid, s)[:, :2].copy(), state, True)
            flow = np.interp(s, r["sections"][:, 0], state.reach_flow_m3s[rid])
            supported = ((flow > 1.e-4) & (other[:, 4] > 0.) & (rows[:, 3] <= other[:, 3]+.15)
                         & (rows[:, 3] <= rows[:, 13]+.002))
            for j in np.flatnonzero(supported):
                i = indices[j]
                foreign[a[i], b[i]] = True
                evidence.append(dict(source=int(rid), source_arc_m=s[j], source_flow_m3s=flow[j],
                                     channel_m=other[j, 3], stage_m=rows[j, 3], hydraulic_m=rows[j,13],
                                     xz=xy[a[i],b[i]].tolist()))

    def examples(mask):
        a,b = np.where(mask)
        return [dict(xz=xy[i,j].tolist(), arc_m=arc[i], after_crest_m=arc[i]-crest, n_m=offsets[i,j],
                     bed_m=side[i,j,0], water_m=side[i,j,3], depth_m=side[i,j,4],
                     center_m=center[i], excess_m=delta[i,j], reach=int(side[i,j,2]), lake=int(side[i,j,5]))
                for i,j in zip(a,b)]
    bad = high & ~foreign
    near = (arc-crest <= 300.)[:, None]
    return dict(reach=k, lake=lid, length_m=stations[-1]-crest, sections=len(arc), points=wet.size,
                wet=int(wet.sum()), raw_high=int(high.sum()), other_channels=int(foreign.sum()),
                high_banks=int(bad.sum()), near_high=int((bad & near).sum()),
                max_excess_m=delta[wet & ~foreign].max(initial=0.),
                near_max_m=delta[wet & ~foreign & near].max(initial=0.),
                peak=examples(bad & (delta==delta[bad].max(initial=.15)))[:1],
                others=evidence)


def transitions(body, state, xy, samples, idx, other):
    wet = samples[:, 4] > 0
    left, right = samples[idx], samples[other]
    cutoff = (wet[idx] != wet[other]) & (np.maximum(left[:, 4], right[:, 4]) > .25)
    jump = wet[idx] & wet[other] & (np.abs(left[:, 3] - right[:, 3]) > .25)
    edges = cutoff | jump
    a, b = idx[edges], other[edges]
    raw = [int(cutoff.sum()), int(jump.sum())]
    if not len(a):
        return raw, [0, 0], [0., 0.], []
    x, y = xy[a].copy(), xy[b].copy()
    first, last = samples[a].copy(), samples[b].copy()

    def difference(p, q):
        # 同湿取水位差。遇干点转查真实水柱，深而陡的真岸坡最后会退到零。
        return np.where(np.minimum(p[:, 4], q[:, 4]) > 0., np.abs(p[:, 3]-q[:, 3]),
                        np.maximum(0., np.maximum(p[:, 4], q[:, 4])))

    for _ in range(11):
        mid = .5 * (x+y)
        m = body.survey_shores(mid, state, True)
        # 干湿转换优先跟踪分界，双湿追踪较大落差的半边。
        mixed = (first[:, 4] > 0) != (last[:, 4] > 0)
        move = np.where(mixed, (m[:, 4] > 0) == (first[:, 4] > 0),
                        difference(first, m) < difference(m, last))
        x[move], first[move] = mid[move], m[move]
        y[~move], last[~move] = mid[~move], m[~move]
    delta = difference(first, last)
    both = np.minimum(first[:, 4], last[:, 4]) > 0.
    residual = [np.where(k, delta, 0.) for k in (~both, both)]
    failures = [int(np.sum(col > .25)) for col in residual]
    maximum = [float(col.max(initial=0.)) for col in residual]
    examples = [dict(xz=x[i].tolist(), delta=float(delta[i]), both=bool(both[i]),
                     start=first[i].tolist(), end=last[i].tolist())
                for i in np.flatnonzero(delta > .25)[:4]]
    return raw, failures, maximum, examples


def tiles(summary, mouths_only=False):
    # 全湖取蓄水连通场的范围，不能用 spill_m 岸线外扩代替洪水岸线。
    # 分片共边保留一列/行，边和点各归属起点分片一次。
    for l in summary["lakes"]:
        if mouths_only:
            continue
        x, z, east, south = l["bounds"]
        yield "lake", l["id"], (x-96, z-96, east+96, south+96)
    for r in summary["reaches"]:
        arc, xy = r["sections"][:, 0], r["stations"][:, :2]
        for end in ("into_lake", "from_lake"):
            if r[end] < 0:
                continue
            l = summary["lakes"][r[end]]
            if end == "from_lake":
                region = xy[arc <= l["outlet_crest_s_m"] + 150.]
            else:
                higher = np.flatnonzero(r["station_ground_m"] > l["spill_m"])
                start = arc[higher[-1]] if len(higher) else arc[-1]
                region = xy[arc >= start-150.]
            yield end, r["id"], (*region.min(axis=0)-150., *region.max(axis=0)+150.)


def pieces(regions):
    for kind, key, (x0, z0, x1, z1) in regions:
        a, b = int(np.ceil(x1/2)), int(np.ceil(z1/2))
        for z in range(int(np.floor(z0/2)), b, 144):
            for x in range(int(np.floor(x0/2)), a, 144):
                yield kind, key, x, z, min(a-x, 144), min(b-z, 144)


def scan(body, summary, state, pool, mouths_only=False):
    flows = state.reach_flow_m3s
    crest = np.full(len(summary["reaches"])+1, -1.)
    for l in summary["lakes"]:
        if l["out_reach"] >= 0:
            crest[l["out_reach"]] = l["outlet_crest_s_m"]

    def inspect(tile):
        kind, key, x, z, w, h = tile
        vv, uu = np.mgrid[z:z+h+1, x:x+w+1]
        xy = np.column_stack((uu.ravel(), vv.ravel())).astype(float) * 2.
        data = body.survey_shores(xy, state, True)
        if not np.isfinite(data).all():
            raise ValueError("非有限水面")
        i = np.arange(len(xy)).reshape(h+1, w+1)[:-1, :-1].ravel()
        starts, ends = np.tile(i, 2), np.concatenate((i+1, i+w+1))
        raw, failures, maximum, examples = transitions(body, state, xy, data, starts, ends)
        grades = grade_events(body, summary, state, xy, data, starts, ends, flows)
        steepest = outlet_grade(body, summary, state, xy, data, starts, ends, flows) if kind == "from_lake" else None
        s = data[i]
        wet = s[:, 4] > 0.
        upstream = wet & (s[:, 7] <= crest[s[:, 2].astype(int)])
        spike = (upstream | (s[:, 5] >= 0)) & (s[:, 9] > 1.e-9)
        overlaps = s[:, 6] > 1
        if np.any(overlaps):
            examples.append(dict(overlap=xy[i[overlaps][0]].tolist()))
        return (kind, key), np.array([len(i), wet.sum(), upstream.sum(), *raw, *failures,
                                        spike.sum(), overlaps.sum(), len(grades), sum(g["fall"] for g in grades),
                                        sum(not g["fall"] for g in grades)], np.int64), maximum, examples, grades, steepest

    totals, maxima, events = {}, {}, {}
    cuts, slopes, nonfalls, falling = {}, {}, {}, Counter()
    for key, counts, mx, ex, grades, slope in pool.map(inspect, pieces(tiles(summary, mouths_only))):
        totals.setdefault(key, np.zeros(len(counts), np.int64))[:] += counts
        maxima[key] = np.maximum(maxima.get(key, [0., 0.]), mx)
        events.setdefault(key, []).extend(ex)
        cuts.setdefault(key, []).extend(grades)
        if slope:
            raw, nonfall, n = slope
            falling[key] += n
            for table, peak in ((slopes, raw), (nonfalls, nonfall)):
                if peak and (key not in table or peak["drop_m"] > table[key]["drop_m"]):
                    table[key] = peak
    fields = "points wet upstream raw_dry raw_jump cliffs jumps spikes overlaps raw_slopes falls flat_cuts".split()
    zones = [dict(zone=k[0], id=k[1], **dict(zip(fields, v.tolist())),
                  max_mm_edge_m=maxima[k].tolist(), examples=events[k][:5],
                  grade_events=cuts[k], max_slope=slopes.get(k), falling_edges=falling[k],
                  max_nonfall_slope=nonfalls.get(k)) for k,v in totals.items()]
    outlets = [r for r in summary["reaches"] if r["from_lake"] >= 0]
    banks = list(pool.map(lambda r: outlet_banks(body, summary, state, r), outlets))
    return dict(day=state.day, seconds=state.seconds, zones=zones, banks=banks,
                bank_points=sum(r["points"] for r in banks),
                raw_high=sum(r["raw_high"] for r in banks),
                other_channels=sum(r["other_channels"] for r in banks),
                high_banks=sum(r["high_banks"] for r in banks),
                max_near_excess_m=max((r["near_max_m"] for r in banks), default=0.),
                max_excess_m=max((r["max_excess_m"] for r in banks), default=0.),
                max_outlet_drop_m=max((s["drop_m"] for s in slopes.values()), default=0.),
                max_nonfall_drop_m=max((s["drop_m"] for s in nonfalls.values()), default=0.),
                **{k:sum(z[k] for z in zones) for k in fields})


def quantiles(values):
    return dict(zip(("min", "p25", "median", "p75", "max"),
                    np.percentile(values, [0, 25, 50, 75, 100]).tolist()))


def ledger(body, summary, states):
    # 结构年均流量、历时流量、站点最大水深、全河段极值分别记账。
    lake_rows, reach_rows, samples = [], [], []
    mouths = {r["into_lake"] for r in summary["reaches"] if r["into_lake"] >= 0}
    for lake in summary["lakes"]:
        i = lake["id"]
        level, area, volume = (np.asarray(lake[k]) for k in ("level_curve_m", "area_curve_m2", "vol_curve_m3"))
        if (min(np.diff(level)) <= 0 or min(np.diff(area)) < 0 or min(np.diff(volume)) <= 0
                or volume[7] != lake["max_volume_m3"] or level[7] != lake["spill_m"]):
            raise ValueError(f"湖 {i} 库容或溢口不匹配")
        days = []
        for s in states:
            h, a, v = s.lake_stage_m[i], s.lake_area_m2[i], s.lake_volume_m3[i]
            days.append(dict(day=s.day, seconds=s.seconds, stage_m=h, head_m=h-level[7], ha=a/1e4,
                             mean_m=v/a if a else 0., max_m=h-level[0], volume_m3=v, discharge_m3s=s.lake_outflow_m3s[i]))
        lake_rows.append(dict(id=i, through=i in mouths and lake["out_reach"] >= 0, out=lake["out_reach"],
                              center=list(lake["center"]), outlet=list(lake["outlet"]), width_m=lake["outlet_width_m"],
                              level_m=level.tolist(), area_m2=area.tolist(), volume_m3=volume.tolist(),
                              bankfull=dict(ha=area[7]/1e4, mean_m=volume[7]/area[7], max_m=level[7]-level[0]),
                              days=days))
    forcing = [(s.day, s.seconds, s.reach_flow_m3s, s.reach_max_depth_m) for s in states]
    for r in summary["reaches"]:
        k, stations = r["id"], r["stations"]
        width, q = stations[:, 3], stations[:, 5]
        days, depths = [], {}
        for d, t, flow, depth in forcing:
            depths[d] = depth[k]
            days.append(dict(day=d, seconds=t, depth_m=quantiles(depth[k]),
                             terminal_q_m3s=flow[k][-1], median_q_m3s=float(np.median(flow[k]))))
        reach_rows.append(dict(id=k, length_m=r["length_m"], from_lake=r["from_lake"], into_lake=r["into_lake"],
                               ephemeral=r["is_ephemeral"], stations=len(q), annual_q_m3s=quantiles(q),
                               terminal_mean_q_m3s=q[-1], width_m=quantiles(width), days=days))
        if not r["is_ephemeral"]:
            samples.append(np.column_stack((q, width, depths[94], depths[72], np.full(len(q), k))))
    all_stations = np.vstack(samples)
    groups = {}
    q = all_stations[:, 0]
    trunk = [r["id"] for r in reach_rows if r["terminal_mean_q_m3s"] >= 5.]
    for group, mask in (("all", q>0.), ("main", q>=5.), ("secondary", (q>=1.) & (q<=3.5)),
                        ("trunk_full", np.isin(all_stations[:, 4], trunk))):
        data = all_stations[mask]
        if len(data):
            groups[group] = dict(count=len(data), reaches=np.unique(data[:, 4]).astype(int).tolist(),
                                 width_m=quantiles(data[:, 1]), normal_m=quantiles(data[:, 2]),
                                 drought_m=quantiles(data[:, 3]))
    return dict(lakes=lake_rows, reaches=reach_rows, by_station=groups)


def cave_balance(body, summary, weather, state):
    # 同一副完成塑形的实床，只在副本上断开落水分流，逐站相减。
    control = body.undiverted_moment(weather, state.day, state.seconds)
    natural, surface = control.reach_flow_m3s, state.reach_flow_m3s
    used, error = set(), 0.
    for r, q0, q in zip(summary["reaches"], natural, surface):
        k = r["into_cavity"]
        p = np.array(q)
        if k >= 0:
            a, b = r["sink_station"], r["spring_station"]
            if k in used or r["from_cavity"] != k or not 0 <= a < b < len(q):
                raise ValueError("暗河支路拓扑异常")
            used.add(k)
            p[a:b] += state.cavity_flow_m3s[k]
        error = max(error, float(np.abs(p - q0).max()))
    if used != {c["id"] for c in summary["cavities"] if c["kind"] == 0} or error > 1.e-9:
        raise ValueError("地下分流不闭合")
    return dict(day=state.day, seconds=state.seconds, total_m3s=sum(state.cavity_flow_m3s),
                active=sum(v>0 for v in state.cavity_flow_m3s), max_residual_m3s=error)


def blind_build(sample, record, numbers):
    from skyisle_gen import _core
    from skyisle_gen.config import _deep_merge
    from skyisle_gen.island import _node_inputs
    from skyisle_gen.island.engine import flat_config, inputs, planet_obj
    from skyisle_gen.pipeline import Context
    cfg = {}
    for path, digest in record["config_sha256"].items():
        raw = (ROOT/path).read_bytes()
        if hashlib.sha256(raw).hexdigest() != digest:
            raise ValueError("原始配置指纹不一致")
        cfg = _deep_merge(cfg, tomllib.loads(raw.decode()))
    root = ROOT / "extern/skyisle-gen"
    node = record["node"]
    ctx = Context(cfg, record["seed"], root/"out"/f"seed{record['seed']}")
    flat = flat_config(cfg["island"])
    flat["num"].update(record["sample_overrides"])
    inp, planet = inputs(ctx, node, _node_inputs(ctx, node)), planet_obj(ctx)
    for number in numbers:
        original = _core.IslandBody3D.build_from_planet(inp, planet, flat, number, record["threads"])
        data = original.serialize_zib1(paged=True)
        if number == record["island"] and data != (sample/f"island-{number}.zib").read_bytes():
            raise ValueError("盲测的原岛重建不同")
        restored, _ = _core.IslandBody3D.deserialize_zib1(data)
        if (int.from_bytes(data[4:8], "little") != 5 or restored.serialize_zib1(paged=True) != data
                or restored.serialize_zib1() != original.serialize_zib1() or restored.island_id != number):
            raise ValueError("分页往返不同")
        yield restored, data


def save(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False)+"\n", "utf-8")


def audit(sample, record, body, data, weather, weather_hash, report, pool):
    from skyisle_gen import _core
    summary = body.summary()
    num = body.island_id
    digest = hashlib.sha256(data).hexdigest()
    def out(name):
        return report/f"island-{num}-{name}.json"

    def daily(day):
        s = body.solve_water_moment(weather, day, 27000.)[0]
        return s.total_outflow_m3s
    hydrograph = list(pool.map(daily, range(336)))
    peak = int(np.argmax(hydrograph))
    times = sorted({(d, 27000) for d in (*DAYS, peak)} | {(85, 35400)})
    states = [body.solve_water_moment(weather, d, t)[0] for d,t in times]
    result = dict(seed=body.seed, node=body.node_id, island=num, sha256=digest, bytes=len(data),
                  weather_sha256=weather_hash, v5_roundtrip=True,
                  v4_sha256=hashlib.sha256(body.serialize_zib1()).hexdigest(),
                  lakes=summary["lake_count"], reaches=summary["reach_count"],
                  mouths=sum(k != "lake" for k, *_ in tiles(summary)), annual_peak_day=peak,
                  annual_peak_m3s=hydrograph[peak], average_m3s=float(np.mean(hydrograph)),
                  year0_daily_outflow_m3s=hydrograph)
    failed = []
    amounts = ledger(body, summary, states)
    save(out("ledger"), dict(sha256=digest, **amounts))
    result["sections"] = amounts["by_station"]
    medium = [l["bankfull"] for l in amounts["lakes"] if l["through"] and 3<=l["bankfull"]["ha"]<=20]
    result["medium_through"] = dict(count=len(medium), **{
        k:quantiles([l[k] for l in medium]) for k in ("mean_m","max_m") if medium})
    result["shallow_ids"] = [l["id"] for l in amounts["lakes"]
                             if l["bankfull"]["ha"]>3 and l["bankfull"]["mean_m"]<1.2]
    primary = num == record["island"]
    if primary:
        if result["shallow_ids"] or not medium or any(not (2.<=l["mean_m"]<=6 and 4.5<=l["max_m"]<=14)
                                                      for l in medium):
            failed.append("depth")
        for k, limits in (("main", (24,35,2.5,4.5)), ("secondary",(10,18,1.2,2.5))):
            x = result["sections"][k]
            a,b,c,d = limits
            if not (a<=x["width_m"]["median"]<=b and c<=x["normal_m"]["median"]<=d):
                failed.append(k)
        trunk = result["sections"]["main"]
        if not 4<=trunk["normal_m"]["max"]<=6 or trunk["drought_m"]["max"]<3:
            failed.append("pools")
        prior = sample.with_name(sample.name.rsplit("-",1)[0]+"-phase5")
        ref = (prior/f"island-{num}.zib").read_bytes()
        old = _core.IslandBody3D.deserialize_zib1(ref)[0]
        if old.serialize_zib1(paged=True) != ref:
            failed.append("legacy")
        old = old.summary()
        # 去除填底上限后，按库容排序的序号可能变化。检验空间一一对应及有向口集合。
        ids = lake_mapping(summary, old)
        def links(s, keys):
            return {(r["id"], e, keys[r[e]]) for r in s["reaches"]
                    for e in ("from_lake", "into_lake") if r[e] >= 0}
        if (len(summary["reaches"]) != len(old["reaches"])
                or links(summary, ids) != links(old, range(len(ids)))):
            failed.append("topology")
        result.update(old_lake_ids=ids, prior_sha256=hashlib.sha256(ref).hexdigest())
    print(num, "peak", peak, result["medium_through"], "shallow",result["shallow_ids"],flush=True)
    base = body.build_whole_island_base(8,512.)
    meta = base.metadata()
    shell = check_shell(body,base,meta)
    del base
    result.update(geology=shell, kinds=dict(Counter(c["kind"] for c in summary["cavities"])),
                  balance=[cave_balance(body,summary,weather,s) for s in states])
    traces = [trace(body,r) for r in summary["reaches"]]
    tracks = lake_tracks(body,summary)
    if primary:
        points = json.loads((sample/"sources.json").read_bytes())["runs"]["seed42-body3d"]["review"]["points"]
    else:
        points = []
    rows = list(pool.map(lambda s:measure(body,summary,traces,s,points,tracks),states))
    broken = sum(len(r["gaps"]) for r in rows)
    errors = [m for row in rows for m in row["mouths"] if
              (m["flow"]>0 and (m["dry_m"] or m["core_min_depth"]<=0))
              or any(val is not None and val>1.e-6 for val in
                     [m[k] for k in ("profile_rise_m","reverse_m","terminal_error_m","below_lake_m")])]
    raw = reversals(summary, states)
    changes = backwater_changes(raw)
    drops = [m for m in raw if m not in changes]
    result.update(raw_reversals=len(raw), backwater_changes=len(changes),
                  min_radius_width=1./max(np.max(abs(r["stations"][:, 3]*r["sections"][:, 4]))
                                         for r in summary["reaches"]))
    if primary:
        slopes = inlet_shoulders(body, summary)
        result["inlet_degrees"] = quantiles([r["lateral_deg"] for r in slopes["banks"]])
        if any(not 1 <= r["lateral_deg"] <= 4 for r in slopes["banks"]) or result["min_radius_width"] < 2.2:
            failed.append("geometry")
    lengths = [r for day in rows for r in day["lengths"]]
    result.update(active_samples=sum(r["active"] for r in lengths),
                  active_station_pairs=sum(r["pairs"] for r in lengths),
                  rises=sum(r["rises"] for r in lengths), max_rise_m=max(r["max_rise_m"] for r in lengths))
    if broken or errors or drops or result["rises"]:
        failed.append("connections")
    result.update(broken=broken, errors=len(errors), falling=len(drops),
                  paths=sum(r["samples"] for d in rows for r in d["lengths"]),
                  flowing=sum(r["moving"] for d in rows for r in d["lengths"]))
    connection = dict(sha256=digest, weather_sha256=weather_hash, days=rows, raw_reversals=raw,
                      backwater_changes=changes, falling_stage=drops, errors=errors)
    save(out("connections"), connection)
    print(num, "connections", broken, len(errors), len(drops),failed,flush=True)
    scans = []
    for state in states:
        row = scan(body,summary,state,pool)
        scans.append(row)
        print(num,{k:v for k,v in row.items() if k not in ("zones","banks")},flush=True)
    result["scans"] = [{k:v for k,v in row.items() if k not in ("zones","banks")} for row in scans]
    result["total"] = {k:sum(s[k] for s in scans) for k in ("points","wet","upstream",
                       "raw_dry","raw_jump","cliffs","jumps","spikes","overlaps",
                       "raw_slopes","falls","flat_cuts","bank_points","raw_high","other_channels","high_banks")}
    result["maxima"] = {k:max(s[k] for s in scans) for k in
                         ("max_outlet_drop_m","max_nonfall_drop_m","max_near_excess_m","max_excess_m")}
    if any(result["total"][k] for k in ("cliffs","jumps","spikes","overlaps")):
        failed.append("shore")
    if result["total"]["flat_cuts"]:
        failed.append("A")
    if result["total"]["high_banks"]:
        failed.append("B")
    save(out("shores"),dict(sha256=digest,grid_m=2,edge_m=2/2048,days=scans))
    result["failed"] = failed
    save(out("result"),result)
    if primary:
        save(sample/"connections.json",dict(connection,failed=failed))
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sample", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--islands", type=int, nargs="+", required=True)
    parser.add_argument("--threads", type=int, default=10)
    args = parser.parse_args()
    sample = args.sample.resolve()
    report = args.report.resolve()
    report.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0,str(ROOT/"extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(sample/"native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    if Path(_core.__file__).resolve().parent!=sample/"native":
        raise ValueError("未加载样板内核")
    record = json.loads((sample/"body-generation.json").read_bytes())
    node = record["node"]
    group = WORK/"baseline/groups"/str(node)
    path = group/"watershed/weather.bin"
    sig = json.loads((group/"stamp.json").read_bytes())["run"]["island_sha1"]
    weather = published_weather(Archive(path,b"ZWW1",node,sig))
    failures = {}
    with ThreadPoolExecutor(max_workers=args.threads) as pool:
        for body, data in blind_build(sample,record,args.islands):
            failed = audit(sample, record, body, data, weather, hashlib.sha256(path.read_bytes()).hexdigest(), report, pool)
            if failed:
                failures[body.island_id] = failed
    print("failed",failures,flush=True)
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
