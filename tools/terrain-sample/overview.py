"""把候选游戏栅格投影到现有岛群二维调试台；米制三角面与动态水情另由 water.html 读取。"""
import hashlib
import json
import struct
import zlib

import numpy as np


def write_overview(ctx, group, stamp):
    from skyisle_gen.island import generate, resolve_island_settings
    from skyisle_gen.island.output import write_terrain, write_preview, write_preview_main

    packed = (group/"terrain.bin").read_bytes()
    raw = zlib.decompress(packed[12:]) if packed[:4] == b"ZZG1" else packed
    if packed[:4] == b"ZZG1" and struct.unpack_from("<Q", packed, 4)[0] != len(raw):
        raise ValueError("样板地形长度不符")
    magic, version, rows, cols, spacing, x0, z0 = struct.unpack_from("<4sIIIddd", raw)
    size = rows * cols
    if magic != b"ZZWG" or version != 8 or len(raw) != 40+36*size:
        raise ValueError("样板总览需要 ZZWG v8 岛群地形")
    signature = hashlib.sha256(packed).hexdigest()
    out = ctx.out_dir/"islands"/"6068"
    meta_file = out/"island.json"
    if meta_file.is_file():
        meta = json.loads(meta_file.read_bytes())["meta"]
        if (meta.get("terrain_sample", {}).get("grid_sha256") == signature and
                meta.get("stamp") == resolve_island_settings(ctx).stamp and (out/"sample_wet.npy").is_file()):
            return
    out, g = generate(ctx, 6068, return_state=True, log=lambda *_: None,
                      sets=["island.hydro.capture_topographic_v1=true", "island.hydro.reach_geometry_v1=true",
                            "island.watershed.group_refinement=0"])
    raster = g["json"]["raster"]
    ox, oy = raster["origin_km"]
    if (g["height"].shape != (rows, cols) or abs(raster["res_m"]-spacing) > 1e-8 or
            abs(1000*ox+spacing/2-x0) > .1 or abs(-1000*oy+spacing/2-z0) > .1):
        raise ValueError("发布包与群调试台的原生岸线坐标不符")

    def layer(dtype, offset):
        return np.frombuffer(raw, dtype, size, 40+offset*size).reshape(rows, cols)

    ids = g["island_id"]
    land = ids >= 0
    if np.any(ids[land] != layer("u1", 8)[land]):
        raise ValueError("发布地形与群总览的陆地岛号不符")
    g["height"] = np.where(land, layer("<f4", 0), np.nan)
    g["landcover"] = layer("u1", 9)
    g["lith"] = layer("u1", 30)
    g["coast_dist_m"] = layer("<f4", 4)
    selected = ids == 1
    for key in ("stream", "river", "lake", "floodplain", "river_water", "w_ch_m", "d_ch_m", "floor_w_m", "confine"):
        if key in g:
            g[key][selected] = 0
    # The source provides an open-water flag per native cell, not a measured
    # width, lake level or perennial channel at every point inside the square.
    wet = np.where(selected, layer("u1", 10), 0).astype("u1")
    g["river_lines"] = [line for line in g["river_lines"] if line["island"] != 1]
    # The legacy annual reach tables reference the original set of line indices.
    # The sample's opening hydrograph and reach survey are available in water.html.
    g.pop("rivernet", None)
    g["springline"] = [s for s in g.get("springline", []) if s["island"] != 1]
    world = json.loads((group/"world.json").read_bytes())
    for island, published in zip(g["json"]["islands"], world["islands"], strict=True):
        island["peak_m"] = published["peak_m"]
    opening = world["hydro"]["watershed_calendar_day"]
    g["json"]["meta"]["terrain_sample"] = {"grid_sha256": signature, "island": 1, "day": int(opening),
                                          "seconds": round((opening % 1)*86400), "model": "快速地貌样板"}
    g["json"]["islands"][1].update(n_lakes=None, has_perennial_river=None)
    g["json"]["meta"]["seconds"] = stamp["direct_formation"][0]["bed_ready_elapsed_s"]
    write_terrain(out, g)
    write_preview(out, g)
    write_preview_main(out, g)
    np.save(out/"sample_wet.npy", wet, allow_pickle=False)
