"""用已验收的整岛岩土与开局水文快照，重画可离线打开的四岛验收图。"""
import argparse
import base64
import hashlib
import io
import json
from pathlib import Path
import sys

import numpy as np
from PIL import Image, ImageFilter

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from local_watershed_kernel import core
from skyisle_gen.cli import _ctx_from_run
from skyisle_gen.config import CONFIG_DIR
from skyisle_gen.island import _node_inputs, resolve_island_settings, with_island_profile
from skyisle_gen.island.engine import flat_config, inputs, planet_obj

# 历史验收地点与原先 1300 × 780 米的取景，只有观测位置因岛而异。
CASES = {
    6068: ("uniform-group", (24465., -32220.)),
    6320: ("final-profile", (-9035., -6275.)),
    6312: ("seed2026-uniform-group", (12150., 16650.)),
    3773: ("uniform-group", (-10800., -6600.)),
}
WIDTH, HEIGHT = 920, 650
LOCAL_W, LOCAL_H = 1040, 624


def file_hash(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").digest()


def picture(image, fmt="PNG"):
    buf = io.BytesIO()
    image.save(buf, fmt, **({"quality": 91, "method": 5} if fmt == "WEBP" else {"optimize": True}))
    return "data:image/" + fmt.lower() + ";base64," + base64.b64encode(buf.getvalue()).decode("ascii")


def extent(xz):
    low, high = xz.min(axis=0), xz.max(axis=0)
    step = max((high - low) / [WIDTH - 110, HEIGHT - 78])
    return (low + high) / 2 - step * np.array([WIDTH, HEIGHT]) / 2, step


def raster_terrain(xy, triangles, heights, classes):
    """像素中心在原三角面上按重心插值。分水岭颜色取重心权重最大的顶点。"""
    grid = np.full((HEIGHT, WIDTH), np.nan)
    zones = np.zeros(grid.shape, dtype=np.uint8)
    for start in range(0, len(triangles), 90000):
        ids = triangles[start:start + 90000]
        a, b, c = xy[ids].transpose(1, 0, 2)
        start_xy = np.ceil(np.minimum(np.minimum(a, b), c) - .5).astype(int)
        end_xy = np.floor(np.maximum(np.maximum(a, b), c) - .5).astype(int)
        span = end_xy - start_xy
        ba, ca = b - a, c - a
        det = ba[:, 0] * ca[:, 1] - ba[:, 1] * ca[:, 0]
        for iy in range(span[:, 1].max() + 1):
            for ix in range(span[:, 0].max() + 1):
                j = np.flatnonzero((span[:, 1] >= iy) & (span[:, 0] >= ix))
                px, py = (start_xy[j] + [ix, iy]).T
                dx, dy = px + .5 - a[j, 0], py + .5 - a[j, 1]
                u = (dx * ca[j, 1] - dy * ca[j, 0]) / det[j]
                v = (ba[j, 0] * dy - ba[j, 1] * dx) / det[j]
                weights = np.array([1 - u - v, u, v]).T
                inside = weights.min(axis=1) >= -1e-10
                tri = ids[j[inside]]
                weights = weights[inside]
                at = py[inside], px[inside]
                grid[at] = (weights * heights[tri]).sum(axis=1)
                zones[at] = classes[tri[np.arange(len(tri)), weights.argmax(axis=1)]]
    return grid, zones


def relief(grid, pixel, land=None):
    valid = np.isfinite(grid)
    lo, hi = grid[valid].min(), grid[valid].max()
    h = np.nan_to_num(grid, nan=lo)
    # 岸边不拿空域的假定高度作坡度。
    dx = np.where(valid & np.roll(valid, 1, axis=1), (h - np.roll(h, 1, axis=1)) / pixel, 0)
    dz = np.where(valid & np.roll(valid, 1, axis=0), (h - np.roll(h, 1, axis=0)) / pixel, 0)
    slope_light = (.50 * dx + .50 * dz + .707) / np.sqrt(1 + dx*dx + dz*dz)
    t = (h - lo) / max(hi - lo, 1.)
    tones = np.array([[175, 193, 167], [210, 216, 183], [226, 214, 175], [199, 179, 151], [241, 232, 214]])
    rgb = np.stack([np.interp(t, [0, .28, .55, .77, 1], col) for col in tones.T], axis=-1)
    rgb = np.clip(rgb * (.76 + .32 * slope_light[:, :, None]), 0, 255).astype("u1")
    rgb[~valid] = [237, 243, 239]
    if land is not None:
        rgb[land & ~valid] = [157, 174, 154]
    return rgb


def drainage(nodes, route, reference):
    rec = route["receiver"]
    ids = np.arange(len(rec), dtype=rec.dtype)
    coast = nodes[:, 12].astype(bool)
    if not np.array_equal(rec < 0, coast):
        raise ValueError("开边界与汇流终点不一致")
    interior = ~coast
    if np.any(route["filled"][interior] <= route["filled"][rec[interior]]):
        raise ValueError("下游路径有环或溢流面逆坡")
    parent = np.where(coast, ids, rec)
    dist = np.where(coast, 0., route["length"])
    # 只量分配好的原生下游边。加倍跳转，同时求出口与沿程距离。
    for _ in range(len(rec).bit_length()):
        more = parent[parent]
        if np.array_equal(more, parent):
            break
        dist += dist[parent]
        parent = more
    if not coast[parent].all():
        raise ValueError("存在无法追到岛缘的地形顶点")
    area = np.bincount(parent, weights=nodes[:, 6], minlength=len(rec))
    np.testing.assert_allclose(area.sum(), nodes[:, 6].sum(), rtol=1e-10)
    sample = int(np.argmin(((nodes[:, :2] - reference) ** 2).sum(axis=1)))
    live = np.flatnonzero(area > 0)
    ranked = live[np.argsort(-area[live], kind="stable")]
    outlets = [int(parent[sample]), *[int(k) for k in ranked if k != parent[sample]][:2]]
    classes = np.zeros(len(rec), dtype=np.uint8)
    basins = []
    bed = nodes[:, 2] + nodes[:, 3]
    for slot, outlet in enumerate(outlets):
        members = np.flatnonzero(parent == outlet)
        classes[members] = slot + 1
        start = sample if slot == 0 else members[dist[members].argmax()]
        lookup = np.searchsorted(members, np.maximum(rec[members], 0))
        lookup[members == outlet] = np.searchsorted(members, outlet)
        if not np.array_equal(members[lookup], np.where(members == outlet, outlet, rec[members])):
            raise ValueError("路径离开了所标的流域")
        seen = np.zeros(len(members), dtype=bool)
        branches = []
        for _ in range(4):
            path = []
            k = int(np.searchsorted(members, start))
            while not seen[k]:
                path.append(members[k])
                seen[k] = True
                if members[k] == outlet:
                    break
                k = lookup[k]
            if path[-1] != members[k]:
                path.append(members[k])
            branches.append(np.asarray(path))
            # 下一条支线选到已画线网路程最远者，直到最多三条。
            jump = np.where(seen, np.arange(len(members)), lookup)
            while not np.array_equal(jump[jump], jump):
                jump = jump[jump]
            remaining = dist[members] - dist[members[jump]]
            at = int(remaining.argmax())
            if remaining[at] < 200:
                break
            start = members[at]
        trunk = branches[0]
        bounds = np.array([nodes[members, :2].min(0), nodes[members, :2].max(0)])
        basins.append(dict(area=float(area[outlet]), rank=int(np.flatnonzero(ranked == outlet)[0] + 1), bounds=bounds.tolist(),
                           path=branches, length=float(dist[trunk[0]]), start_m=float(bed[trunk[0]]),
                           end_m=float(bed[outlet]), profile=bed[trunk], along=dist[trunk[0]] - dist[trunk]))
    return classes, basins, int(len(live))


def plan_routes(basins, xy):
    for basin in basins:
        paths = basin.pop("path")
        def points(indices):
            # 去掉同一直线上的中间顶点；折点保留原有顺序、只在绘图时取小数。
            p = xy[indices]
            if len(p) > 2:
                a, b = np.diff(p, axis=0)[:-1], np.diff(p, axis=0)[1:]
                turn = (np.abs(a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0]) > 1e-8) | ((a*b).sum(axis=1) <= 0)
                p = p[np.r_[True, turn, True]]
            return p.round(2).tolist()
        basin["paths"] = [points(path) for path in paths]
        basin["area"] = round(basin["area"] / 1e6, 3)
        length = basin["length"]
        along, height = basin.pop("along"), basin.pop("profile")
        marks = np.linspace(0, length, min(120, len(height)))
        basin["profile"] = np.interp(marks, along, height).round(2).tolist()


def source_footprint(ctx, sample, state, origin, step):
    node, isl = sample["node"], sample["island"]
    cfg = flat_config(resolve_island_settings(ctx).island)
    terrain = core.build_terrain(inputs(ctx, node, _node_inputs(ctx, node)), planet_obj(ctx), cfg, 0., 2)
    ids = terrain["island_id"]
    land = ids == isl
    res = terrain["res_km"] * 1000
    x0, z0 = terrain["x0"] * 1000, -terrain["y0"] * 1000
    block = land[:-1, :-1] & land[1:, :-1] & land[:-1, 1:] & land[1:, 1:]
    row, col = np.nonzero(block)
    np.testing.assert_array_equal(np.unique(state["cell_metrics"][:, 3]), row * ids.shape[1] + col)
    np.testing.assert_allclose(state["nodes"][:, :2].min(0),
                               [x0 + (col.min()+.5)*res, z0 + (row.min()+.5)*res], atol=1e-5, rtol=0)
    y, x = np.ogrid[:HEIGHT, :WIDTH]
    r = np.floor((origin[1] + (y+.5)*step - z0) / res).astype(int)
    c = np.floor((origin[0] + (x+.5)*step - x0) / res).astype(int)
    mask = land[r.clip(0, ids.shape[0]-1), c.clip(0, ids.shape[1]-1)]
    mask &= (r>=0) & (r<ids.shape[0]) & (c>=0) & (c<ids.shape[1])
    group = np.full((*ids.shape, 3), [237, 243, 239], dtype="u1")
    group[ids >= 0] = [152, 170, 157]
    group[land] = [169, 69, 39]
    inset = Image.fromarray(group)
    inset.thumbnail((260, 155), Image.Resampling.LANCZOS)
    return mask, picture(inset), terrain["n"], len(row)


def opening_faces(folder, sample, center, ctx, model):
    signature = hashlib.sha256(str(center).encode())
    for name in ("formed.json", "formed.npz", "opening.npz"):
        signature.update(file_hash(folder / name))
    key = signature.hexdigest()[:16]
    cache = folder.parent / f"map-{sample['seed']}-{sample['node']}-{key}.npz"
    if cache.is_file():
        with np.load(cache) as saved:
            return saved["ground"], saved["wet"], key
    cfg = flat_config(resolve_island_settings(ctx).island)
    portals = model.map_passages(core.make_config(cfg), cfg["num"]["local.specific_yield"],
                                 cfg["num"]["local.ground_speed_m_s"])
    mesh = model.hydraulic_mesh(portals["portal_nodes"])
    with np.load(folder / "opening.npz") as frame:
        faces = mesh.flow_surface_geometry(frame["moment_stage"], frame["moment_volume"], frame["moment_flow"])
    vertices = faces[:, 2:].reshape(-1, 3, 4)
    half = np.array([680., 420.])
    mask = ((vertices[:, :, :2].min(1) <= center + half) & (vertices[:, :, :2].max(1) >= center - half)).all(1)
    local = np.ascontiguousarray(faces[mask])
    wet = core.watershed_wet_faces(local)[:, 2:].reshape(-1, 3, 4)
    return local, wet, key


def opening_picture(ground, wet, center):
    import matplotlib.tri as mtri

    p = ground[:, 2:].reshape(-1, 3, 4)
    xy, first, inverse = np.unique(p[:, :, :2].reshape(-1, 2), axis=0, return_index=True, return_inverse=True)
    tri = inverse.reshape(-1, 3).copy()
    edges = xy[tri[:, 1:]] - xy[tri[:, :1]]
    neg = edges[:, 0, 0]*edges[:, 1, 1] < edges[:, 0, 1]*edges[:, 1, 0]
    tri[neg] = tri[neg][:, [0, 2, 1]]
    grid = mtri.Triangulation(xy[:, 0], xy[:, 1], tri)
    z = p[:, :, 2].ravel()[first]
    origin = np.asarray(center) - [650., 390.]
    scale = 1300. / LOCAL_W
    xx, yy = np.meshgrid(origin[0] + (np.arange(LOCAL_W)+.5)*scale, origin[1] + (np.arange(LOCAL_H)+.5)*scale)
    h = mtri.LinearTriInterpolator(grid, z)(xx, yy).filled(np.nan)
    # 同一张局部图采用中性的坡地底图与十米等高线，颜色保留给真实湿面。
    base = relief(h, scale).astype(float)
    brightness = .45 * base[:, :, 0] + .55 * base[:, :, 1]
    rgb = np.clip(0.45*brightness[:, :, None] + [141, 139, 125], 0, 255).astype("u1")
    level = np.floor(h / 10.)
    contour = (level[:-1, :-1] != level[1:, :-1]) | (level[:-1, :-1] != level[:-1, 1:])
    rgb[:-1, :-1][contour] = rgb[:-1, :-1][contour] * .80
    rgb[~np.isfinite(h)] = [237,243,239]
    # 只给源求解器裁出的湿面着色。一个三角面可以跨越多个水深色阶。
    palette = np.array([[192,224,216], [117,189,194], [56,138,162], [21,86,116]], dtype="u1")
    for face in wet:
        a, b, c = (face[:, :2] - origin) / scale
        start = np.maximum(0, np.ceil(np.min([a,b,c], axis=0) - .5)).astype(int)
        end = np.minimum([LOCAL_W-1,LOCAL_H-1], np.floor(np.max([a,b,c], axis=0) - .5)).astype(int)
        ab, ac = b-a, c-a
        det = ab[0]*ac[1] - ab[1]*ac[0]
        if abs(det) < 1e-12 or np.any(end < start):
            continue
        yy, xx = np.ogrid[start[1]:end[1]+1, start[0]:end[0]+1]
        dx, dy = xx+.5-a[0], yy+.5-a[1]
        u, v = (dx*ac[1] - dy*ac[0])/det, (ab[0]*dy - ab[1]*dx)/det
        depths = face[:, 3] - face[:, 2]
        depth = depths[0] + u*(depths[1]-depths[0]) + v*(depths[2]-depths[0])
        inside = (u >= -1e-9) & (v >= -1e-9) & (u+v <= 1+1e-9) & (depth > 0)
        colors = np.digitize(depth[inside], [.1,1.,5.], right=True)
        rgb[start[1]:end[1]+1, start[0]:end[0]+1][inside] = palette[colors]
    return picture(Image.fromarray(rgb), "WEBP")


def build_sample(sample, runs, snapshots):
    seed, node, island = sample["seed"], sample["node"], sample["island"]
    tag, center = CASES[node]
    folder = snapshots / f"formed-{node}-{island}-r2-detail8-growth100000-window200000-{tag}"
    state = json.loads((folder/"formed.json").read_bytes())
    with np.load(folder/"formed.npz") as archive:
        state.update(archive)
    if state["island"] != island or len(state["triangles"]) != sample["triangles"]:
        raise ValueError("成熟床面与验收样本不符")
    nodes = state["nodes"]
    origin, step = extent(nodes[:, :2])
    ctx = with_island_profile(_ctx_from_run(str(runs/f"seed{seed}")), CONFIG_DIR/"watershed_group.toml")
    mask, inset, islands, cells = source_footprint(ctx, sample, state, origin, step)
    model = core.local_mesh_restore(state)
    triangles = state["triangles"][:, :3]
    del state
    ground, wet, key = opening_faces(folder, sample, center, ctx, model)
    visible = [p for p in sample["points"] if np.all(np.abs(np.array(p["point"])-center) < [650.,390.])]
    probes = np.array([[*p["point"], island] for p in visible])
    # 空背景使图外测点返回无数据，防止粗底图意外替代本次测量。
    measured = core.watershed_geometry_probe(np.full((2,2), np.nan), np.full((2,2), -1, dtype="i2"),
                                              0., 0., 100., ground, probes)
    np.testing.assert_allclose(measured, [[p["ground_m"], p["stage_m"]] for p in visible], atol=1e-6, rtol=0)
    local_image = opening_picture(ground, wet, center)
    del ground, wet
    ref = sample["points"][0]["point"]
    route = model.routing()
    del model
    classes, basins, outlet_count = drainage(nodes, route, ref)
    del route
    xy = (nodes[:, :2] - origin) / step
    plan_routes(basins, xy)
    heights = nodes[:, 2] + nodes[:, 3]
    grid, zones = raster_terrain(xy, triangles, heights, classes)
    if np.any(np.isfinite(grid) & ~mask):
        raise ValueError("成熟网格超出原岛形")
    terrain = picture(Image.fromarray(relief(grid, step, mask)), "WEBP")
    colors = [(210, 150, 65), (95, 144, 167), (154, 117, 164)]
    overlays = []
    for index, color in enumerate(colors):
        inside = Image.fromarray(np.uint8(zones == index+1)*255)
        edge = np.asarray(inside.filter(ImageFilter.MaxFilter(3))) > np.asarray(inside.filter(ImageFilter.MinFilter(3)))
        alpha = np.where(edge, 230, np.asarray(inside) * .34).astype("u1")
        layer = Image.new("RGBA", inside.size, color)
        layer.putalpha(Image.fromarray(alpha))
        overlays.append(picture(layer))
    region = dict(seed=seed, node=node, island=island, groupCount=islands, inset=inset, terrain=terrain, masks=overlays,
                  basins=basins, local=local_image, center=center, origin=origin.tolist(), step=step, reference=ref,
                  # 地形面积按水平投影面积汇总。
                  area=round(float(nodes[:, 6].sum())/1e6, 3), nativeCells=cells, nodes=len(nodes), outletCount=outlet_count,
                  low=round(float(heights.min())), high=round(float(heights.max())), source=key,
                  rain=sample["actual_rain_through_observation_mm"], points=sample["points"],
                  discharge=sample["boundary_discharge"], pool=sample.get("principal_connected_water_in_original_basin"))
    return region


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--runs", type=Path, required=True, help="原始行星目录，内含 seed42 与 seed2026")
    p.add_argument("--snapshots", type=Path, required=True, help="四份已演化的流域与相应开局快照所在目录")
    p.add_argument("--maps-only", action="store_true", help="只计算制图数据，用于检查与排版")
    p.add_argument("--assemble-only", action="store_true", help="直接装入最近一次导出的四份制图数据")
    args = p.parse_args()
    evidence = json.loads((HERE / "four-islands-opening.json").read_bytes())
    output = args.snapshots / "island-review"
    output.mkdir(parents=True, exist_ok=True)
    samples = []
    for row in evidence["samples"]:
        target = output / f"{row['seed']}-{row['node']}.json"
        if not args.assemble_only:
            result = build_sample(row, args.runs, args.snapshots)
            print(row["node"], result["nodes"], "nodes;", result["nativeCells"], "native quads;",
                  [round(b["length"]/1000, 2) for b in result["basins"]], "km", flush=True)
            target.write_text(json.dumps(result, ensure_ascii=False, separators=(",", ":"), allow_nan=False), encoding="utf8")
        samples.append(target.read_text(encoding="utf8"))
    if not args.maps_only:
        layout = (HERE / "island-review.template.html").read_text(encoding="utf8")
        (HERE / "island-review.html").write_text(layout.replace("<!-- ATLAS_DATA -->", "[" + ",".join(samples) + "]"), encoding="utf8")


if __name__ == "__main__":
    main()
