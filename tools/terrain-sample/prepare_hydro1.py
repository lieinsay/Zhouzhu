"""用封存的 6068 岛 1 制作独立 A0 样板。水文计算只调用本次构建的 _core。"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
import skyisle_gen
from skyisle_gen.web.water_source import Archive, published_weather

PHASE6 = ROOT / "build/island-body-6068-phase6"
DEST = ROOT / "build/island-body-6068-hydro1"
HYDRO2 = ROOT / "build/island-body-6068-hydro2"
GROUP = Path("game/groups/6068")
ZIB = "14b9798f531bd9078e286e3ecc59e6a9d88f398931e6bdb224f9d145967d159e"
WEATHER = "1a26da48d0162612608a4f1ecf93a77865b86d6f7dc9a0713b2ec7b331311d4f"
PROFILE = "3cdf401fa9fcd039cbd3ec23219017596e6ed310"
DAY = 86400
YEAR = 336
OPEN = (85, 27000)


def require(ok, error):
    if not ok:
        raise ValueError(error)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read_sources(root=PHASE6, expected_zib=ZIB):
    from skyisle_gen import _core
    group = root / GROUP
    stamp = json.loads((group / "stamp.json").read_bytes())
    review = json.loads((group / "terrain_review.json").read_bytes())
    world = json.loads((group / "world.json").read_bytes())["source"]
    require((world["seed"], world["node"], stamp["run"]["seed"], stamp["node"],
             stamp["run"]["island_sha1"]) == (42, 6068, 42, 6068, PROFILE), "世界或配置不匹配")
    require((review["node"], review["island"], review["zib_version"], review["island_sha1"],
             review["source_sha256"]) == (6068, 1, 5, PROFILE, expected_zib), "登记测点与地形不匹配")
    terrain = (group / "terrain.bin").read_bytes()
    if terrain[:4] == b"ZZG1":
        expected, = struct.unpack_from("<Q", terrain, 4)
        terrain = zlib.decompress(terrain[12:])
        require(len(terrain) == expected, "压缩地形长度不符")
    require(terrain[:4] == b"ZZWG", "terrain.bin 不是完整地形")
    zib = (group / "watershed/island-1.zib").read_bytes()
    path = group / "watershed/weather.bin"
    raw = path.read_bytes()
    require(digest(zib) == expected_zib and digest(raw) == WEATHER, "封存源指纹不符")
    source = _core.HydroSource(zib, raw, 42, 6068, 1, PROFILE, *OPEN)
    require((source.zib_sha256, source.weather_sha256) == (expected_zib, WEATHER), "C++ 指纹不符")
    weather = published_weather(Archive(path, b"ZWW1", 6068, PROFILE))
    require(len(weather["rain_mm"]) == YEAR * 6 and weather["day_seconds"] == DAY, "天气日历不符")
    return source, weather


def check_intervals(h, rain, rates):
    """整段与分段都走反序列化后的 C++ 查询。独立求和使用 Python fsum。"""
    daily = [h.integrate(d*DAY, (d+1)*DAY) for d in range(len(rain))]
    errors = [abs(q.rain_mm - r) for q, r in zip(daily, rain, strict=True)]
    require(len(rates) == len(rain) and max(errors) <= .001, "逐日降水不守恒")
    for p, knots in zip(rain, rates, strict=True):
        require(min(knots) >= 0 and (p > 0 or max(knots) == 0), "日内出现负雨或干日有雨")
    melt = max(range(YEAR), key=lambda d: daily[d].melt_mm)
    storm = max(range(YEAR), key=rain.__getitem__)
    require(daily[melt].melt_mm > 0 and rain[72] == 0 and rain[storm] > 0, "缺少指定情景")
    windows = {
        "dry": (72*DAY+3499.125, 72*DAY+49000.75),
        "storm": (storm*DAY-11.375, (storm+1)*DAY+2.5),
        "snowmelt": (melt*DAY+0.25, (melt+1)*DAY+171.875),
        "opening": (84*DAY+80001.25, 87*DAY+173.375),
    }
    cases = []
    fields = ("supply_m3", "fast_m3", "base_m3", "lake_rain_m3")
    for name, (begin, end) in windows.items():
        full = h.integrate(begin, end)
        for steps in ((1,), (37,), (600,), (3600,), (0.125, 7199.5, 37, 913.875)):
            t, i = begin, 0
            parts = [[] for _ in fields]
            while t < end:
                stop = min(t + steps[i % len(steps)], end)
                q = h.integrate(t, stop)
                for part, field in zip(parts, fields):
                    part.append(getattr(q, field))
                t = stop
                i += 1
            delta = {}
            for part, field in zip(parts, fields):
                target = getattr(full, field)
                require(min(part) >= 0, "负供水")
                diff = abs(math.fsum(part) - target)
                require(diff <= 1.e-10 * max(1., target), f"{name} 的 {field} 分段不守恒")
                delta[field] = dict(absolute_m3=diff, relative=diff/target if target else 0.)
            cases.append(dict(case=name, interval_s=[begin, end], step_s=steps, pieces=i,
                              supply_m3=full.supply_m3, error=delta))
    all_errors = [e for c in cases for e in c["error"].values()]
    six = h.integrate(0, len(rain)*DAY)
    return dict(days=len(rain), dry_days=rain.count(0.), max_day_error_mm=max(errors),
                rain_total_mm=math.fsum(rain), six_year_error_mm=abs(six.rain_mm-math.fsum(rain)),
                melt_day=melt, melt_mm=daily[melt].melt_mm, storm_day=storm,
                max_abs_m3=max(e["absolute_m3"] for e in all_errors),
                max_rel=max(e["relative"] for e in all_errors), partitions=cases)


def compare(source, h, info, rain, caves, day, seconds):
    b = source.baseline(day, seconds)
    a = h.moment(day, seconds)
    land = info["land_m2"]
    whole = land + info["lake_m2"]
    factor = .001 / DAY
    # Old calendar exposes an island-mean depth. Express it over the same
    # terrestrial area to separate the projection from the outlet selection.
    old = dict(snow_mm=b.snow_mm, fast_mm=b.fast_mm, slow_mm=b.slow_mm,
               rain_mm_day=rain[day], runoff_m3s=b.runoff_mm_day*land*factor,
               base_m3s=b.baseflow_mm_day*land*factor, river_out_m3s=b.total_outflow_m3s,
               lake_volume_m3=b.lake_volume_m3, lake_stage_m=b.lake_stage_m,
               lake_outflow_m3s=b.lake_outflow_m3s, lake_rain_m3s=sum(b.lake_area_m2)*rain[day]*factor,
               lake_loss_m3s=sum(b.lake_area_m2)*info["lake_loss_m_day"]/DAY,
               cave_m3s=[b.cavity_flow_m3s[c] for c, j in caves])
    transfers = a.pop("transfer_m3s")
    a["cave_m3s"] = [transfers[j] for c, j in caves]
    for row in (a, old):
        row["rain_mm"] = rain[day]
        row["rain_m3"] = whole*rain[day]*.001
        row["rain_rate_m3s"] = whole*row["rain_mm_day"]*factor
        row["total_lake_m3"] = sum(row["lake_volume_m3"])
        row["total_cave_m3s"] = sum(row["cave_m3s"])
        for key in ("snow", "fast", "slow"):
            row[key+"_m3"] = land*row[key+"_mm"]*.001
        require(len(row["lake_stage_m"]) == len(row["lake_volume_m3"]) == 30 and
                len(row["cave_m3s"]) == 36, "库容、水位或暗河记录缺失")
    old["elapsed_rain_mm"] = rain[day]*seconds/DAY
    a["elapsed_rain_mm"] = h.integrate(day*DAY, day*DAY+seconds).rain_mm
    # Diagnostic counterfactual only. It never enters the integration or routing.
    uniform = a["runoff_m3s"] * land * info["reference_runoff_ratio"] / info["effective_m2"]
    budget = dict(phase6_land_minus_outlet=old["runoff_m3s"]-old["river_out_m3s"],
                  storm_and_continuous_release=uniform-old["runoff_m3s"],
                  spatial_runoff=a["runoff_m3s"]-uniform,
                  lake_rain=a["lake_rain_m3s"], lake_loss=-a["lake_loss_m3s"],
                  lake_storage=-a["lake_change_m3s"], rim=-a["rim_out_m3s"],
                  unlinked_spill=-a["unlinked_spill_m3s"])
    residual = a["river_out_m3s"]-old["river_out_m3s"]-math.fsum(budget.values())
    require(abs(residual) < 1.e-9, "河口水账未闭合")
    return dict(phase6=old, hydro1=a, outlet_delta_terms_m3s=budget,
                closure_error_m3s=abs(residual))


def average(rows):
    first = rows[0]
    if isinstance(first, dict):
        return {k: average([r[k] for r in rows]) for k in first}
    if isinstance(first, list):
        return [math.fsum(v)/len(rows) for v in zip(*rows, strict=True)]
    return math.fsum(rows)/len(rows)


def difference(row):
    def subtract(a, b):
        if isinstance(a, list):
            return [x-y for x, y in zip(a, b, strict=True)]
        return a-b
    return {k: subtract(row["hydro1"][k], v) for k, v in row["phase6"].items()}


def audit(source, h, weather, archive):
    info = h.summary()
    rates = info.pop("rates")
    rain = weather["rain_mm"]
    intervals = check_intervals(h, rain, rates)
    links = info["links"]
    caves = sorted((t[4], j) for j, t in enumerate(links) if t[4] >= 0)
    r = info["reaches"]
    counts = dict(reach_reach=sum(t[0]<r and t[2]<r and t[4]<0 for t in links),
                  reach_lake=sum(t[2]>=r for t in links), lake_reach=sum(t[0]>=r for t in links),
                  sink_spring=len(caves))
    require(len(links) == sum(counts.values()) and len(set(c for c, j in caves)) == 36, "内部转移未配对")
    info["links_by_kind"] = counts
    info["cavity_ids"] = [c for c, j in caves]
    info["unlinked_lakes"] = sorted(set(range(info["lakes"])) - {t[0]-r for t in links if t[0]>=r})
    year = [compare(source, h, info, rain, caves, d, OPEN[1]) for d in range(YEAR)]
    peak = max(range(YEAR), key=lambda d: year[d]["phase6"]["river_out_m3s"])
    mean = average(year)
    evidence = ROOT / "tools/terrain-view/evidence/6068-phase6/stage2/island-1-result.json"
    reference = json.loads(evidence.read_bytes())
    require((reference["sha256"], reference["weather_sha256"]) == (ZIB, WEATHER), "历史对照源不符")
    daily_errors = [abs(row["phase6"]["river_out_m3s"] - ref) for row, ref in
                    zip(year, reference["year0_daily_outflow_m3s"], strict=True)]
    require(peak == 178 and max(daily_errors) < 1.e-9, "阶段六逐日基准复核失败")
    points = {f"{d}_0730": year[d] for d in (72, 85, peak)}
    points["85_0950"] = compare(source, h, info, rain, caves, 85, 35400)
    points["year0_mean_0730"] = mean
    for row in points.values():
        row["delta"] = difference(row)
    full = h.integrate(0., YEAR*DAY)
    ledger = h.year_budget(0)
    residual = full.rain_m3 - math.fsum(ledger.values())
    supply_error = full.supply_m3 - math.fsum(ledger[k] for k in
        ("river_m3", "rim_m3", "unlinked_spill_m3", "lake_loss_m3", "lake_storage_change_m3"))
    require(abs(residual) < 1.e-10*full.rain_m3 and abs(supply_error) < 1.e-10*full.supply_m3,
            "全年实际进出水与库存变化不闭合")
    info["no_local_cells"] = [i for i, area in enumerate(info["catchment_m2"]) if area == 0.]
    require(math.fsum(info["catchment_m2"]) == info["land_m2"] + info["lake_m2"], "集水面积不闭合")
    info["internal_net_m3s"] = math.fsum(
        sign*q for q in h.moment(*OPEN)["transfer_m3s"] for sign in (-1, 1))
    require(info["internal_net_m3s"] == 0., "内部转移未闭合")
    return dict(format="ZHY1", version=1, bytes=len(archive), hydro_sha256=digest(archive),
                crc32=f"{struct.unpack_from('<I', archive, 12)[0]:08x}", seed=42, node_id=6068, island_id=1,
                zib_sha256=ZIB, island_sha1=PROFILE, weather_sha256=WEATHER, weather_magic="ZWW1",
                antecedent_days=len(weather.get("antecedent_rain_mm", [])), summary=info, integrals=intervals,
                phase6_reference=dict(path=evidence.relative_to(ROOT).as_posix(),
                                      max_daily_error_m3s=max(daily_errors),
                                      archived_mean_m3s=reference["average_m3s"],
                                      brief_mean_m3s=12.69,
                                      measured_minus_brief_m3s=mean["phase6"]["river_out_m3s"]-12.69),
                annual_peak_day=peak, hydro_peak_day=max(range(YEAR), key=lambda d: year[d]["hydro1"]["river_out_m3s"]),
                year0_integrated=dict(**ledger, residual_m3=residual, supply_error_m3=supply_error,
                                      river_mean_m3s=ledger["river_m3"]/(YEAR*DAY),
                                      rain_m3=full.rain_m3, fast_m3=full.fast_m3,
                                      base_m3=full.base_m3, lake_rain_m3=full.lake_rain_m3),
                samples=points, max_closure_error_m3s=max(x["closure_error_m3s"] for x in year),
                definitions=[
                    "日号从零起。ZWW1 无上年数组，按阶段六第 0 天零点原始库存起算。日内雨型只由相邻日总量重构，非小时观测。",
                    "封存摘要约 12.69 m³/s 未给出另一个逐日序列，按源 SHA 匹配的逐日档案与直接回放核验，保留差额。",
                    "年均按阶段六取第 0 至 335 日每天 07:30 的算术平均。年积分另列。delta 为 hydro1 减 phase6。",
                    "全年积分对六个固定日内堰流子步逐笔累计，体积总账另用首尾雪、地下库与湖库存复核。地表损失为扣除有效产流后的液态余量，未拆分蒸散和深漏。",
                    "面积按 100 m 源网格的连续岸距正值格心计。短河段无独属格时只接收真实上游，不填最低流量。最后一项集水面积为直排岛缘。",
                    "两侧 mm 库存取非湖面陆地均深。阶段六原生平均产流按同一陆地面积换算，旧河口只含有河出口，含瞬时河站退水及季节溪规则。",
                    "出流差分解依次为旧陆地产流与旧河口的口径差、新雨型与连续退水、局部径流率、湖面直接雨、蒸渗、蓄变、无河坡面和未登记下游的溢流。负号代表从河口扣除。",
                    "空间项用同一解析退水深分别在母网局部径流率与原岛均径流率上积分。反事实只参与归因。格心落在可达满溢湖面内只收直接雨，蒸渗按在库水面算。",
                    "阶段六按年均入湖量乘产流因子，暗河取原站段最低可分流量。新账按河湖有向连接接收上游和增量，暗河仅从落水站及上游可用水分流，返泉同额归还。",
                    "湖数组按 ZIB 湖号，暗河按 cavity_ids。links 列为源、源站、汇、汇站、暗河号和比例。河段在前，湖号加河段数。暗河总流量是内部转移，不计新增。",
                ])


def publish(path, data, root=DEST):
    # Resolve all parents before writing and replace files, never write through
    # a pre-existing link to a sealed sample.
    require(path.resolve() == path.absolute() and root in path.parents, f"拒绝写入链接或外部目录 {path}")
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temp:
        temp.write(data)
    Path(temp.name).replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    stages = parser.add_mutually_exclusive_group()
    stages.add_argument("--hydro1", action="store_true", help="从阶段六制备原样板（默认）")
    stages.add_argument("--hydro2", action="store_true", help="对独立切穿岛缘群包制备同源伴生档")
    args = parser.parse_args()
    dest = HYDRO2 if args.hydro2 else DEST
    if args.hydro2:
        skyisle_gen.__path__.insert(0, str(dest / "native"))
        from skyisle_gen import _core
        record = json.loads((dest / "body-generation.json").read_bytes())
        require(Path(_core.__file__).parent == dest / "native" and
                digest(Path(_core.__file__).read_bytes()) == record["native_sha256"], "生成器内核不匹配")
    reference, weather = read_sources()
    source = read_sources(dest, record["sha256"])[0] if args.hydro2 else reference
    archive = source.build().encode()
    h = source.decode(archive)
    require(h.encode() == archive and zlib.crc32(archive[16:]) == struct.unpack_from("<I", archive, 12)[0],
            "伴生档往返或 CRC 不符")
    # 历史逐日基准仍由封存包独立回放。候选供水、配对与守恒取自新档。
    report = audit(reference, h, weather, archive)
    if args.hydro2:
        report.update(zib_sha256=source.zib_sha256, sample="hydro2", reference_zib_sha256=ZIB)
        for row in report["samples"].values():
            row["hydro2"] = row.pop("hydro1")
        report["definitions"] = [line.replace("hydro1", "hydro2") for line in report["definitions"]]
    for f in ([] if args.hydro2 else sorted((PHASE6 / GROUP).rglob("*"))):
        if f.is_file():
            target = DEST / f.relative_to(PHASE6)
            publish(target, f.read_bytes())
            require(digest(target.read_bytes()) == digest(f.read_bytes()), "样板复制不一致")
    publish(dest / GROUP / "watershed/island-1.hydro", archive, dest)
    path = dest / "hydro_audit.json"
    publish(path, (json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False)+"\n").encode(), dest)
    print(path, report["bytes"], report["hydro_sha256"])
    for key, row in report["samples"].items():
        print(key, "river m3/s", row["phase6"]["river_out_m3s"], row["hydro2" if args.hydro2 else "hydro1"]["river_out_m3s"])
    print({k: v for k, v in report["integrals"].items() if k != "partitions"})


if __name__ == "__main__":
    main()
