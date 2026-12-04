"""将调查台的实际时刻帧独立导成三维水面，与从游戏包直接跳日所得的三维资产逐字节核对。"""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import time

from channel_states import RiverRun,file_sha
from lowflow_history import save_json
from prepare import GEN,ROOT


def payload_sha(path):
    if path.suffix!=".gz":return file_sha(path)
    with gzip.open(path,"rb") as stream:return hashlib.file_digest(stream,"sha256").hexdigest()


def verify(scratch,dates):
    work=ROOT/"build/dry-season-6068"
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(work/"native"))
    from skyisle_gen import _core
    from skyisle_gen.web.water_view import WaterViews,publish_view
    kernel=Path(_core.__file__).resolve()
    if kernel.parent!=(work/"native").resolve() or getattr(_core,"watershed_weather_archive_version",1)<2:
        raise ValueError("三维校验载入了不同的原生核")
    kernel_sha=file_sha(kernel)
    source=RiverRun(work/"groups/6068",scratch/"states/land"/kernel_sha)
    web=WaterViews(work/"web",work/"sources.json",work/"views")
    result=dict(bed_sha256=source.bed_sha,weather_sha256=source.weather_sha,kernel_sha256=kernel_sha,days={})
    files=("cells.bin","bodies.bin","terrain.gz","surface.gz")
    for day in dates:
        token=web.prepare(dict(run="seed42-terrain-v6-history",node=6068,island=1,year=0,day=day,seconds=27000))
        rendered=web.status(token)
        while not isinstance(rendered,Path):
            if rendered["state"]=="error":raise ValueError(rendered["message"])
            time.sleep(2)
            rendered=web.status(token)
        info=json.loads(rendered.read_bytes())
        if info["missing"] or (info["day"],info["seconds"])!=(day,27000):raise ValueError("三维水面尚未完整")
        frame=source.read(day)
        if frame is None:raise ValueError(f"调查台缺少第 {day} 天的独立时刻帧")
        selection={k:info[k] for k in ("run","seed","node","island","year","day","seconds")}
        with tempfile.TemporaryDirectory(dir=scratch) as tmp:
            copy=Path(tmp)/"view"
            publish_view(copy,selection,lambda _: (source.mesh,frame,[],info["source"],source.config),lambda _:None)
            expected={f:payload_sha(rendered.parent/f) for f in files}
            calculated={f:payload_sha(copy/f) for f in files}
            if calculated!=expected:
                mismatch=[f for f in files if calculated[f]!=expected[f]]
                raise ValueError(f"第 {day} 天的独立调查帧与直接读包不一致，涉及 {', '.join(mismatch)}")
        target=next(p for p in info["review_points"] if p["name"]=="反馈截图原位")
        result["days"][str(day)]=dict(cell_count=info["cell_count"],view=token,sha256=expected,
                                      camera_target={key:target[key] for key in ("x","z","bed_m","depth_m")})
        print(day,info["cell_count"],"地形、逐格水量和交换、蓄水体与实际水面逐字节相同",flush=True)
    save_json(scratch/"three-d.json",result)


if __name__=="__main__":
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--scratch",type=Path,default=ROOT/"build/dry-season-6068/source-observations")
    ap.add_argument("--days",type=int,choices=(72,85),nargs="+",default=(72,85))
    args=ap.parse_args()
    verify(args.scratch,args.days)
