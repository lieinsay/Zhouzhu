"""6068 岛 1 · 整岛三维连续底子（方案 A）网页可视化验收服务（仅绑定 127.0.0.1）。"""
from __future__ import annotations

import argparse
import gzip
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import sys
import threading
from urllib.parse import parse_qs, urlsplit

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
GEN = ROOT / "extern" / "skyisle-gen"

STATIC = {
    "/": ("body3d.html", "text/html"),
    "/body3d.html": ("body3d.html", "text/html"),
    "/body3d.js": ("body3d.js", "text/javascript"),
    "/body3d.css": ("body3d.css", "text/css"),
}

MAT_LABELS_ZH = {
    0: ("岛外/空气", "—", "#f4f5ee"),
    1: ("河湖冲积砂砾层", "松散无黏聚力（休止角 ~32°，饱水 ~24°），无支护真三维挖掘会坍塌滑沙", "#d9be7a"),
    2: ("风化残积/坡积松土", "弱黏聚力（休止角 ~27.5°），大跨度掏洞易塌顶，需木石支护", "#b88b58"),
    3: ("陡崖崩积碎石坡", "粗块石堆积（休止角 ~36°），孔隙大易滑落", "#a6896c"),
    4: ("海相硬石灰岩层", "高抗拉强度 ~8.2 MPa，可自承大跨度洞顶，发育岩溶溶洞与暗河", "#8fa3ad"),
    5: ("软泥灰岩隔水互层", "抗拉强度 ~2.6 MPa，低渗透隔水底板，常托举上覆岩溶地下水出泉", "#aeb59b"),
    6: ("坚硬辉长岩基底", "极坚硬 ~16.0 MPa，陡倾共轭节理成有棱有角山崖，稳固耐深挖", "#59656f"),
    7: ("深部蛇纹岩层", "变质超基性岩 ~6.4 MPa，伴生铬镍矿化", "#546e5c"),
    8: ("断层热液富金属矿脉", "顺构造断裂面斜插地底（~14.5 MPa），可顺矿苗向深处追脉开采", "#d17a22"),
    9: ("空岛闭孔浮石核心骨架", "轻质多孔玻璃质浮石（~1.9 MPa），提供整岛浮力，内含天然巨洞", "#c8bfb2"),
    10: ("天然地下溶洞/空腔", "可进入的天然三维地下空间（石灰岩溶洞大厅 / 裂隙晶洞 / 浮石巨洞）", "#1f2833"),
    11: ("地下暗河/洞穴水体", "天然溶洞廊道内的流动暗河或饱水溶潭，挖穿会有涌水", "#1d70a2"),
}


def load_runtime(native_dir: Path, zib_path: Path, group_dir: Path):
    sys.path.insert(0, str(GEN))
    sys.path.insert(0, str(ROOT / "tools" / "terrain-sample"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(native_dir.resolve()))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent != native_dir.resolve():
        raise ValueError("网页服务加载的原生 _core 目录不符")

    from skyisle_gen.web.water_source import Archive, published_weather
    stamp = json.loads((group_dir / "stamp.json").read_bytes())
    sig = stamp["run"]["island_sha1"]
    w_arch = Archive(group_dir / "watershed" / "weather.bin", b"ZWW1", 6068, sig)
    forcing = published_weather(w_arch)

    raw_zib = zib_path.read_bytes()
    body, deser_ms = _core.IslandBody3D.deserialize_zib1(raw_zib)
    water_cache = {}
    lock = threading.Lock()

    def get_water(day: int):
        day = max(0, min(int(day), len(forcing["rain_mm"]) - 1))
        with lock:
            if day not in water_cache:
                water_cache[day] = body.solve_water_moment(forcing, day, 27000.0)
            return water_cache[day]

    return _core, body, deser_ms, forcing, get_water


def make_handler(gallery_dir: Path, native_dir: Path, zib_path: Path, group_dir: Path):
    _core, body, deser_ms, _forcing, get_water = load_runtime(native_dir, zib_path, group_dir)
    report_path = gallery_dir / "report.json"
    if not report_path.is_file():
        raise ValueError(f"缺少已发布的网页验收图集：{report_path}")

    cache_lock = threading.Lock()
    cached_report = None

    def read_report():
        nonlocal cached_report
        with cache_lock:
            mtime = report_path.stat().st_mtime_ns
            if cached_report and cached_report[0] == mtime:
                return cached_report
            raw = report_path.read_bytes()
            parsed = json.loads(raw)
            assets = parsed.get("assets", {})
            for name, sha in assets.items():
                if not re.fullmatch(r"[a-z0-9_-]+\.png", name) or not re.fullmatch(r"[a-f0-9]{64}", sha):
                    raise ValueError(f"图集资源校验项无效：{name}")
            cached_report = (mtime, raw, gzip.compress(raw, compresslevel=1, mtime=0), assets)
            return cached_report

    read_report()

    class Handler(BaseHTTPRequestHandler):
        def send_bytes(self, code: int, mime: str, data: bytes, compressed: bool = False):
            self.send_response(code)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-cache")
            if compressed:
                self.send_header("Content-Encoding", "gzip")
            self.end_headers()
            self.wfile.write(data)

        def send_json(self, obj: dict):
            raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            use_gz = "gzip" in self.headers.get("Accept-Encoding", "") and len(raw) > 1024
            payload = gzip.compress(raw, compresslevel=1, mtime=0) if use_gz else raw
            self.send_bytes(200, "application/json; charset=utf-8", payload, use_gz)

        def do_GET(self):
            parsed_url = urlsplit(self.path)
            path = parsed_url.path
            qs = parse_qs(parsed_url.query)
            try:
                if path in STATIC:
                    fname, mime = STATIC[path]
                    return self.send_bytes(200, mime + "; charset=utf-8", (HERE / "static" / fname).read_bytes())

                if path == "/api/materials":
                    items = [{"id": k, "name": v[0], "mechanics": v[1], "color": v[2]} for k, v in MAT_LABELS_ZH.items()]
                    return self.send_json({"materials": items, "deserialize_ms": round(deser_ms, 2)})

                if path == "/api/section":
                    x0 = float(qs["x0"][0])
                    z0 = float(qs["z0"][0])
                    x1 = float(qs["x1"][0])
                    z1 = float(qs["z1"][0])
                    day = int(qs.get("day", ["85"])[0])
                    nx = max(64, min(420, int(qs.get("nx", ["300"])[0])))
                    ny = max(64, min(260, int(qs.get("ny", ["170"])[0])))
                    wm, solve_ms = get_water(day)
                    sec = body.sample_cross_section(x0, z0, x1, z1, nx, ny, wm)
                    sw = sec["surface_water_y"]
                    return self.send_json({
                        "line": [round(v, 2) for v in sec["line"]],
                        "length_m": round(float(sec["length_m"]), 2),
                        "y_min": round(float(sec["y_min"]), 2),
                        "y_max": round(float(sec["y_max"]), 2),
                        "nx": int(sec["nx"]),
                        "ny": int(sec["ny"]),
                        "eval_ms": round(float(sec["eval_ms"]), 2),
                        "water_solve_ms": round(float(solve_ms), 3),
                        "dist_m": np.round(sec["dist_m"], 2).tolist(),
                        "ground_y": np.round(sec["ground_y"], 2).tolist(),
                        "rock_y": np.round(sec["rock_y"], 2).tolist(),
                        "sed_base_y": np.round(sec["sed_base_y"], 2).tolist(),
                        "gabbro_base_y": np.round(sec["gabbro_base_y"], 2).tolist(),
                        "skel_top_y": np.round(sec["skel_top_y"], 2).tolist(),
                        "bottom_y": np.round(sec["bottom_y"], 2).tolist(),
                        "water_table_y": np.round(sec["water_table_y"], 2).tolist(),
                        "surface_water_y": [round(float(v), 2) if np.isfinite(v) else None for v in sw],
                        "mat_rle": _rle_encode(sec["mat_grid"].ravel()),
                        "sat_rle": _rle_encode(sec["sat_grid"].ravel()),
                    })

                if path == "/api/probe":
                    x = float(qs["x"][0])
                    z = float(qs["z"][0])
                    day = int(qs.get("day", ["85"])[0])
                    wm, solve_ms = get_water(day)
                    cx = int(np.floor((x - body.x0_m) / 256.0))
                    cz = int(np.floor((z - body.z0_m) / 256.0))
                    chunk = body.build_chunk_mesh(cx, cz, wm, 1.0)
                    top_gp = body.sample_geology_3d(x, 0.0, z)
                    # 钻孔分层摘要：从地表向下探查各岩土层与地下空腔
                    layers = []
                    if top_gp["ground_y"] > top_gp["bottom_y"]:
                        ys = np.linspace(top_gp["ground_y"] - 0.05, top_gp["bottom_y"] + 0.5, 240)
                        cur_mat = None
                        seg_top = ys[0]
                        for yv in ys:
                            gp = body.sample_geology_3d(x, float(yv), z)
                            m_id = gp["mat"]
                            if m_id != cur_mat:
                                if cur_mat is not None:
                                    layers.append({
                                        "mat": cur_mat,
                                        "name": MAT_LABELS_ZH[cur_mat][0],
                                        "mechanics": MAT_LABELS_ZH[cur_mat][1],
                                        "top_y": round(float(seg_top), 2),
                                        "bot_y": round(float(yv), 2),
                                        "thick_m": round(float(seg_top - yv), 2),
                                    })
                                cur_mat = m_id
                                seg_top = float(yv)
                        if cur_mat is not None:
                            layers.append({
                                "mat": cur_mat,
                                "name": MAT_LABELS_ZH[cur_mat][0],
                                "mechanics": MAT_LABELS_ZH[cur_mat][1],
                                "top_y": round(float(seg_top), 2),
                                "bot_y": round(float(ys[-1]), 2),
                                "thick_m": round(float(seg_top - ys[-1]), 2),
                            })
                    return self.send_json({
                        "x": round(x, 2),
                        "z": round(z, 2),
                        "chunk": [cx, cz],
                        "chunk_build_ms": round(float(chunk["build_ms"]), 2),
                        "water_solve_ms": round(float(solve_ms), 3),
                        "chunk_vertices": int(chunk["vertex_count"]),
                        "chunk_triangles": int(chunk["triangle_count"]),
                        "chunk_hard_faces": int(np.sum(chunk["hard_face"])),
                        "ground_y": round(float(top_gp["ground_y"]), 2),
                        "rock_y": round(float(top_gp["rock_y"]), 2),
                        "soil_thick_m": round(float(max(0.0, top_gp["ground_y"] - top_gp["rock_y"])), 2),
                        "water_table_y": round(float(top_gp["water_table_y"]), 2),
                        "water_table_depth_m": round(float(max(0.0, top_gp["ground_y"] - top_gp["water_table_y"])), 2),
                        "bottom_y": round(float(top_gp["bottom_y"]), 2),
                        "layers": layers,
                    })

                if path.startswith("/data/"):
                    asset = path.removeprefix("/data/")
                    _, raw, packed, assets = read_report()
                    if asset == "report.json":
                        use_gz = "gzip" in self.headers.get("Accept-Encoding", "")
                        return self.send_bytes(200, "application/json; charset=utf-8", packed if use_gz else raw, use_gz)
                    if asset in assets:
                        img = (gallery_dir / asset).read_bytes()
                        if hashlib.sha256(img).hexdigest() != assets[asset]:
                            raise ValueError("图像文件哈希与报告记录不符")
                        return self.send_bytes(200, "image/png", img)

                self.send_error(404)
            except (KeyError, ValueError, OSError) as exc:
                if isinstance(exc, (BrokenPipeError, ConnectionResetError)):
                    return
                self.send_bytes(409, "text/plain; charset=utf-8", str(exc).encode("utf-8"))

        def log_message(self, *_):
            pass

    return Handler


def _rle_encode(arr: np.ndarray) -> list[int]:
    if arr.size == 0:
        return []
    changes = np.flatnonzero(arr[1:] != arr[:-1]) + 1
    starts = np.r_[0, changes]
    lengths = np.diff(np.r_[starts, arr.size])
    vals = arr[starts]
    out = np.empty(vals.size * 2, dtype=np.int32)
    out[0::2] = vals
    out[1::2] = lengths
    return out.tolist()


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", type=int, default=8666)
    ap.add_argument("--gallery", type=Path, default=ROOT / "build" / "island-body-6068" / "gallery")
    ap.add_argument("--native", type=Path, default=ROOT / "build" / "island-body-6068" / "native")
    ap.add_argument("--zib", type=Path, default=ROOT / "build" / "island-body-6068" / "island-1.zib")
    ap.add_argument("--group", type=Path, default=ROOT / "build" / "reach-review-6068" / "both-6m" / "groups" / "6068")
    args = ap.parse_args()
    with ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(args.gallery, args.native, args.zib, args.group)) as srv:
        print(f"整岛三维连续底子验收台 http://127.0.0.1:{args.port}/body3d.html", flush=True)
        srv.serve_forever()
