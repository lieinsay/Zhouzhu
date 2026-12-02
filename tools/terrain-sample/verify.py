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


def verify_grid(http, host, package):
    with http.open(host+f"/api/island/raster?run={RUN}&node=6068", timeout=90) as response:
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


def frame(http, host, day):
    q = urllib.parse.urlencode(dict(run=RUN, node=6068, island=1, year=0,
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


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--url", default="http://127.0.0.1:8647")
    p.add_argument("--godot", default="D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe")
    p.add_argument("--days", type=int, nargs="+", default=[85, 86])
    p.add_argument("--grid-only", action="store_true")
    p.add_argument("--package", type=Path, help="在安装前对照独立制包目录")
    args = p.parse_args()
    output = ROOT/"build/terrain-sample-v3/acceptance"
    user = output/"test-user"
    user.mkdir(exist_ok=True, parents=True)
    http = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    package = args.package.resolve() if args.package else ROOT/"game/planet/terrain-sample-v3/groups/6068"
    verify_river_table(package)
    verify_grid(http, args.url.rstrip("/"), package)
    if args.grid_only:
        return
    for day in args.days:
        scene = frame(http, args.url.rstrip("/"), day)
        source = output/f"day-{day}.json"
        source.write_text(json.dumps({k: scene[k] for k in ("run","node","island","day","seconds","source","points",
                          "triangles","cell_count","lake_count","small_basin_count","review_points")}, ensure_ascii=False,
                          indent=2), encoding="utf-8")
        log = output/f"game-{day}.log"
        completed = subprocess.run([args.godot, "--headless", "--path", str(ROOT/"game"), "--log-file", str(log),
                                    "--script", "res://tests/terrain_sample_e2e.gd", "--", "--reference="+str(source),
                                    *(["--terrain-package="+package.as_posix()] if args.package else [])],
                                   cwd=ROOT, env={**os.environ, "APPDATA":str(user), "LOCALAPPDATA":str(user)},
                                   timeout=420, capture_output=True)
        text = log.read_text(encoding="utf-8", errors="replace")
        if (completed.returncode or "TERRAIN_SAMPLE_RESULT errors=0" not in text or
                "SCRIPT ERROR:" in text or "ERROR:" in text):
            raise RuntimeError(f"游戏验收失败，退出码 {completed.returncode}：{log}")
        print(f"day {day} OK: {source} / {log}", flush=True)


if __name__ == "__main__":
    main()
