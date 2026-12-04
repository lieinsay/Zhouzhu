"""按同一原机位、开局暴雨及前后真实天气，复查固定跨谷断面的实际通量。"""
import argparse
import json
from pathlib import Path
import sys

import numpy as np

from prepare import ROOT,CHANNEL_PROFILE,SHORE_PROFILE,sample_config,verify_package
from channel_states import RiverRun,file_sha
from channel_sections import ValleySections


DAYS=(72,74,79,85,94)


def read_weather_witness(out,trace,bed,axes):
    """Three native stages, including a direct match to the rejected final bed."""
    from matplotlib.tri import LinearTriInterpolator,Triangulation
    from verify_shores import CENTER
    local=out/"v5-weather.npz"
    if trace:
        prefix=trace/"2-8-"
        def rows(stage):return np.fromfile(str(prefix)+stage+".bin","<f8").reshape(-1,13)
        raw=rows("0-earlycreep")
        keys=np.fromfile(str(prefix)+"0-registered.tri","<i4").reshape(-1,3)
        faces=np.searchsorted(raw[:,0],keys)
        coords=(raw[:,1:3]-CENTER)@axes
        faces=faces[(abs(coords)<[82.,55.]).all(axis=1)[faces].all(axis=1)]
        ids,indices=np.unique(faces,return_inverse=True)
        stages=[]
        for phase in ("0-earlycreep","0-weather","1-repose"):
            stage=rows(phase)[ids];np.testing.assert_array_equal(stage[:,:3],raw[ids,:3]);stages.append(stage[:,3:5])
        np.savez_compressed(local,xz=raw[ids,1:3],tri=indices.reshape(-1,3).astype("<i4"),rock_soil=stages,bed_sha=bed.meta["bed_sha256"])
    if not local.exists():local=ROOT/"tools/terrain-view/evidence/channel/v5-weather.npz"
    with np.load(local,allow_pickle=False) as data:
        assert str(data["bed_sha"])==bed.meta["bed_sha256"]
        xy=(data["xz"]-CENTER)@axes
        T=Triangulation(*xy.T,data["tri"]);h=data["rock_soil"].sum(axis=2)
        np.testing.assert_allclose(h[2],bed.interp(*xy.T),rtol=0.,atol=1e-7)
        x,y=np.meshgrid(np.arange(-59.75,60.,.5),np.arange(-29.15,29.4,.5))
        result=[]
        for z in h[:2]:
            sample=LinearTriInterpolator(T,z)(x,y)
            assert not np.ma.getmaskarray(sample).any()
            quantiles=np.percentile(np.asarray(sample),[5,95])
            result.append(dict(low_m=quantiles[0],high_m=quantiles[1],relief_m=quantiles[1]-quantiles[0]))
        return result


def check_inherited_bank(out,trace,bank_points,bed,axes):
    from matplotlib.tri import Triangulation,LinearTriInterpolator
    from verify_shores import CENTER
    local=out/"inherited-bank.npz"
    if trace and bank_points:
        # World positions on the physical positive-depth boundary, sampled in
        # the middle of the opening map's upper bank. Keep positions with the
        # actual moment and anchor every phase to identical source node IDs.
        sample=np.load(bank_points,allow_pickle=False)[::4]
        points=sample[:,[3,5]];xy=(points-CENTER)@axes
        def raw(tag):return np.fromfile(trace/("2-8-"+tag+".bin"),"<f8").reshape(-1,13)
        first=raw("0-registered")
        ids=np.searchsorted(first[:,0],np.fromfile(trace/"2-8-0-registered.tri","<i4").reshape(-1,3))
        coords=(first[:,1:3]-CENTER)@axes
        mesh=Triangulation(*coords.T,ids)
        stages=("0-earlycreep","0-weather","1-earlycreep","1-weather","1-repose")
        columns=[]
        for stage in stages:
            state=raw(stage);np.testing.assert_array_equal(state[:,:3],first[:,:3])
            layers=[]
            for field in (3,4):
                model=LinearTriInterpolator(mesh,state[:,field])
                layers.append(np.stack([model(xy[:,0]+offset,xy[:,1]) for offset in (-3.125,0.,3.125)]))
            columns.append(layers)
        np.savez_compressed(local,xz_m=points,stages=stages,rock_soil=columns,bed_sha=bed.meta["bed_sha256"])
    if not local.exists():local=ROOT/"tools/terrain-view/evidence/channel/inherited-bank.npz"
    with np.load(local,allow_pickle=False) as data:
        assert str(data["bed_sha"])==bed.meta["bed_sha256"]
        xy=(data["xz_m"]-CENTER)@axes
        columns=data["rock_soil"]
        h=columns.sum(axis=1)
        for i,offset in enumerate((-3.125,0.,3.125)):
            np.testing.assert_allclose(h[-1,i],bed.interp(xy[:,0]+offset,xy[:,1]),atol=1e-7,rtol=0.)
        delta=h[:,1]-.5*(h[:,0]+h[:,2])
        return dict(points=len(xy),stencil_m=6.25,stages=list(map(str,data["stages"])),
            departure_m=np.sqrt(np.mean(delta**2,axis=1)).tolist(),
            current_cover_p10_p50_p90_m=np.percentile(columns[-1,1,1],[10,50,90]).tolist())


def measure_case(name,group,cache,out,camera):
    from shore_maps import ShoreMaps
    from verify_shores import CENTER
    run=RiverRun(group,cache)
    sections=ValleySections(run.topo,camera)
    profile=SHORE_PROFILE if name=="before" else CHANNEL_PROFILE
    verify_package(group,sample_config(profile).encode())
    result=dict(generator=run.stamp["generator"]["commit"],bed_sha256=run.bed_sha,
                bed_bytes=(run.folder/"bed-1.bin").stat().st_size,weather_payload_sha256=run.weather_payload,
                package_bytes=sum(p.stat().st_size for p in group.rglob("*") if p.is_file()),
                opening_checkpoint_sha256=file_sha(run.folder/"state-1.bin"),
                river_min_m3s=run.flat["num"]["hydro.river_min_q_m3s"],days={})
    year=len(run.forcing["reference_temp_c"]);q=run.response[:year]
    positive=q[q>0]
    for day,frame in run.days(DAYS):
        surf=run.surface(frame)
        row=sections.observe(surf,frame)
        row.update(rain_mm=run.forcing["rain_mm"][day],runoff_response=float(q[day]),
                   positive_year_percentile=float(np.mean(positive<=q[day])*100))
        result["days"][str(day)]=row
        layers=("water","ground") if day==85 else ("water",)
        ShoreMaps(out,f"{name}-{day}",camera,CENTER).add(0,run.topo,surf,views=("frame",),layers=layers)
        print(name,day,"已核对画幅、三条断面与水深图",flush=True)
    if name=="after":
        result["formation"]=run.stamp["direct_formation"][0]
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root",type=Path,default=ROOT/"build/terrain-sample-v6")
    parser.add_argument("--reference",type=Path,default=ROOT/"build/terrain-sample-v5/groups/6068")
    parser.add_argument("--old-river",type=Path,default=ROOT/"build/terrain-sample-v4/groups/6068")
    parser.add_argument("--candidate",type=Path)
    parser.add_argument("--fine",type=Path)
    parser.add_argument("--cold",type=Path,help="从空库存连续积分到开局的独立制包目录")
    parser.add_argument("--stage-trace",type=Path,help="从 v5 原生中间阶段更新 120 米岸坡见证")
    parser.add_argument("--bank-trace",type=Path,help="v6 岩柱各成形阶段观测目录")
    parser.add_argument("--bank-points",type=Path,help="同机位当前实际湿岸的源点记录")
    parser.add_argument("--output",type=Path,default=ROOT/"tools/terrain-view/evidence/channel")
    parser.add_argument("--case",choices=("before","after","both","assemble"),default="both")
    args=parser.parse_args();base=args.root.resolve()
    sys.path.insert(0,str(ROOT/"extern/skyisle-gen"))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(base/"native"))
    from skyisle_gen import _core
    from verify_shores import Bed,CENTER
    out=args.output.resolve();out.mkdir(exist_ok=True,parents=True)
    camera=json.loads((ROOT/"docs/water-evidence/20261202-terrain-shapes/registration.json").read_bytes())
    groups={"before":args.reference.resolve(),"after":(args.candidate or base/"groups/6068").resolve()}
    work=base/"channel-receipts";work.mkdir(exist_ok=True,parents=True)
    for key,folder in groups.items():
        if args.case in ("both",key):
            row=measure_case(key,folder,base/"channel-states"/key,out,camera)
            (work/(key+".json")).write_text(json.dumps(row,ensure_ascii=False,allow_nan=False),encoding="utf8")
    if args.case not in ("both","assemble"):return
    result={k:json.loads((work/(k+".json")).read_bytes()) for k in groups}
    yaw=camera["yaw"];s,c=np.sin(yaw),np.cos(yaw);axes=np.array([[c,-s],[-s,-c]])
    fine=args.fine or base/"fine/groups/6068"
    ref_cfg=(groups["after"]/"watershed/config.tsv").read_text("utf8")
    assert (fine/"watershed/config.tsv").read_text("utf8").replace("watershed.detail_refinement\t16.0",
                                                               "watershed.detail_refinement\t8.0")==ref_cfg
    for key,f in {**groups,"fine":fine}.items():
        native_bed=Bed(f,axes);meta=native_bed.meta
        if key=="fine":result[key]=meta
        else:
            assert meta["bed_sha256"]==result[key]["bed_sha256"]
            result[key]["site"]=meta
            if key=="before":result["v5_weather"]=read_weather_witness(out,args.stage_trace,native_bed,axes)
            if key=="after":result["current_bank"]=check_inherited_bank(out,args.bank_trace,args.bank_points,native_bed,axes)
            for d in DAYS:
                assert (out/f"{key}-{d}-frame-water.png").is_file()
    fine_run=RiverRun(fine,base/"channel-states/fine")
    fine_sections=ValleySections(fine_run.topo,camera)
    result["fine"]["days"]={}
    for d,frame in fine_run.days((74,85)):
        row=fine_sections.observe(fine_run.surface(frame),frame)
        for cut in row["sections"].values():cut.pop("profile")
        result["fine"]["days"][str(d)]=row
    assert result["before"]["weather_payload_sha256"]==result["after"]["weather_payload_sha256"]
    assert fine_run.weather_payload==result["after"]["weather_payload_sha256"]
    old_run=RiverRun(args.old_river.resolve(),base/"channel-states/old-river")
    old_sections=ValleySections(old_run.topo,camera)
    _,old_frame=next(old_run.days((85,)))
    old=old_sections.observe(old_run.surface(old_frame),old_frame)
    result["v4"]=dict(bed_sha256=old_run.bed_sha,opening=old,river_min_m3s=old_run.flat["num"]["hydro.river_min_q_m3s"])
    assert old_run.weather_payload==result["after"]["weather_payload_sha256"]
    historical=json.loads((ROOT/"tools/terrain-view/evidence/shore/report.json").read_bytes())
    assert old_run.bed_sha==historical["beds"]["before"]["bed_sha256"]
    if args.cold:
        verify_package(args.cold,sample_config(CHANNEL_PROFILE).encode())
        result["cold_reproduction"]={}
        for artifact in ("bed-1.bin","weather.bin","state-1.bin"):
            actual=file_sha(groups["after"]/"watershed"/artifact)
            assert actual==file_sha(args.cold/"watershed"/artifact)
            result["cold_reproduction"][artifact]=actual
    for day in DAYS:
        before=result["before"]["days"][str(day)];after=result["after"]["days"][str(day)]
        assert before["rain_mm"]==after["rain_mm"]
        for row in (before,after):
            assert row["wet_m2"]["0.01"]<=row["area_m2"] and row["volume_m3"]>=0
    result.update(seed=42,group=6068,island=1,seconds=27000,camera=camera,dates=DAYS,site_xz_m=CENTER.tolist())
    (out/"report.json").write_text(json.dumps(result,ensure_ascii=False,separators=(",",":"),allow_nan=False)+"\n",encoding="utf8")
    print(out/"report.json",flush=True)


if __name__=="__main__":main()
