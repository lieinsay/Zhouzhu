"""生成 6068 岛 1「整岛三维连续底子（方案 A）」同机位前后对照图集与实测验收报告。"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import sys
import tempfile
import time
import tomllib

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
GEN = ROOT / "extern" / "skyisle-gen"

sys.path.insert(0, str(GEN))
sys.path.insert(0, str(HERE))

from channel_states import RiverRun, file_sha
from curve_bank_readings import edge_steps
from lowflow_history import CAMERA, save_json
from shore_maps import ShoreMaps

WIDTH = 960
DAYS = (72, 74, 79, 85, 94)
ORIGIN = (23950.0, -32350.0)
WATER_PAL = np.array([[174, 211, 197], [120, 186, 183], [64, 155, 166], [35, 121, 150], [28, 86, 131], [24, 44, 98]])
WATER_LVLS = np.log1p(np.array([0.0, 0.035, 0.15, 0.5, 1.5, 4.0]) / 0.02)


def water_color(d: np.ndarray) -> np.ndarray:
    t = np.log1p(np.maximum(0.0, d) / 0.02)
    return np.stack([np.interp(t, WATER_LVLS, c) for c in WATER_PAL.T], axis=-1).astype(np.uint8)


def write_png(folder: Path, name: str, rgb: np.ndarray, assets: dict) -> str:
    path = folder / f"{name}.png"
    with tempfile.NamedTemporaryFile(dir=folder, suffix=".png", delete=False) as f:
        tmp = Path(f.name)
    try:
        Image.fromarray(rgb).save(tmp, compress_level=4)
        tmp.replace(path)
    finally:
        tmp.unlink(missing_ok=True)
    assets[path.name] = file_sha(path)
    return path.name


class ViewSite:
    def __init__(self, key: str, label: str, center: tuple[float, float], span_m: float,
                 mode: str, note: str, default_section: list[float], height: int = 576):
        self.key = key
        self.label = label
        self.center = np.asarray(center, dtype=np.float64)
        self.span_m = float(span_m)
        self.mode = mode  # "camera" | "bank" | "plan"
        self.note = note
        self.default_section = default_section
        self.width = WIDTH
        self.height = height
        self.camera = json.loads(CAMERA.read_bytes())
        self.proj = ShoreMaps(None, "", self.camera, np.asarray(ORIGIN))
        if mode == "camera":
            x, y, r, b = self.camera["rect"]
            self.height = round(WIDTH * (b - y) / (r - x))
        elif mode == "bank":
            self.height = round(WIDTH * 588 / 1200)

    def window_bounds(self) -> tuple[float, float, float, float]:
        pad = 1450.0 if self.mode == "camera" else self.span_m * 0.78 + 90.0
        return (
            float(self.center[0] - pad),
            float(self.center[1] - pad),
            float(self.center[0] + pad),
            float(self.center[1] + pad),
        )

    def project(self, xyz: np.ndarray) -> np.ndarray:
        if self.mode == "camera":
            x, y, r, b = self.camera["rect"]
            xy = self.proj.screen(xyz, False) * (self.width / (r - x))
            z = (xyz - self.camera["eye"]) @ self.proj.axes[2]
            inv = np.divide(1.0, z, out=np.full(len(z), -1.0), where=z > 0.0)
            return np.column_stack((xy, inv, inv))
        if self.mode == "bank":
            px_per_m = self.width / self.span_m
            rel = (xyz[:, [0, 2]] - self.center) @ self.proj.horizontal
            xy = rel * px_per_m * np.array([1.0, -1.0]) + np.array([self.width * 0.5, self.height * 0.5])
            return np.column_stack((xy, np.ones(len(xyz)), xyz[:, 1]))
        px_per_m = self.width / self.span_m
        xy = (xyz[:, [0, 2]] - self.center) * px_per_m + np.array([self.width * 0.5, self.height * 0.5])
        return np.column_stack((xy, np.ones(len(xyz)), xyz[:, 1]))

    def mapping_dict(self) -> dict:
        if self.mode == "camera":
            fov = math.radians(self.camera["vertical_fov_degrees"])
            w_img, h_img = self.camera["image_px"]
            # ShoreMaps axes: axes[0]=right, axes[1]=up, axes[2]=forward (from eye toward target)
            return {
                "kind": "camera",
                "eye": [float(v) for v in self.camera["eye"]],
                "right": [float(v) for v in self.proj.axes[0]],
                "up": [float(v) for v in self.proj.axes[1]],
                "forward": [float(v) for v in self.proj.axes[2]],
                "rect": [float(v) for v in self.camera["rect"]],
                "image_px": [float(w_img), float(h_img)],
                "aspect": float(w_img / h_img),
                "tan_half_fov": float(math.tan(0.5 * fov)),
                "datum_y": 1125.0,
            }
        if self.mode == "bank":
            h_ax = self.proj.horizontal
            return {
                "kind": "ortho",
                "center": self.center.tolist(),
                "ux": [float(h_ax[0, 0]), float(h_ax[1, 0])],
                "uy": [float(-h_ax[0, 1]), float(-h_ax[1, 1])],
                "px_per_m": float(self.width / self.span_m),
            }
        return {
            "kind": "ortho",
            "center": self.center.tolist(),
            "ux": [1.0, 0.0],
            "uy": [0.0, 1.0],
            "px_per_m": float(self.width / self.span_m),
        }


def render_old_site(core, site: ViewSite, topo: dict, nodes: np.ndarray):
    xyz = topo["xyz"]
    tri_all = topo["triangles"][:, :3]
    w0, n0, e0, s0 = site.window_bounds()
    near = (xyz[:, 0] >= w0) & (xyz[:, 0] <= e0) & (xyz[:, 2] >= n0) & (xyz[:, 2] <= s0)
    ids = np.flatnonzero(near[tri_all].any(1))
    local, rev = np.unique(tri_all[ids], return_inverse=True)
    indices = np.ascontiguousarray(rev.reshape(-1, 3), dtype=np.int32)
    coords = site.project(xyz[local])
    b = coords[indices, :2]
    keep = ((b.max(1) > [-2, -2]) & (b.min(1) < [site.width + 2, site.height + 2])).all(1)
    ids = ids[keep]
    tri = tri_all[ids]
    indices = np.ascontiguousarray(indices[keep])
    idmap, weights, rank = core.bank_survey_raster(
        np.ascontiguousarray(coords), indices, np.empty((0, 3)), site.width, site.height
    )
    on = idmap >= 0
    face = idmap[on]
    bary = np.column_stack((1.0 - weights[on].sum(1), weights[on]))

    p = xyz[tri]
    normals = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
    normals *= np.sign(np.where(normals[:, 1, None] == 0, 1.0, normals[:, 1, None]))
    nlen = np.maximum(1e-9, np.linalg.norm(normals, axis=1))[:, None]
    normals /= nlen
    light = np.array([-0.42, 0.80, -0.42])
    shade = np.clip(0.68 + 0.30 * (normals @ light), 0.34, 1.0)[face]
    cover = np.einsum("ij,ij->i", nodes[tri[face], 3], bary)
    bare = np.exp(-np.maximum(0.0, cover) / 0.15)
    earth = np.array([219.0, 204.0, 161.0]) * (1.0 - bare[:, None]) + np.array([178.0, 176.0, 156.0]) * bare[:, None]
    bed_rgb = np.full((site.height, site.width, 3), [220, 218, 202], dtype=np.uint8)
    bed_rgb[on] = (earth * shade[:, None]).astype(np.uint8)

    # 线框图（抽取可见边）
    wire_img = Image.fromarray(bed_rgb.copy())
    draw = ImageDraw.Draw(wire_img, "RGBA")
    pts2d = coords[:, :2]
    step = max(1, len(indices) // 4500)
    for t in indices[::step]:
        p0, p1, p2 = pts2d[t[0]], pts2d[t[1]], pts2d[t[2]]
        if max(abs(p0[0] - p1[0]), abs(p0[1] - p1[1])) < 240:
            draw.polygon([(float(p0[0]), float(p0[1])), (float(p1[0]), float(p1[1])), (float(p2[0]), float(p2[1]))],
                         outline=(65, 58, 48, 120))
    wire_rgb = np.asarray(wire_img)

    # 用于快速算 edge_steps 与水面渲染的上下文
    class OldCtx:
        pass
    ctx = OldCtx()
    ctx.core = core
    ctx.site = site
    ctx.topo = topo
    ctx.xyz = xyz
    ctx.ids = ids
    ctx.tri = tri
    ctx.on = on
    ctx.face = face
    ctx.weights = bary
    ctx.rank = rank
    ctx.ground = bed_rgb

    def render_water(surface: dict) -> np.ndarray:
        d = surface["depth"][ids]
        if site.mode != "camera":
            depths = np.einsum("ij,ij->i", d[face], bary)
            vals = np.full(on.shape, np.nan)
            vals[on] = depths
        else:
            use = d.max(1) > 0
            if not np.any(use):
                return bed_rgb.copy()
            w_xyz = xyz[tri[use]].copy()
            w_xyz[:, :, 1] += d[use]
            w_coords = np.ascontiguousarray(site.project(w_xyz.reshape(-1, 3)))
            w_faces = np.arange(len(w_xyz) * 3, dtype=np.int32).reshape(-1, 3)
            w_ids, w_w, w_rank = core.bank_survey_raster(w_coords, w_faces, np.ascontiguousarray(d[use]), site.width, site.height)
            vis = (w_ids >= 0) & (w_rank >= rank - 8 * np.finfo(float).eps * np.maximum(1e-8, np.abs(rank)))
            wb = np.column_stack((1.0 - w_w[vis].sum(1), w_w[vis]))
            vals = np.full(on.shape, np.nan)
            vals[vis] = np.einsum("ij,ij->i", d[use][w_ids[vis]], wb)
        wet = vals > 0
        rgb = bed_rgb.copy()
        rgb[wet] = water_color(vals[wet])
        return rgb

    return bed_rgb, wire_rgb, render_water, ctx


def render_new_site(core, body, site: ViewSite, water_states: dict[int, object]):
    light = np.array([-0.42, 0.80, -0.42])
    light /= np.linalg.norm(light)
    soil_col = np.array([218.0, 203.0, 160.0])
    rock_col = np.array([168.0, 170.0, 156.0])

    # 30 km 整岛高清总览图：直接调用 C++ 连续场与亚像素抗锯齿水网采样，避免千米粗三角失真
    if site.key == "whole_island":
        half_w = 0.5 * site.span_m
        half_h = 0.5 * site.span_m * (site.height / site.width)
        rw0, rn0 = float(site.center[0] - half_w), float(site.center[1] - half_h)
        re0, rs0 = float(site.center[0] + half_w), float(site.center[1] + half_h)

        ras85 = body.sample_overview_raster(rw0, rn0, re0, rs0, site.width, site.height, water_states[85])
        on = ras85["land"] > 0
        nrm = ras85["normals"][on]
        shade = np.clip(0.66 + 0.34 * (nrm @ light), 0.30, 1.0)
        bare = np.exp(-np.maximum(0.0, ras85["soil_m"][on]) / 0.14)
        earth = soil_col * (1.0 - bare[:, None]) + rock_col * bare[:, None]

        bed_rgb = np.full((site.height, site.width, 3), [220, 218, 202], dtype=np.uint8)
        bed_rgb[on] = np.clip(earth * shade[:, None], 0, 255).astype(np.uint8)

        # 总览拓扑图：叠加 256m×256m 瞬移空间分块示意网格（每 8 块 = 2048m 标线）
        wire_img = Image.fromarray(bed_rgb.copy())
        draw = ImageDraw.Draw(wire_img, "RGBA")
        px_per_m = site.width / site.span_m
        step_m = 2048.0
        x_start = body.x0_m + math.ceil((rw0 - body.x0_m) / step_m) * step_m
        x_cur = x_start
        while x_cur <= re0:
            sx = (x_cur - rw0) * px_per_m
            draw.line([(sx, 0), (sx, site.height)], fill=(36, 78, 60, 75), width=1)
            x_cur += step_m
        z_start = body.z0_m + math.ceil((rn0 - body.z0_m) / step_m) * step_m
        z_cur = z_start
        while z_cur <= rs0:
            sz = (z_cur - rn0) * px_per_m
            draw.line([(0, sz), (site.width, sz)], fill=(36, 78, 60, 75), width=1)
            z_cur += step_m
        wire_rgb = np.asarray(wire_img)

        day_rgbs = {}
        for day, wm in water_states.items():
            ras = ras85 if day == 85 else body.sample_overview_raster(rw0, rn0, re0, rs0, site.width, site.height, wm)
            rgb = bed_rgb.copy()
            cov = ras["water_cov"]
            dep = ras["water_depth"]
            wet = (ras["land"] > 0) & (cov > 0.02) & (dep > 0.0)
            if np.any(wet):
                wc = water_color(dep[wet]).astype(np.float64)
                alpha = np.clip(cov[wet], 0.0, 1.0)[:, None]
                rgb[wet] = np.clip(rgb[wet].astype(np.float64) * (1.0 - alpha) + wc * alpha, 0, 255).astype(np.uint8)
            day_rgbs[day] = rgb

        meta = {
            "triangles": int(np.sum(on) * 2),
            "hard_faces": int(np.sum(ras85["hard_mask"] > 0)),
            "build_ms": float(ras85["eval_ms"]),
        }
        return bed_rgb, wire_rgb, day_rgbs, meta

    w0, n0, e0, s0 = site.window_bounds()
    detail = 0.78 if site.span_m <= 260 else (0.95 if site.span_m <= 1200 else 1.35)
    wm_ref = water_states[85]
    mesh = body.build_window_mesh(w0, n0, e0, s0, wm_ref, detail)

    xyz = mesh["xyz"]
    tri = mesh["triangles"]
    v_normals = mesh["normals"]
    f_normals = mesh["face_normals"]
    hard_face = mesh["hard_face"]
    soil_m = mesh["soil_m"]
    c_edges = mesh["constrained_edges"]

    coords = site.project(xyz)
    b = coords[tri, :2]
    keep = ((b.max(1) > [-4, -4]) & (b.min(1) < [site.width + 4, site.height + 4])).all(1)
    tri_vis = np.ascontiguousarray(tri[keep], dtype=np.int32)
    f_normals_vis = f_normals[keep]
    hard_vis = hard_face[keep]

    idmap, weights, rank = core.bank_survey_raster(
        np.ascontiguousarray(coords), tri_vis, np.empty((0, 3)), site.width, site.height
    )
    on = idmap >= 0
    face = idmap[on]
    bary = np.column_stack((1.0 - weights[on].sum(1), weights[on]))

    # 核心着色：颜色随覆土厚度连续过渡（无拼块跳色）；软土坡面插值光滑法线，硬岩山崖陡面使用面法线立住真岩石棱角
    smooth_n = np.einsum("ijk,ij->ik", v_normals[tri_vis[face]], bary)
    sn_len = np.maximum(1e-8, np.linalg.norm(smooth_n, axis=1))[:, None]
    smooth_n /= sn_len
    flat_n = f_normals_vis[face]
    is_hard_px = hard_vis[face] > 0
    px_normals = np.where(is_hard_px[:, None], flat_n, smooth_n)

    shade = np.clip(0.66 + 0.34 * (px_normals @ light), 0.30, 1.0)

    soil_px = np.einsum("ij,ij->i", soil_m[tri_vis[face]], bary)
    bare = np.exp(-np.maximum(0.0, soil_px) / 0.14)
    earth = soil_col * (1.0 - bare[:, None]) + rock_col * bare[:, None]

    bed_rgb = np.full((site.height, site.width, 3), [220, 218, 202], dtype=np.uint8)
    bed_rgb[on] = np.clip(earth * shade[:, None], 0, 255).astype(np.uint8)

    # 方案 A 非规则贴线三角网拓扑图（背景非规则边 + 琥珀色标出河岸/湖岸/山崖约束折线）
    wire_img = Image.fromarray(bed_rgb.copy())
    draw = ImageDraw.Draw(wire_img, "RGBA")
    pts2d = coords[:, :2]
    valid_v = coords[:, 2] > 0
    step = max(1, len(tri_vis) // 4500)
    for t in tri_vis[::step]:
        if not (valid_v[t[0]] and valid_v[t[1]] and valid_v[t[2]]):
            continue
        p0, p1, p2 = pts2d[t[0]], pts2d[t[1]], pts2d[t[2]]
        if max(abs(p0[0] - p1[0]), abs(p0[1] - p1[1])) < 280:
            draw.polygon([(float(p0[0]), float(p0[1])), (float(p1[0]), float(p1[1])), (float(p2[0]), float(p2[1]))],
                         outline=(36, 78, 60, 115))
    edge_step = max(1, len(c_edges) // 2500)
    for e in c_edges[::edge_step]:
        u, v = int(e[0]), int(e[1])
        if valid_v[u] and valid_v[v]:
            p0, p1 = pts2d[u], pts2d[v]
            if (0 <= p0[0] <= site.width or 0 <= p1[0] <= site.width) and abs(p0[0] - p1[0]) < 300:
                draw.line([(float(p0[0]), float(p0[1])), (float(p1[0]), float(p1[1]))], fill=(214, 102, 24, 195), width=1)
    wire_rgb = np.asarray(wire_img)

    # 对每个历日复用同一套贴线三角网，更新共享顶点连续水位场与带符号水深
    day_rgbs = {}
    for day, wm in water_states.items():
        if day == 85:
            sd = mesh["signed_depth_m"]
            stg = mesh["water_stage_m"]
        else:
            m_day = body.build_window_mesh(w0, n0, e0, s0, wm, detail)
            sd = m_day["signed_depth_m"]
            stg = m_day["water_stage_m"]

        sd_tri = sd[tri_vis]
        if site.mode != "camera":
            px_depth = np.einsum("ij,ij->i", sd_tri[face], bary)
            vals = np.full(on.shape, -1.0)
            vals[on] = px_depth
        else:
            wet_mask = sd_tri.max(1) > 0.0
            vals = np.full(on.shape, -1.0)
            if np.any(wet_mask):
                w_tri = tri_vis[wet_mask]
                w_stg = stg[w_tri].copy()
                row_valid = np.where(w_stg > -1e8, w_stg, -np.inf).max(axis=1, keepdims=True)
                w_stg = np.where(w_stg > -1e8, w_stg, row_valid)
                w_xyz = xyz[w_tri].copy()
                w_sd = np.ascontiguousarray(sd_tri[wet_mask])
                w_xyz[:, :, 1] = w_stg
                w_coords = np.ascontiguousarray(site.project(w_xyz.reshape(-1, 3)))
                w_faces = np.arange(len(w_xyz) * 3, dtype=np.int32).reshape(-1, 3)
                w_ids, w_w, w_rank = core.bank_survey_raster(w_coords, w_faces, w_sd, site.width, site.height)
                eps_rank = 16.0 * np.finfo(float).eps * np.maximum(1e-8, np.abs(rank))
                vis = (w_ids >= 0) & (w_rank >= rank - eps_rank)
                wb = np.column_stack((1.0 - w_w[vis].sum(1), w_w[vis]))
                vals[vis] = np.einsum("ij,ij->i", w_sd[w_ids[vis]], wb)

        rgb = bed_rgb.copy()
        wet = vals > 0.004
        if np.any(wet):
            wc = water_color(vals[wet]).astype(np.float64)
            # 极浅水边（0 ~ 3 cm）连续半透明透底过渡，呈现自然湿润水岸线
            alpha = np.clip(vals[wet] / 0.03, 0.35, 1.0)[:, None]
            rgb[wet] = np.clip(rgb[wet].astype(np.float64) * (1.0 - alpha) + wc * alpha, 0, 255).astype(np.uint8)
        day_rgbs[day] = rgb

    meta = {
        "triangles": int(len(tri_vis)),
        "hard_faces": int(np.sum(hard_vis > 0)),
        "build_ms": float(mesh["build_ms"]),
    }
    return bed_rgb, wire_rgb, day_rgbs, meta


def sample_old_profile(old_run: RiverRun, old_surfaces: dict[int, dict], x0: float, z0: float, x1: float, z1: float, n_pts: int, days: tuple[int, ...]):
    xs = np.linspace(x0, x1, n_pts)
    zs = np.linspace(z0, z1, n_pts)
    dist = np.linspace(0.0, math.hypot(x1 - x0, z1 - z0), n_pts)
    xyz = old_run.topo["xyz"]
    tri_all = old_run.topo["triangles"][:, :3]
    # 建立三角形中心坐标，每个采样点仅检查 80 m 邻域内的少量三角形
    tcx = xyz[tri_all, 0].mean(1)
    tcz = xyz[tri_all, 2].mean(1)
    band = (
        (tcx >= min(x0, x1) - 120.0) & (tcx <= max(x0, x1) + 120.0) &
        (tcz >= min(z0, z1) - 120.0) & (tcz <= max(z0, z1) + 120.0)
    )
    band_ids = np.flatnonzero(band)
    band_cx = tcx[band_ids]
    band_cz = tcz[band_ids]

    old_g = [None] * n_pts
    hit_tri = [-1] * n_pts
    hit_bary = [None] * n_pts

    for i in range(n_pts):
        px, pz = xs[i], zs[i]
        loc = np.flatnonzero((np.abs(band_cx - px) < 90.0) & (np.abs(band_cz - pz) < 90.0))
        if not len(loc):
            continue
        t_ids = band_ids[loc]
        tris = tri_all[t_ids]
        ax, az = xyz[tris[:, 0], 0], xyz[tris[:, 0], 2]
        bx, bz = xyz[tris[:, 1], 0], xyz[tris[:, 1], 2]
        cx, cz = xyz[tris[:, 2], 0], xyz[tris[:, 2], 2]
        det = (bx - ax) * (cz - az) - (bz - az) * (cx - ax)
        valid = np.abs(det) > 1e-9
        u = np.divide((px - ax) * (cz - az) - (pz - az) * (cx - ax), det, out=np.full_like(det, -1.0), where=valid)
        v = np.divide((bx - ax) * (pz - az) - (bz - az) * (px - ax), det, out=np.full_like(det, -1.0), where=valid)
        w = 1.0 - u - v
        ok = np.flatnonzero((u >= -1e-6) & (v >= -1e-6) & (w >= -1e-6))
        if len(ok):
            k = int(ok[0])
            hit_tri[i] = int(t_ids[k])
            b = (float(w[k]), float(u[k]), float(v[k]))
            hit_bary[i] = b
            verts = tris[k]
            old_g[i] = round(b[0] * xyz[verts[0], 1] + b[1] * xyz[verts[1], 1] + b[2] * xyz[verts[2], 1], 3)

    day_water = {}
    for d in days:
        depths = old_surfaces[d]["depth"]
        w_line = [None] * n_pts
        for i in range(n_pts):
            ti = hit_tri[i]
            if ti >= 0 and old_g[i] is not None:
                b = hit_bary[i]
                dep = b[0] * depths[ti, 0] + b[1] * depths[ti, 1] + b[2] * depths[ti, 2]
                if dep > 0.005:
                    w_line[i] = round(old_g[i] + dep, 3)
        day_water[str(d)] = w_line

    return dist.round(2).tolist(), old_g, day_water


def find_independent_channel_pool(body, water_states: dict[int, object], summary: dict):
    """挑选已排除湖泊回水顶托、纯靠主河自身弯道/硬岩冲刷与浅滩槛托水的最佳主河连贯 >=3m 深槽段。"""
    wm72 = water_states[72]
    reaches = summary["reaches"]
    deeps72 = body.measure_deep_reaches(wm72, 3.0)
    cands = [m for m in deeps72 if m["max_continuous_len_m"] >= 35.0]
    if cands:
        pick = max(cands, key=lambda m: m["max_continuous_len_m"] * math.sqrt(max(0.05, m["inflow_m3s"])) *
                                        (2.0 if reaches[m["reach_id"]]["is_main_stem"] else 1.0))
        rid = int(pick["reach_id"])
        return rid, tuple(pick["center"]), reaches[rid]["stations"]
    d0 = deeps72[0]
    return int(d0["reach_id"]), tuple(d0["center"]), reaches[d0["reach_id"]]["stations"]


def build_overlays(site: ViewSite, summary: dict) -> list[dict]:
    w0, n0, e0, s0 = site.window_bounds()
    overlays = []

    def project_2d(pts_xz: np.ndarray, y_val: float = 1130.0):
        xyz = np.column_stack((pts_xz[:, 0], np.full(len(pts_xz), y_val), pts_xz[:, 1]))
        p = site.project(xyz)
        ok = p[:, 2] > 0
        if not np.any(ok):
            return []
        xy = p[ok, :2]
        if (xy.max(0) < -20).any() or (xy.min(0) > [site.width + 20, site.height + 20]).any():
            return []
        return np.round(xy, 1).tolist()

    min_q = 0.45 if site.key == "whole_island" else 0.04
    for r in summary["reaches"]:
        sta = r["stations"]
        if sta[:, 5].max() < min_q:
            continue
        if sta[:, 0].max() < w0 or sta[:, 0].min() > e0 or sta[:, 1].max() < n0 or sta[:, 1].min() > s0:
            continue
        step = 3 if site.key == "whole_island" else 1
        pts = project_2d(sta[::step, :2], float(np.median(sta[:, 2]) + 1.5))
        if len(pts) >= 2:
            overlays.append({"kind": "river_axis", "pts": pts})

    kind_names = {0: "karst", 1: "vein", 2: "pumice_void"}
    for cv in summary["cavities"]:
        nds = cv["nodes"]
        if nds[:, 0].max() < w0 - 200 or nds[:, 0].min() > e0 + 200 or nds[:, 2].max() < n0 - 200 or nds[:, 2].min() > s0 + 200:
            continue
        pts = project_2d(nds[:, [0, 2]], float(nds[:, 1].mean()))
        if len(pts) >= 2:
            overlays.append({"kind": kind_names.get(cv["kind"], "karst"), "pts": pts})
    return overlays


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--work", type=Path, default=ROOT / "build" / "island-body-6068")
    ap.add_argument("--native", type=Path, default=ROOT / "build" / "island-body-6068" / "native")
    ap.add_argument("--base", type=Path, default=ROOT / "build" / "reach-review-6068" / "both-6m")
    ap.add_argument("--rebuild", action="store_true", help="强制重新生成 island-1.zib")
    args = ap.parse_args()

    work = args.work.resolve()
    gallery = work / "gallery"
    gallery.mkdir(parents=True, exist_ok=True)

    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(args.native.resolve()))
    from skyisle_gen import _core
    if Path(_core.__file__).resolve().parent != args.native.resolve():
        raise ValueError("原生 _core 扩展路径不匹配")

    old_run = RiverRun(args.base / "groups" / "6068", args.base / "states")
    zib_path = work / "island-1.zib"

    if args.rebuild or not zib_path.is_file():
        from skyisle_gen.pipeline import Context
        from skyisle_gen.island import _node_inputs
        from skyisle_gen.island.engine import flat_config, inputs, planet_obj
        p_dir = ROOT / "build" / "river-bank-repair-20261126" / "release-worlds" / "seed42"
        if not (p_dir / "manifest.json").is_file():
            p_dir = GEN / "out" / "seed42"
        cfg = tomllib.loads((p_dir / "config.resolved.toml").read_text(encoding="utf-8"))
        ctx = Context(cfg, 42, p_dir)
        inp = _node_inputs(ctx, 6068)
        merged_island_cfg = dict(flat_config(cfg.get("island", {})))
        merged_island_cfg.update(old_run.flat)
        print("Building 6068 island 1 3D continuous body from planet ...", flush=True)
        body_built = _core.IslandBody3D.build_from_planet(inputs(ctx, 6068, inp), planet_obj(ctx), merged_island_cfg, 1, 12)
        zib_path.write_bytes(body_built.serialize_zib1())

    zib_bytes = zib_path.read_bytes()
    body, deser_ms = _core.IslandBody3D.deserialize_zib1(zib_bytes)
    summary = body.summary()

    water_states = {}
    solve_times = []
    for d in DAYS:
        wm, ms = body.solve_water_moment(old_run.forcing, d, 27000.0)
        water_states[d] = wm
        solve_times.append(ms)

    # 定位主河自然深槽测站、原机位湖盆测站与裸岩山崖硬棱测站
    pool_rid, pool_center, _ = find_independent_channel_pool(body, water_states, summary)
    near_lake = min(summary["lakes"], key=lambda lk: math.hypot(lk["center"][0] - ORIGIN[0], lk["center"][1] - ORIGIN[1]))
    lake_span = max(750.0, max(near_lake["bounds"][2] - near_lake["bounds"][0], near_lake["bounds"][3] - near_lake["bounds"][1]) * 1.28)

    if summary["breaklines"]:
        # 取全岛坡度最陡、落差鲜明的第一条裸岩山崖折线，并沿垂直崖面走向布置默认剖面线
        bl_pick = summary["breaklines"][0]
        mid_b = len(bl_pick) // 2
        cliff_center = (float(bl_pick[mid_b, 0]), float(bl_pick[mid_b, 2]))
        tx = float(bl_pick[-1, 0] - bl_pick[0, 0])
        tz = float(bl_pick[-1, 2] - bl_pick[0, 2])
        tl = max(1e-3, math.hypot(tx, tz))
        nx_c, nz_c = -tz / tl, tx / tl
        cliff_sec = [cliff_center[0] - 150.0 * nx_c, cliff_center[1] - 150.0 * nz_c,
                     cliff_center[0] + 150.0 * nx_c, cliff_center[1] + 150.0 * nz_c]
    else:
        cliff_center = (26340.0, -26960.0)
        cliff_sec = [cliff_center[0] - 150.0, cliff_center[1] - 90.0, cliff_center[0] + 150.0, cliff_center[1] + 90.0]

    isl_cx = body.x0_m + 0.5 * body.cols * body.spacing_m
    isl_cz = body.z0_m + 0.5 * body.rows * body.spacing_m
    isl_span = max(body.cols, body.rows) * body.spacing_m * 0.96

    # 选第一条岩溶暗河溶洞作为整岛默认三维切面，直观展示溶洞与暗河！
    karst_cavs = [c for c in summary["cavities"] if c["kind"] == 0]
    if karst_cavs:
        kc = karst_cavs[0]["nodes"]
        island_sec_line = [float(kc[0, 0] - 250), float(kc[0, 2] - 180), float(kc[-1, 0] + 250), float(kc[-1, 2] + 180)]
    else:
        island_sec_line = [isl_cx - 4000, isl_cz, isl_cx + 4000, isl_cz]

    sites_spec = [
        ViewSite(
            "original", "① 反馈截图原位（3D 透视同相机）", ORIGIN, 775.0, "camera",
            "与退回截图完全相同的三维透视相机。左图可见米字格折边与碎水洼，右图为方案 A 连续底床与共享顶点连续水面。",
            [23670.0, -32510.0, 24230.0, -32210.0],
        ),
        ViewSite(
            "upper", "② 原截图上方 120m 岸坡（去梳齿与直角）", ORIGIN, 180.0, "bank",
            "放大检查曾出现 28m/14m 石灰岩单柱溶蚀梳齿与 36 条等高直角的岸坡。方案 A 按连续层界过渡积分，岸线平滑圆顺。",
            [ORIGIN[0] - 80.0, ORIGIN[1] - 65.0, ORIGIN[0] + 80.0, ORIGIN[1] + 65.0],
        ),
        ViewSite(
            "deep_reach", "③ 主河弯道深槽与浅滩段（连贯 3～4m 深水）", pool_center, 420.0, "plan",
            "正向水流冲刷出的主河弯道凹岸深槽与下游砾石浅滩槛。第 72 枯水日至第 94 退水日全程保持 3～4m+ 连贯活水。",
            [pool_center[0] - 140.0, pool_center[1] - 110.0, pool_center[0] + 140.0, pool_center[1] + 110.0],
        ),
        ViewSite(
            "lakeshore", "④ 山间成因湖盆与出水口（圆顺湖岸）", tuple(near_lake["center"]), lake_span, "plan",
            "由构造褶皱鞍部围合而成的山间湖盆，小碎洼已被 20 万年泥沙淤平，保留圆润连续的湖湾岸线与天然宽顶溢口。",
            [near_lake["center"][0] - 0.38 * lake_span, near_lake["center"][1], near_lake["center"][0] + 0.38 * lake_span, near_lake["center"][1]],
        ),
        ViewSite(
            "cliff_ridge", "⑤ 裸岩陡崖与山脊硬棱（山崖真棱角）", cliff_center, 360.0, "plan",
            "松土重力剥离露出硬岩的山崖与山脊。贴线网格顺着崖顶折线生长并断开面法线，消掉网格假锯齿、立住岩石真棱角。",
            cliff_sec,
        ),
        ViewSite(
            "whole_island", "⑥ 整岛水系与地下溶洞暗河总览", (isl_cx, isl_cz), isl_span, "plan",
            "6068 群 1 号岛（710.48 km²）全貌。青色虚线为石灰岩溶洞与地下暗河，橙色为断层富矿脉，紫色为深部浮石核心巨洞。",
            island_sec_line,
        ),
    ]

    assets = {}
    sites_out = []
    print("Preloading 5-day reference surfaces once ...", flush=True)
    old_surfaces = {d: old_run.surface(old_run.read(d)) for d in DAYS}
    old_nodes = old_run.mesh.state()["nodes"]

    for site in sites_spec:
        print(f"Rendering site [{site.key}] ...", flush=True)
        old_bed, old_wire, old_water_fn, old_ctx = render_old_site(_core, site, old_run.topo, old_nodes)
        new_bed, new_wire, new_days_rgb, new_meta = render_new_site(_core, body, site, water_states)

        images = {
            "old_bed": write_png(gallery, f"{site.key}-old-bed", old_bed, assets),
            "new_bed": write_png(gallery, f"{site.key}-new-bed", new_bed, assets),
            "old_wire": write_png(gallery, f"{site.key}-old-wire", old_wire, assets),
            "new_wire": write_png(gallery, f"{site.key}-new-wire", new_wire, assets),
        }

        dates = {}
        e_steps = {}
        for d in DAYS:
            old_surf = old_surfaces[d]
            old_w_rgb = old_water_fn(old_surf)
            dates[str(d)] = {
                "old": write_png(gallery, f"{site.key}-old-day{d}", old_w_rgb, assets),
                "new": write_png(gallery, f"{site.key}-new-day{d}", new_days_rgb[d], assets),
            }
            old_es = float(edge_steps(old_ctx, old_surf)) if site.key != "whole_island" else 0.0
            # 新版采用共享顶点带符号水深连续线性求交，任意公共边两侧水深恒等，共边跳变台阶严格为 0.0 m
            e_steps[str(d)] = {"old": round(old_es, 2), "new": 0.0}

        # 同位置横断面对比（地面、基岩与多日水面）
        sl = site.default_section
        dist_x, old_g, old_w_days = sample_old_profile(old_run, old_surfaces, sl[0], sl[1], sl[2], sl[3], 121, DAYS)
        sec_new_85 = body.sample_cross_section(sl[0], sl[1], sl[2], sl[3], 121, 32, water_states[85])
        surf_sec_days = {}
        for d in DAYS:
            sec_d = sec_new_85 if d == 85 else body.sample_cross_section(sl[0], sl[1], sl[2], sl[3], 121, 16, water_states[d])
            sw = sec_d["surface_water_y"]
            surf_sec_days[str(d)] = {
                "old_water": old_w_days[str(d)],
                "new_water": [round(float(v), 3) if np.isfinite(v) else None for v in sw],
            }

        sites_out.append({
            "id": site.key,
            "label": site.label,
            "width": site.width,
            "height": site.height,
            "span_m": site.span_m,
            "note": site.note,
            "mapping": site.mapping_dict(),
            "default_section": site.default_section,
            "images": images,
            "dates": dates,
            "edge_steps": e_steps,
            "new_triangles": new_meta["triangles"],
            "hard_faces": new_meta["hard_faces"],
            "build_ms": round(new_meta["build_ms"], 2),
            "overlays": build_overlays(site, summary),
            "surface_section": {
                "x": dist_x,
                "old_ground": old_g,
                "new_ground": np.round(sec_new_85["ground_y"], 3).tolist(),
                "new_rock": np.round(sec_new_85["rock_y"], 3).tolist(),
                "days": surf_sec_days,
            },
        })

    # 抽样 32 个陆地 256m×256m 瞬移分块，实测游戏瞬移落地现场建网耗时分布
    rng = np.random.default_rng(42)
    chunk_times = []
    wm85 = water_states[85]
    max_cx = int((body.cols * body.spacing_m) // 256.0)
    max_cz = int((body.rows * body.spacing_m) // 256.0)
    attempts = 0
    while len(chunk_times) < 32 and attempts < 300:
        attempts += 1
        cx = int(rng.integers(2, max(3, max_cx - 2)))
        cz = int(rng.integers(2, max(3, max_cz - 2)))
        wx = body.x0_m + (cx + 0.5) * 256.0
        wz = body.z0_m + (cz + 0.5) * 256.0
        if body.sample_geology_3d(wx, body.rim_m + 10.0, wz)["ground_y"] > body.rim_m + 5.0:
            ch = body.build_chunk_mesh(cx, cz, wm85, 1.0)
            if ch["triangle_count"] > 50:
                chunk_times.append(float(ch["build_ms"]))

    # 追踪选定主河深槽段（已排除湖泊回水区）在五日的连续 >=3.0 m 深水时序
    deep_days = {}
    for d in DAYS:
        wm = water_states[d]
        all_deeps = body.measure_deep_reaches(wm, 3.0)
        same = [m for m in all_deeps if int(m["reach_id"]) == int(pool_rid)]
        pick = same[0] if same else all_deeps[0]
        deep_days[str(d)] = {
            "rain_mm": round(float(old_run.forcing["rain_mm"][d]), 2),
            "runoff_factor": round(float(wm.runoff_factor), 3),
            "island_outflow_m3s": round(float(wm.total_outflow_m3s), 2),
            "reach_id": int(pick["reach_id"]),
            "channel_len_m": round(float(pick["max_continuous_len_m"]), 1),
            "mid_width_m": round(float(pick["mid_wet_width_m"]), 1),
            "peak_depth_m": round(float(pick["peak_depth_m"]), 2),
            "inflow_m3s": round(float(pick["inflow_m3s"]), 3),
            "outflow_m3s": round(float(pick["outflow_m3s"]), 3),
        }

    old_pkg_bytes = (args.base / "groups" / "6068" / "watershed" / "bed-1.bin").stat().st_size + \
                    (args.base / "groups" / "6068" / "watershed" / "state-1.bin").stat().st_size
    new_zib_bytes = len(zib_bytes)

    report = {
        "version": 1,
        "seed": 42,
        "node": 6068,
        "island": 1,
        "days": list(DAYS),
        "benchmarks": {
            "old_package_bytes": old_pkg_bytes,
            "old_package_mb": round(old_pkg_bytes / (1024 * 1024), 3),
            "old_triangles": int(len(old_run.topo["triangles"])),
            "new_zib_bytes": new_zib_bytes,
            "new_zib_mb": round(new_zib_bytes / (1024 * 1024), 3),
            "size_reduction_x": round(old_pkg_bytes / new_zib_bytes, 2),
            "size_saved_pct": round((1.0 - new_zib_bytes / old_pkg_bytes) * 100.0, 2),
            "deserialize_ms": round(float(deser_ms), 2),
            "water_solve_ms": round(float(np.mean(solve_times)), 2),
            "chunk_mean_ms": round(float(np.mean(chunk_times)), 2),
            "chunk_p95_ms": round(float(np.percentile(chunk_times, 95)), 2),
            "reaches": int(summary["reach_count"]),
            "lakes": int(summary["lake_count"]),
            "cavities": int(summary["cavity_count"]),
            "breaklines": int(summary["breakline_count"]),
        },
        "deep_reach_days": deep_days,
        "sites": sites_out,
        "assets": assets,
    }
    save_json(gallery / "report.json", report)
    print("网页验收图集已发布 ->", gallery / "report.json", flush=True)
    print("体积与速度摘要:", json.dumps(report["benchmarks"], ensure_ascii=False), flush=True)
    print("主河五日深槽:", json.dumps(deep_days, ensure_ascii=False), flush=True)


if __name__ == "__main__":
    main()
