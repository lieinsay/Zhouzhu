"""用真实地下网格、六日逐站水情和同一断面上的钻孔检查 6068 岛 1。"""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import sys

import numpy as np

from audit_body3d import DAYS, ROOT, WORK


def check_balance(body, control, reaches, weather):
    days = []
    before = control.summary()["reaches"]
    if len(before) != len(reaches) or any(not np.array_equal(a["stations"], b["stations"])
                                          for a, b in zip(before, reaches)):
        raise ValueError("阶段二河网断面不同，不能对照")
    for day in DAYS:
        ref, _ = control.solve_water_moment(weather, day, 27000.)
        state, _ = body.solve_water_moment(weather, day, 27000.)
        flow = state.cavity_flow_m3s
        errors, diversions = [], {}
        for k, r in enumerate(reaches):
            q = np.asarray(state.reach_flow_m3s[k]).copy()
            lake = r["from_lake"]
            if lake >= 0:
                # 重新雕刻洞口后按实床重算库容，湖口出流变化与暗河分流单独核对。
                q -= state.lake_outflow_m3s[lake] - ref.lake_outflow_m3s[lake]
            i = r["into_cavity"]
            if i >= 0:
                start, stop = r["sink_station"], r["spring_station"]
                if i in diversions or i != r["from_cavity"] or not 0 <= start < stop < len(q) or flow[i] <= 0:
                    raise ValueError(f"暗河 {i} 无有效落水与返泉关系")
                diversions[i] = flow[i]
                q[start:stop] += flow[i]
            errors.append(float(np.max(np.abs(q - ref.reach_flow_m3s[k]))))
        if not diversions or max(errors) > 1.e-9 or abs(sum(diversions.values()) - sum(flow)) > 1.e-9:
            raise ValueError("地表及暗河水账不闭合")
        days.append(dict(day=day, active=len(diversions), transfer_m3s=sum(flow), max_error_m3s=max(errors),
                         max_storage_change_m3=float(np.max(np.abs(np.subtract(ref.lake_volume_m3, state.lake_volume_m3))))))
    return days


def check_shell(body, base, meta):
    raw = base.export_terrain3d_subsurface_bytes()
    offset = 28*meta["bottom_vertices"] + 12*meta["bottom_triangles"]
    nv, nt = meta["cavity_vertices"], meta["cavity_triangles"]
    xyz = np.frombuffer(raw, "<f4", 3*nv, offset).reshape(-1, 3) + meta["origin"]
    kinds = (np.frombuffer(raw, "<u4", nv, offset + 24*nv) >> 16) & 15
    tri = np.frombuffer(raw, "<u4", 3*nt, offset + 28*nv).reshape(-1, 3)
    if not np.isfinite(xyz).all() or not np.all(kinds[tri] == kinds[tri[:, :1]]):
        raise ValueError("地下网格坐标或归属错误")
    result = {}
    for kind, name in ((1, "ore"), (2, "pumice")):
        faces = tri[kinds[tri[:, 0]] == kind]
        points = np.vstack([xyz[kinds == kind], xyz[faces].mean(axis=1)])
        margin = float("inf")
        for x, y, z in points:
            s = body.sample_surface(x, z)
            lo, hi = ((s["skel_top_y"], s["rock_y"]) if kind == 1 else (s["bottom_y"], s["skel_top_y"]))
            margin = min(margin, s["coast_dist_m"], y-lo, hi-y)
        if not len(faces) or margin <= 0:
            raise ValueError(f"{name} 网格穿出围岩，最小净距 {margin} 米")
        result[name] = dict(faces=len(faces), checked=len(points), min_margin_m=margin)
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--report", type=Path, required=True)
    args = ap.parse_args()
    root = ROOT / "build/island-body-6068-phase3"
    native = root / "native"
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(native))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    data = (root / "island-1.zib").read_bytes()
    body, _ = _core.IslandBody3D.deserialize_zib1(data)
    if not body.subsurface_network or Path(_core.__file__).parent != native or (
            body.seed, body.node_id, body.island_id) != (42, 6068, 1):
        raise ValueError("阶段三内核或岛体不匹配")
    old = (ROOT / "build/island-body-6068-phase2/island-1.zib").read_bytes()
    ref, _ = _core.IslandBody3D.deserialize_zib1(old)
    source = WORK / "baseline/groups/6068"
    sig = json.loads((source / "stamp.json").read_bytes())["run"]["island_sha1"]
    weather = published_weather(Archive(source/"watershed/weather.bin", b"ZWW1", 6068, sig))
    summary = body.summary()
    ledger = check_balance(body, ref, summary["reaches"], weather)
    base = body.build_whole_island_base(8, 512.)
    meta = base.metadata()
    cavities = meta["cavities"]
    shell = check_shell(body, base, meta)
    lenses = list(meta["strata_max_thick_m"])
    kinds = Counter(c["kind"] for c in cavities)
    hot = sorted({item["landform"] for item in meta["hotspots"]})
    if min(lenses) <= 0 or len(kinds) != 3 or 0 not in hot or 4 not in hot:
        raise ValueError(f"缺少薄层、地下类型或地貌定位 {lenses} {kinds} {hot}")
    if len({round(c["length_m"]) for c in cavities if c["kind"] == 2}) < 2:
        raise ValueError("浮石空腔长度无变化")
    branches = Counter()
    for cv in summary["cavities"]:
        for path in cv["branches"]:
            x,y,z = path[len(path)//2, :3]
            if body.sample_geology_3d(x,y,z)["cavity_id"] != cv["id"]:
                raise ValueError(f"钻孔没有命中支路 {cv['id']}")
            branches[cv["kind"]] += 1
    rows = []
    for kind in range(3):
        item = next(c for c in cavities if c["kind"] == kind)
        x,y,z = item["center"]
        sec = body.sample_cross_section(x-360.,z,x+360.,z,401,599,body.solve_water_moment(weather,85,27000.)[0])
        hits = int(np.isin(sec["mat_grid"], [8,10,11]).sum())
        if hits == 0:
            raise ValueError(f"过地下实体 {item['id']} 的剖面为空")
        rows.append(dict(id=item["id"],kind=kind,feature_pixels=hits,eval_ms=sec["eval_ms"]))
    out = dict(seed=42,node=6068,island=1,version=int.from_bytes(data[4:8],"little"),bytes=len(data),
               sha256=hashlib.sha256(data).hexdigest(),control_sha256=hashlib.sha256(old).hexdigest(),
               days=ledger,counts=dict(kinds),branches=dict(branches),shell=shell,sections=rows,
               maximum_m=lenses,mean_m=meta["strata_mean_thick_m"],landform_ids=hot,cavities=cavities)
    args.report.parent.mkdir(parents=True,exist_ok=True)
    args.report.write_text(json.dumps(out,indent=2,ensure_ascii=False)+"\n",encoding="utf-8")
    print(kinds,branches,shell,rows,lenses,hot)


if __name__=="__main__":
    main()
