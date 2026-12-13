"""运行独立分页走访、重启复访及容量核算。在所选独立样板下新建测试档。"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

from audit_body3d_budget import PLANET, PHASE4, ROOT, fixtures, lod_index, read, size
from prepare_body3d_game import PHASE6
from verify_body3d_game import status_seed42

EVIDENCE = ROOT / "tools/terrain-view/evidence/6068-phase4"
# 独立走访默认限额。小池仅用于强制淘汰，不用于降低全星压力估算。
RESIDENT, STAGING = 800_000_000, 256_000_000


def require(condition, why):
    if not condition:
        raise ValueError(why)


def launch(godot: Path, folder: Path, leg: str):
    cmd = [godot, "--headless", "--max-fps", "120", "--path", "game",
           "--log-file", folder / f"{leg}-godot.log", "--script",
           "res://tests/paged_visits_e2e.gd", "--", folder.as_posix()]
    if leg == "restart":
        cmd.append("--restart")
    start = time.monotonic()
    with (folder / f"{leg}.log").open("wb") as log:
        try:
            code = subprocess.run(cmd, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=420).returncode
        except subprocess.TimeoutExpired:
            code = "timeout"
    (folder / f"{leg}-exit.log").write_text(f"{code} {time.monotonic()-start}\n", encoding="utf-8")
    require(code == 0, f"{leg} 退出码 {code}，见 {folder}")


def verified_leg(folder, leg):
    code, elapsed = (folder / f"{leg}-exit.log").read_text(encoding="utf-8-sig").split()
    log = (folder / f"{leg}.log").read_text(encoding="utf-8", errors="replace")
    require(code == "0" and "VISIT_PASS" in log and "ERROR:" not in log and "VISIT_FAIL" not in log,
            f"{leg} 未完整通过")
    data = read(folder / f"{leg}.json")
    require(data["restart"] == (leg == "restart") and data["edit_steps"] == -2 and data["plot_tilled"],
            "实景营造或田地恢复失败")
    for r in data["jumps"]:
        require(0 < r["package_ms"] <= r["loaded_ms"] <= r["floor_ms"] and r["frames"] > 0,
                "计时次序不符")
        require(r["visit_bytes"] <= data["limit"] and r["peak_bytes"] <= data["limit"]*2, "走访超限")
        if "package" in r:
            p = r["package"]
            require(p["bytes"] == sum(p["parts"].values()) == r["visit_bytes"] and p["islands"] > 0,
                    "整群长度或岛数不符")
    data["process_seconds"] = round(float(elapsed), 3)
    return data


def account(folder, memory_run=None, sample_root=PHASE4):
    baseline = read(EVIDENCE / "budget.json")
    installed = size(PLANET)
    group = sample_root / "game/groups/6068"
    sample = size(group)
    raw = (group / "watershed/island-1.zib").read_bytes()
    sample_digest = hashlib.sha256(raw).hexdigest()
    require(raw == (sample_root / "island-1.zib").read_bytes() and
            sample_digest == read(sample_root / "body-generation.json")["sha256"] and
            sample_digest == read(group / "terrain_review.json")["source_sha256"], "独立样板制包指纹不一致")
    lod = lod_index(PLANET / "lods.bin")
    require(installed == baseline["measured"]["installed"]["package"] and lod == baseline["lod"] and
            (sample_root != PHASE4 or sample == baseline["sample_bytes"]), "正式包、样板或远景档案与首轮账单不同")
    first, second = (verified_leg(folder, name) for name in ("visit", "restart"))
    a, b, again = first["jumps"][::2]
    hit = second["jumps"][0]
    require([r["node"] for r in first["jumps"]] == [5760, 6068, 6069, 6329, 5760, 6068] and
            [r["node"] for r in second["jumps"]] == [5760, 6068], "未走完整路线")
    require(not any(r["cached"] for r in (a, b, again)) and hit["cached"] and hit["evictions"] == 0 and
            [r["evictions"] for r in (a, b, again)] == [0, 1, 2], "淘汰或命中次数不符")
    require(again["peak_bytes"] == b["package"]["bytes"] + max(r["visit_bytes"] for r in (a, again)),
            "发布前同盘峰值不符")
    for k in ("payload", "field", "probe", "limit"):
        require(first[k] == second[k], f"重启前后不一致 {k}")
    profiles = list((folder / "profile").glob("visits-v5-*"))
    require(len(profiles) == 1, "需要单独的走访档")
    profile = profiles[0]
    groups = profile / "groups"
    package = groups / str(a["node"])
    require(list(groups.iterdir()) == [package] and size(groups) == again["visit_bytes"], "残留缓存或包长不符")
    payload = {p.relative_to(package).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
               for p in package.rglob("*") if p.is_file() and p.name != "stamp.json"}
    require(payload == first["payload"] and sum(f.endswith(".zib") for f in payload) == a["package"]["islands"],
            "重新生成后的有效载荷不同")
    stamp = read(package / "stamp.json")
    require(stamp["visit_zib_version"] == 5 and stamp["run"]["config_sha1"] == hashlib.sha1(
        (PLANET / "config.tsv").read_text(encoding="utf-8").encode()).hexdigest(), "来源配置不符")
    for key, info in second["saved"].items():
        path = profile / key / f"{a['node']}.gcz"
        require(path.stat().st_size == info["bytes"] and hashlib.sha256(path.read_bytes()).hexdigest() ==
                info["sha256"], f"重启后最终存档 {key} 不符")
    memory = {p.stem: p.stat().st_size for p in sorted((profile / "memory").glob("*.gcz"))}
    cases = first["edit_fixtures"]
    for name, f in fixtures().items():
        require(f["bytes"] == cases[name]["raw"] and (folder / (name + ".gcz")).stat().st_size ==
                cases[name]["compressed"], "改地样本不符")
        cases[name]["cells"] = f["cells"]

    # 旧存档只复用上次只读盘点的字节数。普通群以两组新实包中较大记忆计，六剧情群均取剧情最大值。
    legacy = baseline["cache"]["total_bytes"]
    fixed = installed + sample + legacy + RESIDENT + STAGING
    story = baseline["story_groups"]
    n = lod["groups"]
    normal_peak = max([memory[str(node)] for node in (a["node"], b["node"])] +
                      [data["memory"]["bytes"] for data in
                       (first["preserved_during_eviction"], first["saved"], second["saved"])])
    story_peak = max(memory[node] for node in story if node in memory)
    # 真实走时的村庄记忆会变化。可合并同配置、同群有效载荷、同一批测点的前一轮账单，只取更大值。
    digest = hashlib.sha256(json.dumps(payload, sort_keys=True).encode()).hexdigest()
    memory_reference = None
    if memory_run is not None:
        earlier = read(memory_run / "visits.json")
        require(earlier["payload_sha256"] == digest and earlier["config_sha1"] == stamp["run"]["config_sha1"]
                and earlier["jumps"][2]["node"] == b["node"], "不同源的记忆样本不能合并")
        memory_reference = earlier["memory_bytes"]
        normal_peak = max(normal_peak, *(memory_reference[str(node)] for node in (a["node"], b["node"])))
        story_peak = max(story_peak, *(memory_reference[node] for node in story if node in memory_reference))
    memory_total = (n - len(story)) * normal_peak + len(story) * story_peak
    scenarios = {}
    for name, case in cases.items():
        # 同步写一份临时账。即使临时账恰为最大样本也计入。
        temp = max(normal_peak, story_peak, case["compressed"])
        total = fixed + memory_total + n * case["compressed"] + temp
        scenarios[name] = dict(total=total, temp=temp, edits=n * case["compressed"],
                               headroom={str(g): g * 10**9 - total for g in (5, 10)})
    return dict(scope="无头实走两普通群和两剧情群。容量按逻辑字节计，8,000 群记忆和改地为样本外推，非任意存档上界。",
                sample_sha256=sample_digest, sample_directory=group.relative_to(ROOT).as_posix(),
                config_sha1=stamp["run"]["config_sha1"], lod=lod, installed=installed, sample=sample,
                previous_cache=legacy, visit_default=dict(resident=RESIDENT, staging=STAGING, fixed=fixed),
                memory_bytes=memory, previous_memory_bytes=memory_reference,
                estimated_memory=dict(ordinary_unit=normal_peak, story_unit=story_peak, total=memory_total),
                edits=cases, estimated_planet=scenarios, test_profile_bytes=size(folder / "profile"),
                pressure_limit=first["limit"], preserved_at_eviction=first["preserved_during_eviction"],
                saved_before_restart=first["saved"], payload_files=len(payload),
                payload_sha256=digest,
                probe=first["probe"], field=first["field"], edit_steps=second["edit_steps"],
                plot_tilled=second["plot_tilled"], jumps=first["jumps"], restart=second["jumps"],
                process_seconds=[first["process_seconds"], second["process_seconds"]])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase6", action="store_true", help="在 phase6 下走访并按新游戏包核算容量")
    parser.add_argument("--run", required=True, help="visits-v5 下的全新子目录名")
    parser.add_argument("--memory-run", help="可选，另一次已核验的同版目录名，纳入记忆用量峰值")
    parser.add_argument("--audit-only", action="store_true", help="只核验已完成的两次无头运行")
    parser.add_argument("--godot", type=Path, default=Path("D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe"))
    args = parser.parse_args()
    sample_root = PHASE6 if args.phase6 else PHASE4
    base = sample_root / "visits-v5"
    folder = (base / args.run).resolve()
    require(folder.parent == base.resolve(), "只允许 visits-v5 下的单层测试目录")
    status_seed42()
    if not args.audit_only:
        if os.name == "nt":
            import ctypes
            ctypes.windll.kernel32.SetErrorMode(3)
        cases = fixtures()
        if args.phase6:
            # 重用同一套改地输入，保留测试的原目录约定。绝不写回先前样板。
            target = sample_root / "edit-fixtures"
            target.mkdir(exist_ok=True)
            for name in cases:
                src = PHASE4 / "edit-fixtures" / (name + ".txt")
                dest = target / src.name
                if not dest.exists():
                    dest.write_bytes(src.read_bytes())
                require(dest.read_bytes() == src.read_bytes(), "改地输入样本已变更")
        folder.mkdir(parents=True, exist_ok=False)
        for leg in ("visit", "restart"):
            launch(args.godot, folder, leg)
        status_seed42()
    earlier = (base / args.memory_run).resolve() if args.memory_run else None
    if earlier:
        require(earlier.parent == base.resolve() and earlier != folder, "记忆样本需要另一份独立账单")
    result = account(folder, earlier, sample_root)
    (folder / "visits.json").write_text(json.dumps(result, indent=2, ensure_ascii=False)+"\n", encoding="utf-8")
    print(folder, result["estimated_planet"])


if __name__ == "__main__":
    main()
