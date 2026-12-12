"""复核 6068 阶段二岸坡、解析梯度和八张同机位实拍。只读已制备的独立样板。"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

import numpy as np

from prepare_body3d_game import PHASE1, PHASE2, ROOT, WORK


def load(path):
    return json.loads(path.read_bytes())


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def bank_profiles(body):
    summary = body.summary()
    slopes = {"soil_outer": [], "rock_outer": [], "bar": []}
    errors = []
    # 每九段取站间中点。避开分段函数的站点，按左右岸法向量测横坡。
    for rid, reach in enumerate(summary["reaches"]):
        for j in range(2, len(reach["stations"]) - 2, 9):
            arc, asymmetry = reach["sections"][j:j+2, [0, 5]].mean(axis=0)
            lines = np.asarray(body.bank_lines(rid, arc))
            for side, sign in enumerate((1, -1)):
                hard = reach["bank_material"][j, 1 + side]
                outer = sign * asymmetry > 0
                delta = lines[3 + side] - lines[0]
                if np.linalg.norm(delta) < 1e-6:
                    continue
                x, z = lines[0] + delta * (0.5 if hard or outer else 0.8)
                sf = body.sample_surface(x, z)
                nx, ny, nz = sf["normal"]
                h = .001
                def height(dx, dz):
                    return body.sample_surface(x+dx, z+dz)["ground_y"]
                errors.append(np.hypot((height(h, 0)-height(-h, 0))/(2*h) + nx/ny,
                                       (height(0, h)-height(0, -h))/(2*h) + nz/ny))
                if reach["is_ephemeral"] or abs(asymmetry) < .35 or sf["zone"] != 1:
                    continue
                if hard and not outer:
                    continue
                name = "rock_outer" if hard else ("soil_outer" if outer else "bar")
                slope = -np.dot([nx, nz], delta) / (ny * np.linalg.norm(delta))
                slopes[name].append(np.degrees(np.arctan(slope)))
    if not errors or not np.all(np.isfinite(errors)) or max(errors) > .001 or not all(slopes.values()):
        raise ValueError("岸坡抽样不足或解析梯度与实床不符")
    return dict(gradient_samples=len(errors), max_gradient_error=max(errors),
                slope_degrees={k: dict(n=len(v), p05_p50_p95=np.percentile(v, [5, 50, 95]).tolist())
                               for k, v in slopes.items()},
                cliff_crest=summary["breakline_kinds"].count(0), cliff_foot=summary["breakline_kinds"].count(1),
                longest_breakline_points=max(map(len, summary["breaklines"])))


def welded_rim(body):
    """检查送给网页的实际二进制表面、底面和两段侧壁，不以顶点数量代替共边检查。"""
    base = body.build_whole_island_base(8, 512.)
    info = base.metadata()
    n, t, edges = info["points"], info["triangles"], info["coast_edges"]
    nb, tb = info["bottom_vertices"], info["bottom_triangles"]
    surface = base.export_water_terrain_bytes()
    shell = base.export_terrain3d_subsurface_bytes()
    xyz = np.frombuffer(surface, "<f4", 3*n).reshape(-1, 3)
    top = np.frombuffer(surface, "<u4", 3*t, 12*n).reshape(-1, 3)
    rim = np.frombuffer(surface, "<u4", 2*edges, 12*(n+t)).reshape(-1, 2)
    bottom_xyz = np.frombuffer(shell, "<f4", 3*nb).reshape(-1, 3)
    bottom = np.frombuffer(shell, "<u4", 3*tb, 28*nb).reshape(-1, 3)
    if not edges or tb != t+4*edges or not np.array_equal(bottom[:t], top[:, [0, 2, 1]]):
        raise ValueError("底壳与顶面三角形未逐面反向对应")
    walls = bottom[t:].reshape(-1, 12)
    # 每段壁面依次有顶缘 v0,u0、中环 u1,v1 和壳沿 u2,v2。
    if (not np.array_equal(bottom_xyz[walls[:, [1, 0]]], xyz[rim])
            or not np.array_equal(walls[:, [8, 11]], rim)
            or not np.array_equal(walls[:, [2, 5]], walls[:, [7, 6]])
            or not np.array_equal(np.sort(rim[:, 0]), np.sort(rim[:, 1]))):
        raise ValueError("海岸接缝的坐标、绕序或中环索引不一致")
    return dict(points=n, triangles=t, coast_edges=edges, wall_triangles=tb-t, bottom_vertices=nb)


def captures(sample, body, weather):
    reference = load(PHASE1 / "banks/frames.json")
    current = load(sample / "banks/frames.json")
    points = load(sample / "game/groups/6068/terrain_review.json")["points"]
    sequence = [("inlet", 3, day) for day in (85, 86, 87, 94, 72)] + [("pool", 0, day) for day in (72, 85, 87)]
    if len(reference) != len(current) or len(current) != len(sequence):
        raise ValueError("原机位对照与阶段二各需八张图")
    frames = []
    for old, new, (name, index, day) in zip(reference, current, sequence):
        image = f"{name}-day{day}.png"
        point = points[index]
        water = new["water"]
        path = sample / "banks" / image
        if (old["image"] != image or new["image"] != image or new["camera"] != old["camera"]
                or water["source_calendar_day"] != day + .3125
                or struct.unpack_from(">II", path.read_bytes(), 16) != (1440, 810)):
            raise ValueError(f"{image} 机位、时间或分辨率不一致")
        state, _ = body.solve_water_moment(weather, day, 27000.)
        native = body.evaluate_water_at(point["x"], point["z"], state)["depth_m"]
        if abs(water["depth"] - native) > .001:
            raise ValueError(f"{image} 实机和源岛水深不符")
        frames.append(dict(image=image, sha256=digest(path), day=day, depth_m=water["depth"],
                           native_depth_m=native, water_revision=new["revision"]))
    return frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sample", type=Path, default=PHASE2)
    parser.add_argument("--report", type=Path, required=True)
    args = parser.parse_args()
    sample = args.sample.resolve()
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(sample / "native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather

    group = sample / "game/groups/6068"
    zib = sample / "island-1.zib"
    raw = zib.read_bytes()
    connections = load(sample / "connections.json")
    aperture = load(sample / "aperture-mesh.json")
    headless = load(sample / "game_verify_report.json")
    if (Path(_core.__file__).parent != sample / "native" or raw != (group / "watershed/island-1.zib").read_bytes()
            or digest(zib) != connections["sha256"] or digest(zib) != aperture["sha256"]
            or digest(group / "watershed/weather.bin") != connections["weather_sha256"]
            or connections["failed"] or connections["falling_stage"] or aperture["quality"]["bad"]
            or any(d["channel_vertices"] for d in aperture["days"]) or not headless["ok"]
            or load(sample / "banks/run.json")["exit_code"] != 0):
        raise ValueError("岛体、天气、网格或实机报告不匹配")
    body, _ = _core.IslandBody3D.deserialize_zib1(raw)
    if not body.alluvial_banks or (body.seed, body.node_id, body.island_id) != (42, 6068, 1):
        raise ValueError("需要 6068 群 1 号岛阶段二冲积岸坡样板")
    sig = load(WORK / "baseline/groups/6068/stamp.json")["run"]["island_sha1"]
    weather = published_weather(Archive(group / "watershed/weather.bin", b"ZWW1", 6068, sig))
    report = dict(seed=42, node=6068, island=1, zib_version=int.from_bytes(raw[4:8], "little"), bytes=len(raw), sha256=digest(zib),
                  weather_sha256=connections["weather_sha256"], **bank_profiles(body),
                  welded_rim=welded_rim(body), web_mesh=aperture["quality"], game_mesh=headless["island_regression"],
                  scene_load_ms=headless["scene_load_ms"], edit_ms=headless["edit"]["milliseconds"],
                  teleport_ms=[p["teleport_ms"] for p in headless["stations"]],
                  puddle_weight={k: v["terrace"]["puddle_weight"] for k,v in headless["days"].items()},
                  same_camera_as_phase1=True, seconds=27000, frames=captures(sample, body, weather))
    args.report.parent.mkdir(exist_ok=True, parents=True)
    args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", "utf-8")
    print(report["slope_degrees"], len(report["frames"]), "frames")


if __name__ == "__main__":
    main()
