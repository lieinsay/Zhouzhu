"""用验收后的 ZIB1 制作独立 6068 游戏群包，并用 C++ 连续场寻找验收测点。"""
from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
import shutil
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build/island-body-6068"
SOURCE = ROOT / "build/reach-review-6068/both-6m/groups/6068"
OUTPUT = WORK / "game/groups/6068"
OPENING = 85.3125
# 审查使用的确切档案。源目录可能有同群同岛的其他试算，身份字段相同也要校验档案。
BODY_SHA256 = "080a57ee03cddd6117ade49a640e1eeaa4aa1474a4a9d6c0bc8baf29ac23a2c8"


def load_source():
    sys.path.insert(0, str(ROOT / "extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0, str(WORK / "native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_source import Archive, published_weather
    if Path(_core.__file__).resolve().parent != (WORK / "native").resolve():
        raise RuntimeError("没有加载已验收样板的原生扩展")
    stamp = json.loads((source_file("stamp.json")).read_bytes())
    sig = stamp["run"]["island_sha1"]
    world = json.loads(source_file("world.json").read_bytes())
    if (world["source"]["seed"], world["source"]["node"], stamp["node"]) != (42, 6068, 6068):
        raise ValueError("基础群包的种子或群号与样板不符")
    zib = WORK / "island-1.zib"
    metadata = WORK / "sources.json"
    if metadata.is_file():
        record = json.loads(metadata.read_bytes())["runs"]["seed42-body3d"]
        if (record["island_sha1"] != sig or (WORK / record["groups"]).resolve() != SOURCE.parent.resolve() or
                (WORK / record["zib_islands"]["6068:1"]).resolve() != zib.resolve()):
            raise ValueError("ZIB1 构建记录与基础群包不同源")
    weather = published_weather(Archive(source_file("watershed/weather.bin"), b"ZWW1", 6068, sig))
    raw = zib.read_bytes()
    if hashlib.sha256(raw).hexdigest() != BODY_SHA256:
        raise ValueError("ZIB1 档案指纹与验收产物不符")
    body, parse_ms = _core.IslandBody3D.deserialize_zib1(raw)
    if (body.seed, body.node_id, body.island_id) != (42, 6068, 1):
        raise ValueError("样板不是 6068 群 1 号岛")
    states = {}
    times = {}
    for day in (72, 85, 94):
        states[day], times[day] = body.solve_water_moment(weather, day, (OPENING % 1) * weather["day_seconds"])
    return stamp, raw, body, states, dict(parse_ms=parse_ms, solve_ms=times)


def source_file(name):
    path = SOURCE / name
    if not path.is_file():
        raise FileNotFoundError(f"6068 同源底包缺少 {name}：{SOURCE}")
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


def select_points(body, states, neighbor, origin):
    summary = body.summary()
    rain = states[85]
    dry = states[72]

    def wet(x, z, state=rain):
        return body.evaluate_water_at(x, z, state)

    def lake_at(x, z, lake_id):
        s = body.sample_surface(x, z)
        return (s["land"] and s["lake_id"] == lake_id and
                s["lake_basin_w"] >= s["chan_valley_w"] and wet(x, z)["depth_m"] >= .08)

    def bank(point, radii, height=None, max_slope=10.):
        x, z = point
        for a, b in scan_around(x, z, radii):
            s = body.sample_surface(a, b)
            w = wet(a, b)
            # The dry clearance is measured against the station water level, not the -25 m no-source sentinel.
            if s["land"] and s["slope_deg"] < max_slope and w["signed_depth_m"] <= -.4 and (
                    height is None or s["ground_y"] >= height+.4):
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

    def station(name, p, offset, span):
        x, z = p
        return dict(name=name, x=x, z=z, standing_offset_m=offset, span_m=span,
                    natural_bed=body.sample_surface(x, z)["ground_y"])

    reaches = {r["id"]: r for r in summary["reaches"]}
    metrics = [m for m in body.measure_deep_reaches(rain, 3.)
               if reaches[m["reach_id"]]["is_main_stem"] and m["max_continuous_len_m"] > 0]
    for m in sorted(metrics, key=lambda a: a["peak_depth_m"], reverse=True):
        cx, cz = m["center"]
        candidates = [(cx, cz), *scan_around(cx, cz, (.5, 1., 2., 3.), 16)]
        pool = max(candidates, key=lambda p: wet(*p)["depth_m"])
        water = wet(*pool)
        offset = bank(pool, range(4, 17), water["stage_m"])
        if offset is not None and water["depth_m"] > 3. and wet(*pool, dry)["depth_m"] > 2.8:
            break
    else:
        raise ValueError("找不到同时满足跨日深度和 4～16 m 干岸条件的主河深潭")
    deep_point = station("主河3m+独立深潭", pool, offset, 200.)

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
        peninsula = None
        for a, b in lake["shoreline"][::max(1, len(lake["shoreline"])//400)]:
            a, b = float(a), float(b)
            if not body.sample_surface(a, b)["land"] or wet(a, b)["signed_depth_m"] > -.15:
                continue
            for d in (8., 16., 24., 40.):
                for i in range(8):
                    tx, tz = math.cos(i*math.pi/4), math.sin(i*math.pi/4)
                    if not (lake_at(a+d*tx,b+d*tz,lid) and lake_at(a-d*tz,b+d*tx,lid)
                            and lake_at(a+d*tz,b-d*tx,lid)):
                        continue
                    back = body.sample_surface(a-d*tx,b-d*tz)
                    if back["land"] and wet(a-d*tx,b-d*tz)["signed_depth_m"] < -.1:
                        peninsula = [a,b]
                        break
                if peninsula:
                    break
            if peninsula:
                break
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

    ephemeral = None
    for r in (r for r in summary["reaches"] if r["is_ephemeral"]):
        for x,z,*_ in r["stations"]:
            p=(float(x),float(z))
            s=body.sample_surface(*p)
            d=wet(*p)["depth_m"]
            if s["reach_id"]==r["id"] and s["lake_id"]<0 and wet(*p,dry)["depth_m"]==0 and d>=.08:
                if ephemeral is None or d>ephemeral[0]:
                    ephemeral=(d,*p)
    if ephemeral is None:
        raise ValueError("源岛没有符合枯水干涸、暴雨起流的山溪点")

    edit = None
    # 挑真实的 1 m 编辑格中心，既能挖入水位，也有紧邻着的常流水线。
    feet = [(origin[0]+math.floor(pool[0]-origin[0])+i+.5, origin[1]+math.floor(pool[1]-origin[1])+j+.5)
            for j in range(-15,16) for i in range(-15,16)]
    for a,b in sorted(feet,key=lambda p: math.dist(p,pool)):
        s=body.sample_surface(a,b)
        w=wet(a,b)
        if s["land"] and -.9 <= w["signed_depth_m"] <= -.12 and any(
                wet(a+i,b+j)["depth_m"]>=.08 for i,j in ((1,0),(-1,0),(0,1),(0,-1))):
            edit=[a,b]
            break
    if edit is None:
        raise ValueError("找不到紧邻深潭、可用地形编辑连水的低岸格")

    dam_reach=reaches[m["reach_id"]]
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
    probes=dict(peninsula=peninsula, terrace=terrace, puddle=puddle, ephemeral=list(ephemeral[1:]), edit=edit,
                narrow=[32193.93,-26406.92],
                dam=dict(reach_id=dam_reach["id"],station_id=dam,crest_elev_m=dam_crest,probe=dam_probe),
                cliff_geology_y=ground["rock_y"]-.15, cavity=cavity, strata=list(material_probes.values()),
                nonzero_macro_strata=len(strata), neighbor=neighbor)
    return [deep_point,lake_point,cliff_point],probes


def main():
    stamp, raw, body, states, timing = load_source()
    world=json.loads(source_file("world.json").read_bytes())
    assert world["source"]["node"]==6068
    rim=world["hydro"]["watershed_weather_rim_m"]
    terrain,neighbor,origin=patch_grid(source_file("terrain.bin").read_bytes(),body)
    stations,probes=select_points(body,states,neighbor,origin)
    world["hydro"]=dict(island_body_version=1,island_body_islands=[1],
                        watershed_calendar_day=OPENING,watershed_weather_rim_m=rim)
    survey=dict(node=6068,island=1,island_sha1=stamp["run"]["island_sha1"],replace_stations=True,
                points=stations,probes=probes,source_sha256=hashlib.sha256(raw).hexdigest(),native_timing=timing)
    if not OUTPUT.resolve().is_relative_to(WORK.resolve()):
        raise ValueError("输出越过独立样板目录")
    water=OUTPUT/"watershed"
    water.mkdir(parents=True,exist_ok=True)
    if any(water.glob("bed-*.bin")) or any(water.glob("state-*.bin")):
        raise ValueError("目标目录混入旧版流域床面或检查点，请保留并移走旧包后重跑")
    for name in ("weather.tsv","sites.tsv","resources.tsv","stamp.json","rivers.bin","lakes.tsv",
                 "watershed/config.tsv","watershed/weather.bin"):
        shutil.copyfile(source_file(name),OUTPUT/name)
    (water/"island-1.zib").write_bytes(raw)
    (OUTPUT/"terrain.bin").write_bytes(terrain)
    for name,data in (("world.json",world),("terrain_review.json",survey)):
        (OUTPUT/name).write_text(json.dumps(data,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    print(OUTPUT)
    print(json.dumps(dict(points=stations,probes=probes,timing=timing),ensure_ascii=False))


if __name__=="__main__":
    main()
