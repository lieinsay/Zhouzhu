"""同一份游戏床面、天气和地下库存上的实时时序采样。"""
from pathlib import Path
import hashlib
import json
import os
import tempfile
import zlib

import numpy as np


def file_sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream,"sha256").hexdigest()


class RiverRun:
    def __init__(self,group,cache):
        from audit_shape import read_config
        from skyisle_gen import _core
        from skyisle_gen.web.water_source import Archive,published_bed,published_weather
        self.folder=group/"watershed"
        self.cache=cache
        self.stamp=json.loads((group/"stamp.json").read_bytes())
        self.checkpoint_day=json.loads((group/"world.json").read_bytes())["hydro"]["watershed_calendar_day"]
        self.signature=self.stamp["run"]["island_sha1"]
        self.bed_sha=file_sha(self.folder/"bed-1.bin")
        self.weather_sha=file_sha(self.folder/"weather.bin")
        self.flat=read_config(self.folder)
        bed=published_bed(Archive(self.folder/"bed-1.bin",b"ZWB1",6068,self.signature),1,self.flat)
        self.config=_core.make_config(self.flat)
        settings=self.flat["num"]
        mapping=bed.map_passages(self.config,settings["local.specific_yield"],settings["local.ground_speed_m_s"])
        self.mesh=bed.hydraulic_mesh(mapping["portal_nodes"])
        self.topo=self.mesh.view_mesh()
        self.pipes=mapping["pipes"]
        weather=Archive(self.folder/"weather.bin",b"ZWW1",6068,self.signature)
        if weather.kind==b"ZWW2" and getattr(_core,"watershed_weather_archive_version",1)<2:
            raise ValueError("此天气包需要能接续开局前雨雪的原生核")
        self.weather_payload=hashlib.sha256(weather.raw).hexdigest()
        self.forcing=dict(**published_weather(weather),seep_m_day=self.flat["vec"]["local.seep_m_day"],
                          resolve_surface=False,source_passages=True,finite_pipes=self.pipes,evaluation_start_day=0,end_at_moment=True)
        self.response=np.asarray(bed.forming_daily_factors(self.forcing,self.config))

    def published_state(self):
        from skyisle_gen.web.water_source import Archive
        from skyisle_gen.web.water_replay import validate_state
        source=Archive(self.folder/"state-1.bin",b"ZWC1",6068,self.signature)
        checks=[zlib.crc32((self.folder/n).read_bytes()) for n in ("bed-1.bin","weather.bin")]
        if source.take("iII")!=(1,*checks):raise ValueError("水力库存与床面或天气不符")
        day,seconds,step=source.take("idd")
        if day+seconds/self.forcing["day_seconds"]!=self.checkpoint_day:raise ValueError("水力库存与开局历日不符")
        state=dict(day=day,seconds=seconds,step=step)
        for name in ("moment_stage","moment_low","moment_volume","moment_flow"):
            state[name]=source.array().copy()
        state["active"]=source.array("<i4").copy()
        count,=source.take("I")
        patches=[];ends=[];stocks=[]
        for i in range(count):
            seq, inlet, spring, stock=source.take("iiid")
            if seq!=i:raise ValueError("水力库存中的地下通路次序不符")
            ends.append((inlet,spring));stocks.append(stock);patches.append(source.array().copy())
        source.finish()
        state.update(ends=np.array(ends,dtype=np.int32).reshape(-1,2),stocks=np.asarray(stocks),
                     offsets=np.r_[0,np.cumsum([len(p) for p in patches],dtype=np.int64)],
                     patches=np.concatenate(patches) if patches else np.empty(0))
        validate_state(state,self.topo["cell_count"],self.pipes)
        if state["moment_flow"].shape!=(len(self.topo["faces"]),):raise ValueError("源库存缺少逐面流量")
        return state

    def restore(self,state):
        ends=state["ends"]
        if len(self.pipes)!=len(ends):
            raise ValueError("历史水情的地下通路数与床面不符")
        for i,p in enumerate(self.pipes):
            if list(ends[i])!=[p["inlet_node"],p["spring_node"]]:
                raise ValueError("历史水情的地下通路端点与床面不符")
            p["initial_m3"]=float(state["stocks"][i])
            left,right=state["offsets"][i:i+2]
            if left<right:p["initial_patch_m3"]=state["patches"][left:right].tolist()
        self.forcing.update(start_day=int(state["day"]),start_seconds=float(state.get("seconds",27000.)),initial_step_seconds=float(state["step"]),
            initial_active=state["active"].tolist(),initial_volumes=state["moment_volume"].copy(),
            initial_head_hi=state["moment_stage"].copy(),initial_head_lo=state["moment_low"].copy())

    def read(self,day,directory=None,seconds=27000.):
        path=(directory or self.cache)/f"day{day}.npz"
        if not path.is_file():return None
        with np.load(path,allow_pickle=False) as data:
            if not {"bed_id","weather_id","day"}<=set(data.files):
                return None
            if (str(data["bed_id"])!=self.bed_sha or str(data["weather_id"])!=self.weather_sha or
                    int(data["day"])!=day or float(data.get("seconds",27000.))!=seconds):
                raise ValueError(f"{path} 的床面、天气或时间戳不符")
            return {k:data[k] for k in data.files}

    def save(self,day,state,directory=None):
        directory=directory or self.cache
        directory.mkdir(parents=True,exist_ok=True)
        path=directory/f"day{day}.npz"
        with tempfile.NamedTemporaryFile(dir=directory,delete=False) as stream:
            temp=Path(stream.name)
            try:
                np.savez_compressed(stream,**state,bed_id=self.bed_sha,weather_id=self.weather_sha,day=day)
            except BaseException:
                stream.close()
                temp.unlink(missing_ok=True)
                raise
        try:os.replace(temp,path)
        finally:temp.unlink(missing_ok=True)

    def solve(self,day,seconds):
        day_seconds=self.forcing["day_seconds"]
        accepted={}
        def capture(at,hi,volume,active,step,lo,t):
            if abs((at-day)*day_seconds+t-seconds)<1e-6:accepted.update(active=active.copy(),step=step)
        forcing=dict(self.forcing,moment_day=day,moment_seconds=seconds)
        result=self.mesh.water(forcing,self.config,[],max_step_seconds=self.flat["num"]["local.max_water_step_s"],
                               day_frame=capture)
        if (result["moment_day"],result["moment_seconds"])!=(day,seconds) or accepted.get("step",0.)<=0.:
            raise ValueError("原生水力积分未到达登记历日")
        pipes=result["finite_pipes"];patches=[p.get("final_patch_m3",[]) for p in pipes]
        return dict(ends=np.asarray([[p["inlet_node"],p["spring_node"]] for p in pipes],dtype=int).reshape(-1,2),
            stocks=np.asarray([p["final_m3"] for p in pipes]),offsets=np.r_[0,np.cumsum(list(map(len,patches)))].astype(int),
            patches=np.asarray([v for group in patches for v in group]),seconds=seconds,**accepted,
            **{k:result[k] for k in ("moment_stage","moment_low","moment_volume","moment_flow")})

    def midnight(self,day,directory):
        boundary=self.read(day,directory,0.)
        if boundary is not None:
            self.restore(boundary)
            return
        prior=next((d for d in range(day-1,-1,-1) if (directory/f"day{d}.npz").is_file()),None)
        if prior is not None:
            self.restore(self.read(prior,directory,0.))
        else:
            for key in ("start_day","start_seconds","initial_step_seconds","initial_active","initial_volumes","initial_head_hi","initial_head_lo"):
                self.forcing.pop(key,None)
            for pipe in self.pipes:
                pipe.pop("initial_m3",None)
                pipe.pop("initial_patch_m3",None)
        at=prior or 0
        # Cap the size of each native diagnostic result. The solver already
        # lands at midnight, including on days that are never observed.
        span=14
        while at<day:
            stop=min(at+span,day)
            try:
                state=self.solve(stop,0.)
            except MemoryError:
                if stop-at<=1:raise
                span=max(1,(stop-at)//2)
                print("从最近的午夜库存重试",at,"每次天数",span,flush=True)
                continue
            # The kernel reconstructs edge fluxes from the compensated heads.
            # Midnight snapshots resume the solve. Morning frames retain their measured fluxes.
            del state["moment_flow"]
            self.save(stop,state,directory)
            self.restore(dict(state,day=stop))
            at=stop
            print("已保存日界水量",stop,flush=True)

    def days(self,dates,*,independent_mornings=False):
        from skyisle_gen.web.water_source import published_frame
        from audit_shape import read_config
        if list(dates)!=sorted(set(dates)):
            raise ValueError("同一条回放的观测日期须按时间递增")
        midnight=self.cache/"midnight"
        for day in dates:
            cached=self.read(day)
            if cached is not None:
                if "step" in cached and not independent_mornings:self.restore(cached)
                yield day,cached
                continue
            if day>=85 and self.checkpoint_day==85.3125:
                # Start at the actual published 85 07:30 checkpoint, including
                # its low head, active cells and every underground stock.
                _,frame,_,_,_=published_frame(self.folder,self.signature,read_config(self.folder),6068,1,day,27000.,
                                              lambda _:None,None)
                self.save(day,frame)
                yield day,frame
                continue
            if independent_mornings:
                # Midnight is already an obligatory solver stop. A morning
                # observation branches from it and never becomes next day's input.
                self.midnight(day,midnight)
            state=self.solve(day,27000.)
            self.save(day,state)
            if not independent_mornings:self.restore(dict(state,day=day))
            yield day,state

    def surface(self,frame):
        return self.mesh.water_view_surface(self.config,frame["moment_stage"],frame["moment_volume"],frame["moment_flow"])
