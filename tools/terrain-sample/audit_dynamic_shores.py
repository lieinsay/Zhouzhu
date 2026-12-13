"""扫描完整动态湖盆与实际河口。保留 2 m 双点计数，并复核局部水柱或水头跳变。"""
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
        raw, failures, maximum, examples = transitions(body, state, xy, data, np.tile(i, 2),
                                                        np.concatenate((i+1, i+w+1)))
        s = data[i]
        wet = s[:, 4] > 0.
        upstream = wet & (s[:, 7] <= crest[s[:, 2].astype(int)])
        spike = (upstream | (s[:, 5] >= 0)) & (s[:, 9] > 1.e-9)
        overlaps = s[:, 6] > 1
        if np.any(overlaps):
            examples.append(dict(overlap=xy[i[overlaps][0]].tolist()))
        return (kind, key), np.array([len(i), wet.sum(), upstream.sum(), *raw, *failures,
                                        spike.sum(), overlaps.sum()], np.int64), maximum, examples

    totals, maxima, events = {}, {}, {}
    for key, counts, mx, ex in pool.map(inspect, pieces(tiles(summary, mouths_only))):
        totals.setdefault(key, np.zeros(len(counts), np.int64))[:] += counts
        maxima[key] = np.maximum(maxima.get(key, [0., 0.]), mx)
        events.setdefault(key, []).extend(ex)
    fields = "points wet upstream raw_dry raw_jump cliffs jumps spikes overlaps".split()
    zones = [dict(zone=k[0], id=k[1], **dict(zip(fields, v.tolist())),
                  max_mm_edge_m=maxima[k].tolist(), examples=events[k][:5]) for k,v in totals.items()]
    return dict(day=state.day, seconds=state.seconds, zones=zones,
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
        print(num,{k:v for k,v in row.items() if k!="zones"},flush=True)
    result["scans"] = [{k:v for k,v in row.items() if k!="zones"} for row in scans]
    result["total"] = {k:sum(s[k] for s in scans) for k in ("points","wet","upstream",
                       "raw_dry","raw_jump","cliffs","jumps","spikes","overlaps")}
    if any(result["total"][k] for k in ("cliffs","jumps","spikes","overlaps")):
        failed.append("shore")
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
