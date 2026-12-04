"""从实际 HTTP 接口取同刻三角面观测，用真实游戏菜单、M 地图及碰撞回读。"""
import argparse
import base64
import json
import os
from pathlib import Path
import struct
import subprocess
import time
import urllib.parse
import urllib.request
import zlib

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
RUN = "seed42-terrain-v3"


def verify_grid(http, host, package, run=RUN):
    with http.open(host+f"/api/island/raster?run={run}&node=6068", timeout=90) as response:
        projection = json.load(response)
    packed = (package/"terrain.bin").read_bytes()
    raw = zlib.decompress(packed[12:])
    magic, version, rows, cols = struct.unpack_from("<4sIII",raw)
    assert (magic, version) == (b"ZZWG", 8)
    step = projection["step"]
    def source(dtype, offset):
        return np.frombuffer(raw,dtype,rows*cols,40+offset*rows*cols).reshape(rows,cols)[::step,::step].ravel()
    def web(key, dtype):
        return np.frombuffer(base64.b64decode(projection[key]),dtype)
    islands = web("island_id_i16","<i2")
    land = islands >= 0
    assert np.array_equal(web("height_f32","<f4")[land],source("<f4",0)[land])
    assert np.array_equal(islands[land],source("u1",8)[land])
    assert np.array_equal(web("sample_wet_u8","u1"),np.where(islands==1,source("u1",10),0))
    print(f"二维网页与游戏群栅格一致，陆地 {int(land.sum())} 格", flush=True)


def verify_river_table(package):
    packed = (package/'rivers.bin').read_bytes()
    magic, length = struct.unpack_from('<4sQ', packed)
    source = zlib.decompress(packed[12:])
    if magic != b'ZZR1' or length != len(source) or not source.startswith(b'rivers '):
        raise ValueError('修订包的无损河表损坏')
    print(f'群级河表 {len(packed):,} 字节，解包后 {length:,} 字节', flush=True)


def frame(http, host, day, run=RUN):
    q = urllib.parse.urlencode(dict(run=run, node=6068, island=1, year=0,
                                    day=day, seconds=27000, prepare=1))
    url = host+"/api/island/water?"+q
    end = time.monotonic()+1200
    while time.monotonic() < end:
        with http.open(url, timeout=90) as response:
            scene = json.load(response)
            if response.status == 200:
                if (scene["node"], scene["island"], scene["day"], scene["seconds"]) != (6068, 1, day, 27000):
                    raise ValueError("服务返回了不同的地点或时刻")
                registered = json.loads((ROOT/'game/terrain_review/terrain_sample_points.json').read_bytes())['points']
                if [p['name'] for p in scene['review_points']] != [p['name'] for p in registered] or scene['missing']:
                    raise ValueError("网页缺少站位或当刻水账")
                return scene
            if response.status != 202 or scene.get("state") != "pending":
                raise RuntimeError(str(scene))
        url = host+"/api/island/water/status?view="+scene["view"]
        time.sleep(2)
    raise TimeoutError("样板水情等待超时")


def verify_formation_terrain(http,host):
    receipt=json.loads((ROOT/'tools/terrain-view/evidence/formation-6068.json').read_bytes())
    line=receipt['original_section_xz_m']
    results={}
    for source,name in (('terrain-sample-v3','before'),('terrain-sample-v4','after')):
        def get(path,**kwargs):
            url=host+'/api/'+path+'?'+urllib.parse.urlencode(dict(source=source,node=6068,island=1,**kwargs))
            with http.open(url,timeout=60) as response:
                return response.read() if path=='mesh' else json.load(response)
        scene=get('scene');known=receipt[name]
        assert scene['sha256']==known['bed_sha256'] and scene['formation']['after']==(name=='after')
        path=';'.join(','.join(map(str,p)) for p in line[::2])
        profile=get('section',line=path,count=5)
        assert profile['source']==scene['sha256']
        distances=np.r_[0.,np.cumsum(np.linalg.norm(np.diff(line,axis=0),axis=1))]
        for (x,z),expected,at in zip(line,known['section_heights_m'],distances,strict=True):
            point=get('probe',x=x,z=z)
            idx=np.argmin(abs(np.asarray(profile['distance'])-at))
            assert abs(profile['distance'][idx]-at)<1e-7 and abs(profile['samples'][idx][0]-expected)<1e-7
            assert point['inside'] and abs(point['reference']-expected)<1e-7
        raw=get('mesh',mode='detail',x=line[2][0],z=line[2][1],span=115)
        tag,size=struct.unpack_from('<4sI',raw)
        meta=json.loads(raw[8:8+size])
        assert tag==b'ZTV1' and meta['source']==scene['sha256'] and not meta['overview']
        offset=8+(size+3)//4*4
        vertices=np.frombuffer(raw,'<f4',offset=offset,count=meta['vertices']*meta['stride']).reshape(-1,meta['stride'])
        tris=np.frombuffer(raw,'<u4',offset=offset+vertices.nbytes).reshape(-1,3)
        origin=meta['origin'];error=0.
        for i in np.linspace(0,len(tris)-1,19,dtype=int):
            center=vertices[tris[i],:3].astype(float).mean(axis=0)
            point=get('probe',x=center[0]+origin[0],z=center[1]+origin[2])
            error=max(error,abs(point['reference']-(center[2]+origin[1])))
        assert error<.002
        results[name]=dict(bed_sha256=scene['sha256'],matching_native_section_readings=len(line),
                           displayed_centroids=19,max_mesh_source_error_m=error)
    print('两份网页源网格各 19 个面心与同址五个原床面读数通过核对',flush=True)
    return results


def verify_shore_terrain(http,host,channel=False):
    with http.open(host+("/channel-data/report.json" if channel else "/shore-data/report.json"),timeout=20) as response:
        report=json.load(response)
    yaw=report["camera"]["yaw"]
    c,s=np.cos(yaw),np.sin(yaw)
    x,z=np.array(report["site_xz_m"])+np.array([-30.,20.])@np.array([[c,-s],[-s,-c]])
    results={}
    pair=("terrain-sample-v5","terrain-sample-v6") if channel else ("terrain-sample-v4","terrain-sample-v5")
    for key,source in zip(("before","after"),pair,strict=True):
        q=urllib.parse.urlencode(dict(source=source,node=6068,island=1,x=x,z=z))
        with http.open(host+"/api/scene?"+q,timeout=120) as response:
            scene=json.load(response)
        with http.open(host+"/api/probe?"+q,timeout=30) as response:
            point=json.load(response)
        known=report[key]["site"] if channel else report["beds"][key]
        assert scene["sha256"]==known["bed_sha256"]
        assert point["inside"] and abs(point["reference"]-known["site_height_m"])<1e-7
        results[key]=dict(sha256=scene["sha256"],bed_height_m=point["reference"])
    return results


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--url")
    p.add_argument("--godot", default="D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe")
    p.add_argument("--days", type=int, nargs="+", default=[85, 86])
    p.add_argument("--grid-only", action="store_true")
    groups=p.add_mutually_exclusive_group()
    groups.add_argument("--creep", action="store_true", help="核对坡面输土后重算的源包和水情")
    groups.add_argument("--shores", action="store_true", help="核对河湖岸源包、原位床高和同日水情")
    groups.add_argument("--channel", action="store_true", help="核对河槽跨日对照页及对应的原生开局")
    p.add_argument("--web-only", action="store_true", help="读取真实水系检查点和群栅格，在网页验收")
    p.add_argument("--terrain-url", help="同时核对指定原位地形台的两份实际源网格")
    p.add_argument("--package", type=Path, help="在安装前对照独立制包目录")
    args = p.parse_args()
    version="v6" if args.channel else "v5" if args.shores else "v4" if args.creep else "v3"
    run="seed42-terrain-"+version
    port={"v6":8655,"v5":8652,"v4":8651,"v3":8647}[version]
    host=(args.url or f'http://127.0.0.1:{port}').rstrip('/')
    output = ROOT/("build/terrain-sample-"+version)/"acceptance"
    user = output/"test-user"
    user.mkdir(exist_ok=True, parents=True)
    http = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    package = args.package.resolve() if args.package else (output.parent/"groups/6068" if version!="v3" else ROOT/"game/planet/terrain-sample-v3/groups/6068")
    verify_river_table(package)
    verify_grid(http, host, package, run)
    if args.terrain_url:
        terrain_url=args.terrain_url.rstrip('/')
        check=(verify_shore_terrain(http,terrain_url,args.channel) if args.shores or args.channel
               else verify_formation_terrain(http,terrain_url))
        (output/'terrain-sources.json').write_text(json.dumps(check,indent=2)+'\n',encoding='utf8')
    if args.grid_only:
        return
    for day in args.days:
        scene = frame(http, host, day, run)
        if args.channel and day==85:
            old=frame(http,host,day,"seed42-terrain-v5")
            if old["source"]!="退回的浅滩样板 · 剧情水文检查点" or scene["source"]!="河槽复核 · 剧情水文检查点":
                raise ValueError("跨日对照的开局源包与水文检查点不符")
        if args.shores and day==85:
            old=frame(http,host,day,"seed42-terrain-v4")
            if old["source"]!="原岸线 · 剧情水文检查点" or scene["source"]!="风化与河湖岸冲淤 · 剧情水文检查点":
                raise ValueError("原机位两份水情未使用登记的独立开局检查点")
        if args.creep and day==85 and scene['source']!='坡面输土后 · 剧情水文检查点':
            raise ValueError('开局网页未使用该床面的真实水情检查点')
        source = output/f"day-{day}.json"
        source.write_text(json.dumps({k: scene[k] for k in ("run","node","island","day","seconds","source","points",
                          "triangles","cell_count","lake_count","small_basin_count","review_points")}, ensure_ascii=False,
                          indent=2), encoding="utf-8")
        if args.web_only:
            print(f"第 {day} 天网页读回 {scene['cell_count']} 个水力单元：{source}",flush=True)
            continue
        log = output/f"game-{day}.log"
        completed = subprocess.run([args.godot, "--headless", "--path", str(ROOT/"game"), "--log-file", str(log),
                                    "--script", "res://tests/terrain_sample_e2e.gd", "--", "--reference="+str(source),
                                    *(["--terrain-package="+package.as_posix()] if args.package or version!="v3" else [])],
                                   cwd=ROOT, env={**os.environ, "APPDATA":str(user), "LOCALAPPDATA":str(user)},
                                   timeout=420, capture_output=True)
        text = log.read_text(encoding="utf-8", errors="replace")
        if (completed.returncode or "TERRAIN_SAMPLE_RESULT errors=0" not in text or
                "SCRIPT ERROR:" in text or "ERROR:" in text):
            raise RuntimeError(f"游戏验收失败，退出码 {completed.returncode}：{log}")
        print(f"day {day} OK: {source} / {log}", flush=True)


if __name__ == "__main__":
    main()
