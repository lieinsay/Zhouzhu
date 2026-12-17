"""用验收后的 ZIB1 制作独立 6068 游戏群包，并用 C++ 连续场寻找验收测点。"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import shutil
import struct
import sys
import zlib

from register_body3d_web import refresh_game_review

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build/island-body-6068"
PHASE1 = ROOT / "build/island-body-6068-phase1"
PHASE2 = ROOT / "build/island-body-6068-phase2"
PHASE4 = ROOT / "build/island-body-6068-phase4"
PHASE6 = ROOT / "build/island-body-6068-phase6"
PHASE5 = ROOT / "build/island-body-6068-phase5"
SOURCE = ROOT / "build/reach-review-6068/both-6m/groups/6068"
OUTPUT = WORK / "game/groups/6068"
OPENING = 85.3125
# 审查使用的确切档案。源目录可能有同群同岛的其他试算，身份字段相同也要校验档案。
BODY_SHA256 = "be374faaa589d95830d70a5a3cb29c4bcd59a6550ac7c4adf411db97a70dcb9b"


def load_source(group=SOURCE, work=WORK, expected_sha256=BODY_SHA256, review=()):
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(work / "native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    if Path(_core.__file__).resolve().parent != (work / "native").resolve():
        raise RuntimeError("没有加载已验收样板的原生扩展")
    stamp = json.loads(source_file(group, "stamp.json").read_bytes())
    sig = stamp["run"]["island_sha1"]
    world = json.loads(source_file(group, "world.json").read_bytes())
    if (world["source"]["seed"], world["source"]["node"], stamp["node"]) != (42, 6068, 6068):
        raise ValueError("基础群包的种子或群号与样板不符")
    zib = work / "island-1.zib"
    metadata = work / "sources.json"
    if metadata.is_file():
        record = json.loads(metadata.read_bytes())["runs"]["seed42-body3d"]
        if (record["island_sha1"] != sig or (work / record["groups"]).resolve() != group.parent.resolve() or
                (work / record["zib_islands"]["6068:1"]).resolve() != zib.resolve()):
            raise ValueError("ZIB1 构建记录与基础群包不同源")
    weather = published_weather(Archive(source_file(group, "watershed/weather.bin"), b"ZWW1", 6068, sig))
    raw = zib.read_bytes()
    if hashlib.sha256(raw).hexdigest() != expected_sha256:
        raise ValueError("ZIB1 档案指纹与验收产物不符")
    body, parse_ms = _core.IslandBody3D.deserialize_zib1(raw)
    if (body.seed, body.node_id, body.island_id) != (42, 6068, 1):
        raise ValueError("样板不是 6068 群 1 号岛")
    states = {}
    times = {}
    for day in (72, 85, 86, 87, 94, 177):
        states[day], times[day] = body.solve_water_moment(weather, day, (OPENING % 1) * weather["day_seconds"])
    for row in review:
        day, seconds = row["day"], row["seconds"]
        if day not in states or states[day].seconds != seconds:
            at = day + seconds / weather["day_seconds"]
            states[at], times[at] = body.solve_water_moment(weather, day, seconds)
    return stamp, raw, body, states, dict(parse_ms=parse_ms, solve_ms=times)


def source_file(group, name):
    path = group / name
    if not path.is_file():
        raise FileNotFoundError(f"6068 同源底包缺少 {name}：{group}")
    return path


def patch_grid(packed, body):
    compressed = packed[:4] == b"ZZG1"
    raw = zlib.decompress(packed[12:]) if compressed else packed
    magic, version, rows, cols, step, x0, z0 = struct.unpack_from("<4sIIIddd", raw)
    n = rows * cols
    if (magic, version, len(raw)) != (b"ZZWG", 8, 40 + 36*n) or (
            compressed and struct.unpack_from("<Q", packed, 4)[0] != len(raw)):
        raise ValueError("样板地形不是有效的 ZZWG v8")
    edited = bytearray(raw)
    ids = memoryview(raw)[40+8*n:40+9*n]
    neighbor = None
    for k, owner in enumerate(ids):
        r, c = divmod(k, cols)
        x, z = x0 + step*c, z0 + step*r
        if owner == 1:
            s = body.sample_surface(x, z)
            struct.pack_into("<f", edited, 40+4*k, s["ground_y"])
            struct.pack_into("<f", edited, 40+4*(n+k), s["coast_dist_m"])
        elif owner == 0 and struct.unpack_from("<f", raw, 40+4*(n+k))[0] > 250:
            neighbor = [x, z]
    if neighbor is None or edited[40+8*n:] != raw[40+8*n:]:
        raise ValueError("岛号或非高程地形图层被意外改动")
    for k, owner in enumerate(ids):
        if owner != 1:
            for i in (40+4*k, 40+4*(n+k)):
                if raw[i:i+4] != edited[i:i+4]:
                    raise ValueError("其他岛的地形字节改变")
    result = b"ZZG1" + struct.pack("<Q", len(edited)) + zlib.compress(edited, 6) if compressed else edited
    return result, neighbor, [x0-step*.5, z0-step*.5]


def scan_around(x, z, radii, samples=32):
    for r in radii:
        for i in range(samples):
            az = math.tau * i / samples
            yield x+r*math.cos(az), z+r*math.sin(az)


def dry_bank(body, states, origin, point, radii, height=None, max_slope=10., across_dates=False):
    def wet(x, z, state=states[85]):
        return body.evaluate_water_at(x, z, state)

    x, z = point
    for a, b in scan_around(x, z, radii):
        s = body.sample_surface(a, b)
        w = wet(a, b)
        # The dry clearance is measured against the station water level, not the -25 m no-source sentinel.
        if s["land"] and s["slope_deg"] < max_slope and w["signed_depth_m"] <= -.4 and (
                height is None or s["ground_y"] >= height+.4):
            if across_dates and any(wet(a,b,state)["signed_depth_m"] > -.4 for state in states.values()):
                continue
            # 落脚须同时平缓且与实际两米碰撞三角面的高度相合。
            gx = origin[0] + 2*math.floor((a-origin[0])/2)
            gz = origin[1] + 2*math.floor((b-origin[1])/2)
            u,v = (a-gx)/2,(b-gz)/2
            verts = [(gx+2,gz,u),(gx,gz+2,v),(gx,gz,1-u-v)] if u+v<=1 else [
                (gx+2,gz,1-v),(gx,gz+2,1-u),(gx+2,gz+2,u+v-1)]
            surfaces = [(body.sample_surface(px,pz),f) for px,pz,f in verts]
            if all(q["land"] for q,f in surfaces) and abs(sum(q["ground_y"]*f for q,f in surfaces)-s["ground_y"])<.035:
                return [a-x, b-z]
    return None


def find_peninsula(body, state, lid, candidates):
    """用同一湖三侧有水、后方有陆的约束复核实际岸线。"""
    def depth(x, z):
        return body.evaluate_water_at(x, z, state)["signed_depth_m"]

    def lake_at(x, z):
        s = body.sample_surface(x, z)
        return (s["land"] and s["lake_id"] == lid and
                s["lake_basin_w"] >= s["chan_valley_w"] and depth(x, z) >= .08)

    for a, b in candidates:
        if not body.sample_surface(a, b)["land"] or depth(a, b) > -.15:
            continue
        for d in (8., 16., 24., 40., 64.):
            for i in range(8):
                dx, dz = d*math.cos(i*math.pi/4), d*math.sin(i*math.pi/4)
                if (lake_at(a+dx, b+dz) and lake_at(a-dz, b+dx) and lake_at(a+dz, b-dx)
                        and body.sample_surface(a-dx, b-dz)["land"] and depth(a-dx, b-dz) < -.1):
                    return [a, b]
    return None


def select_points(body, states, neighbor, origin):
    from audit_body3d import thalweg_samples

    summary = body.summary()
    rain = states[85]
    dry = states[72]

    def wet(x, z, state=rain):
        return body.evaluate_water_at(x, z, state)

    def lake_at(x, z, lake_id):
        s = body.sample_surface(x, z)
        return (s["land"] and s["lake_id"] == lake_id and
                s["lake_basin_w"] >= s["chan_valley_w"] and wet(x, z)["depth_m"] >= .08)

    def bank(*args, **kwargs):
        return dry_bank(body, states, origin, *args, **kwargs)

    def station(name, p, offset, span):
        x, z = p
        return dict(name=name, x=x, z=z, standing_offset_m=offset, span_m=span,
                    natural_bed=body.sample_surface(x, z)["ground_y"])

    def bank_view(point):
        # 人眼高 1.65 m，视线固定在开局测点水面。换日只改水情，不跟着涨落移机位。
        x, z = point["x"], point["z"]
        dx, dz = point["standing_offset_m"]
        height = body.sample_surface(x+dx, z+dz)["ground_y"]
        point["bank_camera"] = dict(eye=[x+dx, height+1.65, z+dz], target=[x, wet(x,z)["stage_m"], z])

    reaches = {r["id"]: r for r in summary["reaches"]}
    pools = []
    for reach in reaches.values():
        if not reach["is_main_stem"]:
            continue
        for (x, z), section in zip(thalweg_samples(reach), reach["sections"]):
            # 独立深潭避开进出湖和接汇的过渡段，以实地测得的深度排序。
            if min(section[0], reach["length_m"]-section[0]) < 180.:
                continue
            p = float(x), float(z)
            water = wet(*p)
            sf = body.sample_surface(*p)
            low = wet(*p, dry)
            if (sf["zone"] == 1 and sf["reach_id"] == reach["id"] and sf["chan_valley_w"] > sf["lake_basin_w"] and
                    water["lake_id"] < 0 and low["lake_id"] < 0 and water["depth_m"] > 3. and low["depth_m"] > 2.8):
                pools.append((water["depth_m"], reach["id"], p, water["stage_m"]))
    for _, reach_id, pool, stage in sorted(pools, reverse=True):
        offset = bank(pool, range(4, 33), stage, across_dates=True)
        if offset is not None:
            break
    else:
        raise ValueError("找不到同时满足跨日深度和 4～32 m 干岸条件的主河深潭")
    deep_point = station("主河3m+独立深潭", pool, offset, 200.)
    deep_point["measure_pool"] = True
    bank_view(deep_point)

    # 仅把原退水水墙的复查位置绑在入湖末段，不修改任何地形或水位。
    inlet = reaches[2]
    if inlet["into_lake"] != 25:
        raise ValueError("样板河段 2 未流入湖 25，原河口复查位置已失效")
    mouth = tuple(map(float, inlet["stations"][-3,:2]))
    high = max(s.lake_stage_m[25] for s in states.values())
    shore_offset = bank(mouth, range(4, 321, 2), high, across_dates=True)
    if shore_offset is None:
        raise ValueError("入湖口周围没有跨日可站立的干岸")
    mouth_point = station("河段 2 入湖 25", mouth, shore_offset, 420.)
    bank_view(mouth_point)

    # 沿实测岸环寻找伸进湿面的干地，三面有水、后方有陆，拒绝凸岸和湖心孤点。
    for lake in sorted(summary["lakes"], key=lambda l: rain.lake_area_m2[l["id"]], reverse=True):
        lid = lake["id"]
        x, z = lake["center"]
        lake_candidates = [(x, z), *scan_around(x, z, (10, 25, 50, 100), 16)]
        centers = [p for p in lake_candidates if lake_at(*p, lid)]
        if not centers:
            continue
        lp = max(centers, key=lambda p: wet(*p)["depth_m"])
        if wet(*lp)["depth_m"] <= .5:
            continue
        shore = lake["shoreline"][::max(1, len(lake["shoreline"])//160)]
        shore_points = ((a, b) for xz in shore for a, b in [
            tuple(map(float, xz)), *scan_around(*map(float, xz), (3, 8, 16, 24, 40), 8)])
        peninsula = find_peninsula(body, rain, lid, shore_points)
        if peninsula:
            # 测点在同一湖的湿岸内侧。湖湾过浅时沿湖心到岸实测，
            # 不强行把 0.5 m 深度点和半岛挤在同一个岸段。
            offset_l=None
            nearby = [p for p in scan_around(*peninsula,(8,12,16,24,32,40),16)
                      if lake_at(*p,lid) and wet(*p)["depth_m"]>.5]
            for i in range(32):
                angle=math.tau*i/32
                dx,dz=math.cos(angle),math.sin(angle)
                for distance in range(4,513,4):
                    point=(lp[0]+distance*dx,lp[1]+distance*dz)
                    if not lake_at(*point,lid):
                        for back in (4,8,12,16,24,32):
                            p=(point[0]-back*dx,point[1]-back*dz)
                            if lake_at(*p,lid) and wet(*p)["depth_m"]>.5:
                                nearby.append(p)
                        break
            for point in nearby:
                offset_l=bank(point,(4,6,8,12,16,24,32,48),rain.lake_stage_m[lid],12.)
                if offset_l:
                    lp=point
                    break
            if offset_l:
                break
    else:
        raise ValueError("未找到有实水、干半岛与可站干岸的非凸湖盆")
    lake_point = station("非凸湖岸与半岛", lp, offset_l, 480.)

    cliffs = []
    for line in summary["breaklines"]:
        for x, _, z in line[::max(1, len(line)//10)]:
            s = body.sample_surface(float(x), float(z))
            if s["land"] and s["slope_deg"] >= 26.5 and s["soil_m"] < .20:
                cliffs.append((s["slope_deg"],float(x),float(z)))
    for _, x, z in sorted(cliffs, reverse=True):
        ground = body.sample_surface(x,z)
        geo = body.sample_geology_3d(x,ground["rock_y"]-.15,z)
        offset_c = bank((x,z),(12,20,32,48,64,96,128),max_slope=12.)
        if offset_c and geo["tensile_mpa"] >= 6.:
            cliff_point = station("裸岩陡崖硬棱",(x,z),offset_c,180.)
            break
    else:
        raise ValueError("找不到带安全落脚位置的裸岩陡崖")

    points = [deep_point, lake_point, cliff_point, mouth_point]
    return points, interaction_probes(body, states, neighbor, origin, points, peninsula)


def interaction_probes(body, states, neighbor, origin, points, peninsula):
    rain, dry = states[85], states[72]
    summary = body.summary()
    pool = (points[0]["x"], points[0]["z"])
    reach_id = body.sample_surface(*pool)["reach_id"]
    if reach_id < 0:
        raise ValueError("登记深潭没有命中源河段")
    cliff_point = points[2]
    ground = body.sample_surface(cliff_point["x"], cliff_point["z"])

    def wet(x, z, state=rain):
        return body.evaluate_water_at(x, z, state)

    ephemeral = None
    narrow = None
    for r in (r for r in summary["reaches"] if r["is_ephemeral"]):
        for x,z,_,width,*_ in r["stations"]:
            p=(float(x),float(z))
            s=body.sample_surface(*p)
            d=wet(*p)["depth_m"]
            if s["reach_id"]==r["id"] and s["lake_id"]<0 and wet(*p,dry)["depth_m"]==0 and d>=.08:
                if ephemeral is None or d>ephemeral[0]:
                    ephemeral=(d,*p)
                if d>.2 and width<2. and (narrow is None or (width,-d)<narrow[:2]):
                    narrow=(float(width),-d,*p)
    if ephemeral is None:
        raise ValueError("源岛没有符合枯水干涸、暴雨起流的山溪点")
    if narrow is None:
        raise ValueError("源岛没有亚 2 m 宽且暴雨水深超过 0.2 m 的山溪断面")

    edit = untouched = None
    # 挑真实的 1 m 编辑格中心，既能挖入水位，也有紧邻着的常流水线。
    feet = [(origin[0]+math.floor(pool[0]-origin[0])+i+.5, origin[1]+math.floor(pool[1]-origin[1])+j+.5)
            for j in range(-32,33) for i in range(-32,33)]
    for a,b in sorted(feet,key=lambda p: math.dist(p,pool)):
        s=body.sample_surface(a,b)
        w=wet(a,b)
        neighbors = [(a+i,b+j) for i,j in ((1,0),(-1,0),(0,1),(0,-1)) if wet(a+i,b+j)["depth_m"]>=.08]
        if s["land"] and -.9 <= w["signed_depth_m"] <= -.12 and neighbors:
            edit=[a,b]
            untouched=list(neighbors[0])
            break
    if edit is None:
        raise ValueError("找不到紧邻深潭、可用地形编辑连水的低岸格")

    dam_reach=summary["reaches"][reach_id]
    st=dam_reach["stations"]
    nearest=min(range(len(st)),key=lambda i: math.dist(pool,st[i,:2]))
    dam=min(nearest+2,len(st)-1)
    up=max(0,dam-1)
    dam_probe=[float(st[up,0]),float(st[up,1])]
    dam_crest=wet(*dam_probe)["stage_m"]+1.5

    cavity = None
    for c in (c for c in summary["cavities"] if c["kind"]==0):
        for x,y,z,*_ in c["nodes"]:
            if body.sample_geology_3d(float(x),float(y),float(z))["cavity_id"]>=0:
                cavity=[float(x),float(y),float(z)]
                break
        if cavity:
            break
    if not cavity:
        raise ValueError("找不到已登记的岩溶空腔")
    strata={}
    for a,b in [(cliff_point["x"],cliff_point["z"]), *scan_around(*pool,(100,500,1200,2000,4000,8000),12),
                *((body.x0_m+c*body.spacing_m,body.z0_m+r*body.spacing_m)
                  for r in range(0,body.rows,4) for c in range(0,body.cols,4))]:
        q=body.sample_surface(a,b)
        if not q["land"]:
            continue
        boundaries=[q[k] for k in ("ground_y","rock_y","sed_base_y","gabbro_base_y","skel_top_y","bottom_y")]
        for i,(top,bottom) in enumerate(zip(boundaries,boundaries[1:])):
            if i not in strata and top-bottom>.1:
                y=(top+bottom)*.5
                g=body.sample_geology_3d(a,y,b)
                if g["inside_island"] and g["cavity_id"]<0:
                    strata[i]=dict(x=a,y=y,z=b,mat=g["mat"])
        if len(strata)==5:
            break
    material_probes = {v["mat"]:dict(v,macro=True) for v in strata.values()}
    # 海相沉积单元内允许存在可独立点查的泥灰岩互层，保留原材质并区分于宏观层。
    if len(material_probes)<5:
        for a,b in scan_around(*pool,(100,300,750,1500,3000),12):
            q=body.sample_surface(a,b)
            if not q["land"] or q["rock_y"]-q["sed_base_y"]<1:
                continue
            for i in range(1,48):
                y=q["rock_y"]+(q["sed_base_y"]-q["rock_y"])*i/48
                g=body.sample_geology_3d(a,y,b)
                if g["inside_island"] and g["cavity_id"]<0:
                    material_probes.setdefault(g["mat"],dict(x=a,y=y,z=b,mat=g["mat"],macro=False))
            if len(material_probes)>=5:
                break
    terrace=[24100.,-30900.]
    puddle=None
    for a,b in scan_around(*terrace,(8,16,32,64,96,128,192,256,384,512),24):
        q=body.sample_surface(a,b)
        if (q["land"] and q["surface_mat"]==2 and q["slope_deg"]<1.4 and q["soil_m"]>=.25 and
                q["ridge_convex_m"]<=-.05 and wet(a,b)["depth_m"]<.08):
            puddle=[a,b]
            break
    if puddle is None:
        raise ValueError("台地附近没有满足新微凹、坡度和残积土条件的可测雨洼")
    probes=dict(peninsula=peninsula, terrace=terrace, puddle=puddle, ephemeral=list(ephemeral[1:]), edit=edit, untouched=untouched,
                narrow=list(narrow[2:]),
                dam=dict(reach_id=dam_reach["id"],station_id=dam,crest_elev_m=dam_crest,probe=dam_probe),
                cliff_geology_y=ground["rock_y"]-.15, cavity=cavity, strata=list(material_probes.values()),
                nonzero_macro_strata=len(strata), neighbor=neighbor)
    return probes


def regression_points(body, rain, origin):
    """Probe unrounded source geometry, independent of game mesh and scatter."""
    summary = body.summary()

    def reading(x, z):
        w = body.evaluate_water_at(x, z, rain)
        return [x, z, w["stage_m"], w["depth_m"]]

    def unique_wet(points):
        return [p for p in {tuple(p[:2]): p for p in points}.values() if p[3] >= .12]

    lakes, mouths = [], []
    for lk in summary["lakes"]:
        x, z = lk["center"]
        candidates = [reading(x, z), *(reading(a,b) for a,b in scan_around(x,z,(8,24,60),8))]
        shore = lk["shoreline"]
        scatter_shores = []
        for k in range(0, len(shore), max(1, math.ceil(len(shore)/16))):
            a, b = map(float, shore[k])
            dx, dz = shore[(k+1)%len(shore)] - shore[k-1]
            norm = math.hypot(dx,dz)
            if norm <= 0:
                continue
            scatter_shores.append([a,b])
            candidates.extend(reading(a-dz/norm*d,b+dx/norm*d) for d in (-48,-16,-4,0,4,16,48))
        west,north,east,south = lk["bounds"]
        outer = []
        for d in (3., 8., 16., 32., 64.):
            perimeter = [(x,north+j*8) for x in (west-d,east+d) for j in range(math.ceil((south-north)/8)+1)]
            perimeter += [(west+i*8,z) for z in (north-d,south+d) for i in range(math.ceil((east-west)/8)+1)]
            for x,z in perimeter:
                w = body.evaluate_water_at(x,z,rain)
                if w["depth_m"]>=.12 and w["lake_id"]==lk["id"]:
                    outer.append([x,z,w["stage_m"],w["depth_m"]])
        lakes.append(dict(id=lk["id"], water=unique_wet(candidates), outer=outer, shore=scatter_shores))

    for reach in summary["reaches"]:
        st = reach["stations"]
        for end in ("into_lake", "from_lake"):
            if reach[end] < 0:
                continue
            edge = st[::-1] if end == "into_lake" else st
            candidates = []
            for a,b in zip(edge[:9],edge[1:10]):
                dx,dz = b[:2]-a[:2]
                norm = math.hypot(dx,dz)
                if norm <= 0:
                    continue
                x,z = (a[:2]+b[:2])*0.5
                half = max(float(a[3]),float(b[3]))*.5
                candidates.extend(reading(float(x-dz/norm*d),float(z+dx/norm*d)) for d in (-half,-.5*half,0,.5*half,half))
            mouths.append(dict(reach=reach["id"], lake=reach[end], end=end, tested=len(candidates),
                               water=unique_wet(candidates)))
            if not mouths[-1]["water"]:
                mouths[-1]["dry"]=[p[:2] for p in candidates]

    windows = []
    for x,z in ((23460.,-33630.), (28970.,-37230.)):
        water, meadow = [], []
        # 四周 192 m 同时覆盖镜头附近的水与干岸，地面断言用实际 2 m 格点。
        for j in range(-192,193,8):
            for i in range(-192,193,8):
                px = origin[0] + 2*round((x+i-origin[0])/2)
                pz = origin[1] + 2*round((z+j-origin[1])/2)
                p = reading(px,pz)
                if p[3] >= .12:
                    water.append(p)
                else:
                    sf = body.sample_surface(px,pz)
                    if p[3]==0. and .12<sf["chan_valley_w"]<.88 and sf["alluvium_m"]>.10 and sf["soil_m"]>.4:
                        meadow.append([px,pz])
        windows.append(dict(center=[x,z],water=water,meadow=meadow))
    return dict(lakes=lakes,mouths=mouths,windows=windows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    stages = parser.add_mutually_exclusive_group()
    stages.add_argument("--phase6", action="store_true", help="湖口与河槽独立分页包和已登记的原机位")
    stages.add_argument("--phase5", action="store_true", help="使用精修阶段一分页包和已登记的原机位")
    stages.add_argument("--phase4", action="store_true", help="使用阶段四分页包和已登记的原机位")
    stages.add_argument("--phase2", action="store_true", help="使用阶段二独立样板和登记的原机位")
    stages.add_argument("--phase1", action="store_true", help="使用阶段一独立样板和登记的原机位")
    parser.add_argument("--group", type=Path, help="与网页登记一致的独立 6068 同源底包")
    parser.add_argument("--reuse-stations", action="store_true", help="同档水情改版保留测点、固定机位与交互探针，重采全岛湿点")
    stages.add_argument("--hydro2", action="store_true", help="岛缘河口样板和原登记机位")
    args = parser.parse_args()
    paged_rivers = args.phase6 or args.hydro2
    rework = args.phase1 or args.phase2 or args.phase4 or args.phase5 or paged_rivers
    work = PHASE6 if args.phase6 else PHASE5 if args.phase5 else PHASE4 if args.phase4 else PHASE2 if args.phase2 else PHASE1 if rework else WORK
    if args.hydro2:
        work = ROOT / "build/island-body-6068-hydro2"
    output = work / "game/groups/6068"
    original = PHASE6 / "original" if args.hydro2 else WORK
    group = (args.group or (original / "baseline/groups/6068" if rework else SOURCE)).resolve()
    digest = BODY_SHA256
    if rework:
        evidence = json.loads((ROOT / "tools/terrain-view/evidence/6068-phase1/acceptance.json").read_bytes())
        digest = evidence["candidate"]["sha256"]
        if args.phase4:
            record = json.loads((work / "body-generation.json").read_bytes())
            digest = record["sha256"]
            if record["v4_sha256"] != json.loads((ROOT / "build/island-body-6068-phase3/connections.json").read_bytes())["sha256"]:
                raise ValueError("阶段四岛体须还原阶段三连通验收包")
        if args.phase2 or args.phase5 or paged_rivers:
            record = json.loads((work / "body-generation.json").read_bytes())
            digest = record["sha256"]
            check = json.loads((work / "connections.json").read_bytes())
            if (check["sha256"] != digest or check["weather_sha256"] != evidence["weather_sha256"]
                    or check["failed"] or check["falling_stage"]):
                raise ValueError("候选岛体须通过同源天气及河湖连通复核")
        if hashlib.sha256(source_file(group, "watershed/weather.bin").read_bytes()).hexdigest() != evidence["weather_sha256"]:
            raise ValueError("独立样板群天气指纹不符")
    if group == output.resolve():
        raise ValueError("不能原地覆盖输入群包")
    stamp, raw, body, states, timing = load_source(group, work, digest, check["days"] if paged_rivers else ())
    if (args.phase4 or args.phase5 or paged_rivers) and (int.from_bytes(raw[4:8], "little") != 5 or
                        hashlib.sha256(body.serialize_zib1()).hexdigest() != record["v4_sha256"]):
        raise ValueError("分页岛体与对应的 v4 实体不同")
    world=json.loads(source_file(group,"world.json").read_bytes())
    assert world["source"]["node"]==6068
    rim=world["hydro"]["watershed_weather_rim_m"]
    terrain,neighbor,origin=patch_grid(source_file(group,"terrain.bin").read_bytes(),body)
    if rework:
        prior = json.loads((original / "game/groups/6068/terrain_review.json").read_bytes())
        registered = json.loads((work / "sources.json").read_bytes())["runs"]["seed42-body3d"]["review"]
        stations = registered["points"]
        if prior["source_sha256"] != BODY_SHA256 or registered["source_sha256"] != digest or len(stations) != 4:
            raise ValueError("独立样板验收点与岛体不匹配")
        for old, current in zip(prior["points"], stations):
            y = body.sample_surface(old["x"], old["z"])["ground_y"]
            if dict(old, natural_bed=y) != current:
                raise ValueError("独立样板必须沿用原世界坐标与岸边机位，并核对现床高")
        old_tip = prior["probes"]["peninsula"]
        probes = interaction_probes(body, states, neighbor, origin, stations, old_tip)
        if paged_rivers:
            lake = stations[1]
            lid = body.sample_surface(lake["x"], lake["z"])["lake_id"]
            tip = find_peninsula(body, states[85], lid,
                                 [old_tip, *scan_around(*old_tip, range(2, 129, 2), 48)])
            if tip is None:
                raise ValueError("原湖岸附近找不到三面环水、背后接陆的干半岛")
            probes["peninsula"] = tip
            former = body.evaluate_water_at(*old_tip, states[85])
            if former["depth_m"] > 0.:
                probes["former_tip"] = dict(xz=old_tip, depth_m=former["depth_m"])
    elif args.reuse_stations:
        prior = json.loads((output / "terrain_review.json").read_bytes())
        if (prior["source_sha256"] != hashlib.sha256(raw).hexdigest() or
                prior["island_sha1"] != stamp["run"]["island_sha1"] or
                (output / "watershed/weather.bin").read_bytes() != source_file(group,"watershed/weather.bin").read_bytes()):
            raise ValueError("复用测点要求新旧样板的岛体和天气相同")
        stations, probes = prior["points"], prior["probes"]
    else:
        stations,probes=select_points(body,states,neighbor,origin)
    if args.reuse_stations or rework:
        for point in stations:
            if "bank_camera" in point:
                x, y, z = point["bank_camera"]["eye"]
                readings = [body.evaluate_water_at(x, z, state) for state in states.values()]
                if any(r["depth_m"] > 0. and (not paged_rivers or r["stage_m"] >= y) for r in readings):
                    raise ValueError(f"{point['name']}原岸边机位已被淹没，不能沿用")
            if paged_rivers:
                # 测点与原相机不动。所有站都要检验角色脚下，包括无固定相机的半岛。
                dx, dz = point["standing_offset_m"]
                x, z = point["x"]+dx, point["z"]+dz
                if any(body.evaluate_water_at(x, z, state)["depth_m"] > 0. for state in states.values()):
                    move = dry_bank(body, states, origin, (x,z), range(1, 33), across_dates=True)
                    if not move:
                        raise ValueError(f"{point['name']}原岸附近没有跨日干岸")
                    point["standing_offset_m"] = [dx+move[0], dz+move[1]]
    world["hydro"]=dict(island_body_version=1,island_body_islands=[1],
                        watershed_calendar_day=OPENING,watershed_weather_rim_m=rim)
    survey=dict(zib_version=int.from_bytes(raw[4:8], "little"),node=6068,island=1,island_sha1=stamp["run"]["island_sha1"],replace_stations=True,
                points=stations,probes=probes,source_sha256=hashlib.sha256(raw).hexdigest(),native_timing=timing,
                regression=regression_points(body,states[85],origin))
    if not output.resolve().is_relative_to(work.resolve()):
        raise ValueError("输出越过独立样板目录")
    water=output/"watershed"
    water.mkdir(parents=True,exist_ok=True)
    if any(water.glob("bed-*.bin")) or any(water.glob("state-*.bin")):
        raise ValueError("目标目录混入旧版流域床面或检查点，请保留并移走旧包后重跑")
    for name in ("weather.tsv","sites.tsv","resources.tsv","stamp.json","rivers.bin","lakes.tsv",
                 "watershed/config.tsv","watershed/weather.bin"):
        shutil.copyfile(source_file(group,name),output/name)
    (water/"island-1.zib").write_bytes(raw)
    (output/"terrain.bin").write_bytes(terrain)
    for name,data in (("world.json",world),("terrain_review.json",survey)):
        (output/name).write_text(json.dumps(data,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    # 核心测试无需 Godot 或 JSON 依赖，从同一源坐标读探针并独立重求源水位。
    tests = [("pool",stations[0]["x"],stations[0]["z"]),
             ("lake",stations[1]["x"],stations[1]["z"])]
    tests.extend((name,*probes[name]) for name in ("edit","untouched","narrow"))
    tests.append(("dam_control",probes["dam"]["reach_id"],probes["dam"]["station_id"]))
    reg=survey["regression"]
    for kind,groups in (("lake",reg["lakes"]),("mouth",reg["mouths"]),("window",reg["windows"])):
        for i,group in enumerate(groups):
            tests.extend((f"{kind}_{i}",*p[:2]) for p in group["water"]+group.get("outer",[]))
    tests.extend(("shore",*p) for lk in reg["lakes"] for p in lk["shore"])
    for i,mouth in enumerate(reg["mouths"]):
        tests.extend((f"dry_mouth_{i}",*p) for p in mouth.get("dry",[]))
    tests.extend(("window_center",*w["center"]) for w in reg["windows"])
    tests.extend(("meadow",*p) for w in reg["windows"] for p in w["meadow"])
    (output/"body3d_probes.tsv").write_text("".join(f"{name}\t{x:.12g}\t{z:.12g}\n" for name,x,z in tests),"utf-8")
    if not rework:
        refresh_game_review(work, survey["source_sha256"])
    print(output)
    print(json.dumps(dict(points=stations,probes=probes,timing=timing),ensure_ascii=False))


if __name__=="__main__":
    main()
