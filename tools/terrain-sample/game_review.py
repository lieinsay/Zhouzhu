"""把已接受的同一时刻存水交回游戏的正式制包器。"""
from pathlib import Path
import json
import os
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zlib

import numpy as np

from prepare import ROOT


def checkpoint_bytes(run, state, day, seconds):
    from skyisle_gen.web.water_replay import validate_state
    validate_state(state, run.topo["cell_count"], run.pipes)
    if len(state["moment_flow"]) != len(run.topo["faces"]):
        raise ValueError("缺少当时的逐面流量")
    checks = [zlib.crc32((run.folder / n).read_bytes()) for n in ("bed-1.bin", "weather.bin")]
    raw = bytearray(struct.pack("<iIIidd", 1, *checks, day, seconds, state["step"]))

    def series(values, dtype):
        values = np.asarray(values, dtype=dtype)
        raw.extend(struct.pack("<I", len(values)))
        raw.extend(values.tobytes())

    for name in ("moment_stage", "moment_low", "moment_volume", "moment_flow"):
        series(state[name], "<f8")
    series(state["active"], "<i4")
    raw.extend(struct.pack("<I", len(run.pipes)))
    for i, (ends, stock) in enumerate(zip(state["ends"], state["stocks"], strict=True)):
        raw.extend(struct.pack("<iiid", i, *ends, stock))
        lo, hi = state["offsets"][i:i+2]
        series(state["patches"][lo:hi], "<f8")
    return struct.pack("<4sq40sI", b"ZWC1", 6068, run.signature.encode("ascii"), len(raw)) + zlib.compress(raw, 1)


def prepare_game(work, cache, native):
    from channel_states import RiverRun, file_sha
    from skyisle_gen.web.water_replay import trajectory_key
    day, seconds = 94, 27000.
    src = work / "groups/6068"
    output = ROOT/"build/island-review-6068"
    group = output/"groups/6068"
    receipt = output/"source.json"
    src_files = {n:file_sha(src/"watershed"/n) for n in ("bed-1.bin","weather.bin","state-1.bin","config.tsv")}
    identity = dict(source=src_files,native=file_sha(native),day=day,seconds=seconds)
    if receipt.is_file():
        previous = json.loads(receipt.read_bytes())
        if previous.get("input")==identity and previous.get("files") and all(
                (group/n).is_file() and file_sha(group/n)==sha for n,sha in previous["files"].items()):
            return group
    run = RiverRun(src, work / "source-observations/states/land" / file_sha(native))
    entry = json.loads((work/"sources.json").read_bytes())["runs"]["seed42-terrain-v6-history"]
    length = run.forcing["day_seconds"]
    whole = int(run.checkpoint_day)
    origin = whole, (run.checkpoint_day-whole)*length
    key = trajectory_key(run.folder, 6068, 1, entry["settings_sha256"], native, *origin)
    ready = cache.find(key, origin, (day, 0.), run.topo["cell_count"], run.pipes)
    if ready is None:
        checkpoint = run.folder/"state-1.bin"
        expected = None
    else:
        d, s, state = ready
        run.restore(dict(state, day=d, seconds=s))
        state = run.solve(day, seconds)
        reference = run.read(day)
        if reference is not None:
            for field in ("moment_stage", "moment_volume", "moment_flow"):
                np.testing.assert_array_equal(state[field], reference[field])
        expected = checkpoint_bytes(run, state, day, seconds)
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        if expected is not None:
            checkpoint = Path(tmp)/"state-1.bin"
            checkpoint.write_bytes(expected)
        def valid():
            return ((group/"world.json").is_file() and (group/"watershed/state-1.bin").is_file() and
                    json.loads((group/"world.json").read_bytes())["hydro"]["watershed_calendar_day"] == day+seconds/length and
                    all(file_sha(group/"watershed"/name) == file_sha(run.folder/name) for name in ("bed-1.bin","weather.bin")) and
                    (expected is None or (group/"watershed/state-1.bin").read_bytes()[:56] == expected[:56] and
                     zlib.decompress((group/"watershed/state-1.bin").read_bytes()[56:]) == zlib.decompress(expected[56:])))
        if expected is None or not valid():
            subprocess.run([str(ROOT/"cmake-build-debug/zhouzhu_gen.exe"), "group", "--config", str(run.folder/"config.tsv"),
                            "--seed","42","--node","6068","--watershed-island","1","--out",str(group),
                            "--lod-layout",str(ROOT/"game/planet/seed42/lods.bin"),"--calendar-day",str(day+seconds/length),
                            "--previous-weather-year","1","--watershed-checkpoint",str(checkpoint)], cwd=ROOT,check=True)
            if not valid():
                raise ValueError("游戏重新制包后的床面、天气或水情与来源不符")
        files = {p.relative_to(group).as_posix():file_sha(p) for p in group.rglob("*") if p.is_file()}
        entry = Path(tmp)/"source.json"
        entry.write_text(json.dumps(dict(input=identity,files=files),indent=2)+"\n","utf8")
        os.replace(entry,receipt)
    return group


def play(group):
    settings = ET.parse(ROOT/".run/zhouzhu.run.xml").find("configuration")
    subprocess.Popen([settings.attrib["RUN_PATH"], "--path", str(ROOT/"game"),
                      "res://terrain_review/terrain_sample.tscn", "--", "--terrain-package="+group.as_posix()],cwd=ROOT)


if __name__=="__main__":
    import argparse
    p=argparse.ArgumentParser(description="进入已制包的 6068 群主河验收场景")
    p.add_argument("--review",type=Path,required=True)
    p.add_argument("--variant",choices=("coarse","fine","receiver","revised"),default="receiver")
    args=p.parse_args()
    info=json.loads(args.review.read_bytes())
    group=(ROOT/info["work"]/info["water"][args.variant]["package"]/"game/groups/6068").resolve()
    stamp=json.loads((group/"stamp.json").read_bytes())
    if stamp["node"]!=6068 or stamp["run"]["seed"]!=42 or not (group/"terrain_review.json").is_file():
        raise ValueError("主河验收入口与源包不匹配")
    play(group)
