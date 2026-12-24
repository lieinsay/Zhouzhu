"""纯容器液态水独立调试台无头接口、双轨对账、存档生命周期与安全边界回归测试。"""
import sys
sys.dont_write_bytecode = True

from contextlib import contextmanager
import json
import shutil
import subprocess
import threading
import time
from urllib.error import HTTPError
from urllib.request import Request, urlopen
import uuid

import container_water
import lab
import water
from workspace import Workspace

TEN_YEARS_S = container_water.TEN_YEARS_S
FORBIDDEN_WORDS = (
    "流域", "主干流域", "巨湖流域", "全岛", "主干", "巨湖",
    "湖盆", "河段", "漫滩", "冲积漫滩", "漫滩岸坎", "主河漫滩口",
    "暗河", "崖口", "实岛水历", "冲积",
    "村庄", "村子", "淹村", "救村", "房屋", "农田", "庄稼", "聚落",
    "土坝", "石坝", "溃堤",
    "强降雨", "低雨高蒸", "自然序列", "降雨", "天气", "暴雨",
    "⛅", "🌧", "☀", "🌦",
)


def assert_pure_hydrology_text(text, context_label):
    for w in FORBIDDEN_WORDS:
        assert w not in text, f"{context_label} 出现了跨模块禁用词汇: {w}"


def assert_scene_knots(scene, context_label):
    containers = scene.get("containers", [])
    assert len(containers) >= 2, f"{context_label} 容器列表异常为空"
    for c in containers:
        knots = c.get("knots")
        assert isinstance(knots, list) and len(knots) >= 2, f"{context_label} 容器 {c.get('name')} 缺少有效 knots 数组"
        prev_h = None
        for pt in knots:
            assert isinstance(pt, list) and len(pt) == 3, f"{context_label} knots 元素须为 [vol, head, area] 三元组"
            vol, head, area = pt
            assert vol >= 0.0 and area >= 0.0, f"{context_label} knots 体积或面积非法: {pt}"
            if prev_h is not None:
                assert head > prev_h, f"{context_label} knots 标高未严格递增: {knots}"
            prev_h = head


@contextmanager
def service(store_dir, mod=container_water):
    with lab.ThreadingHTTPServer(("127.0.0.1", 0), lab.Handler) as http:
        http.lab = Workspace(mod, store_dir)
        thread = threading.Thread(target=http.serve_forever, daemon=True)
        thread.start()
        try:
            yield http.server_port
        finally:
            http.shutdown()
            thread.join()
            http.lab.close()


def cli(port, *args, code=0):
    cmd = [sys.executable, "-X", "utf8", str(container_water.HERE / "lab.py"), "--port", str(port), *args]
    result = subprocess.run(cmd, capture_output=True, encoding="utf8", timeout=180)
    print("CLI:", *args, "-> exit", result.returncode, flush=True)
    assert result.returncode == code, f"expected {code}, got {result.returncode}\nSTDERR: {result.stderr}\nSTDOUT: {result.stdout[-1500:]}"
    return json.loads(result.stdout) if code != 2 and result.stdout.strip() else None


def http_get_raw(port, path, headers=None):
    req = Request(f"http://127.0.0.1:{port}{path}", headers=headers or {})
    with urlopen(req, timeout=10) as resp:
        return resp.status, dict(resp.headers), resp.read()


def expect_reject(port, body, status=400, headers=None, raw_bytes=None):
    hdrs = {"Content-Type": "application/json"}
    if headers:
        hdrs.update(headers)
    payload = raw_bytes if raw_bytes is not None else json.dumps(body).encode("utf8")
    req = Request(f"http://127.0.0.1:{port}/api/jobs", headers=hdrs, data=payload, method="POST")
    try:
        urlopen(req, timeout=5)
        raise AssertionError(f"非法请求未被拒绝: {body}")
    except HTTPError as e:
        assert e.code == status, f"期望 HTTP {status}，实际 {e.code}: {e.read().decode('utf8', 'replace')}"


def main():
    t0 = time.perf_counter()
    # 0. 验证旧版 water.py 模块导入与 SCHEMA 零回归破坏
    assert water.SCHEMA["module"] == "液态水"
    assert "tank" in water.SOURCES and "inject" in water.ACTIONS
    print("[0] Legacy water.py module & SCHEMA intact.", flush=True)

    store_name = "p3-dev-container-test-" + uuid.uuid4().hex[:10]
    store = container_water.ROOT / "build" / store_name

    try:
        with service(store) as port:
            # 1. 静态资源、CSP 头与纯水文口径检查
            for route in ("/", "/container.css", "/container_3d.js", "/container_2d.js", "/container_app.js"):
                st, hdrs, raw = http_get_raw(port, route)
                assert st == 200 and len(raw) > 200
                csp = hdrs.get("Content-Security-Policy", "")
                assert "default-src 'self'" in csp
                text = raw.decode("utf8")
                assert_pure_hydrology_text(text, f"static asset {route}")
                if route == "/":
                    assert 'style="' not in text and "<style" not in text
                if route.endswith(".js"):
                    assert ".style." not in text and 'style="' not in text and "<style" not in text
            schema = cli(port, "schema")
            assert schema["module"] == "纯容器液态水"
            assert set(schema["sources"]) == {
                "basin-net-stub",
                "basin-net-rigid",
                "pump-loop",
                "stacked-islands",
                "island-6068-1",
            }
            assert_pure_hydrology_text(json.dumps(schema, ensure_ascii=False), "SCHEMA")
            print("[1] Static assets, CSP & pure-hydrology schema verified.", flush=True)

            # 2. 安全边界拒绝测试
            expect_reject(port, {"source": "basin-net-stub"}, status=403, headers={"Origin": "https://evil.example"})
            expect_reject(port, {"source": "../etc/passwd"}, status=400)
            expect_reject(port, {"source": "basin-net-stub", "extra": 1}, status=400)
            expect_reject(port, {}, status=400, raw_bytes=b"{bad json")
            expect_reject(port, {}, status=400, raw_bytes=b'{"a":"' + b"x" * 4200 + b'"}')

            ro = cli(port, "new", "pump-loop", "view")
            assert ro["readonly"] is True
            cli(port, "do", ro["id"], "step", code=2)
            print("[2] Cross-origin, invalid JSON, oversize & readonly rejections verified.", flush=True)

            # 3. 4 个工况完整建实验、推进与标准双轨对账
            # 3A: pump-loop（24h 精细 1s 展开 vs 折叠 + 势能严格单调衰减）
            pump = cli(port, "new", "pump-loop", "compare")
            assert pump["status"] == "completed" and pump["consistent"] is True
            pump_sc = cli(port, "scene", pump["id"])
            assert_pure_hydrology_text(json.dumps(pump_sc, ensure_ascii=False), "pump-loop scene")
            assert_scene_knots(pump_sc, "pump-loop scene")
            assert pump_sc["ledger"]["potential_energy_mj"] < pump_sc["ledger"]["initial_energy_mj"] * 0.5
            assert abs(pump_sc["ledger"]["mass_residual_m3"]) < 1e-6

            # 3B: stacked-islands（上下双岛同一因果组 + 10 年折叠快进与双轨对账）
            stacked = cli(port, "new", "stacked-islands", "edit")
            stacked = cli(port, "do", stacked["id"], "advance", str(TEN_YEARS_S))
            stacked_sc = cli(port, "scene", stacked["id"])
            assert_pure_hydrology_text(json.dumps(stacked_sc, ensure_ascii=False), "stacked-islands scene")
            assert_scene_knots(stacked_sc, "stacked-islands scene")
            assert stacked_sc["component_count"] == 1
            assert stacked_sc["doors"][1]["breached"] is True
            assert any(ev["kind"] == "threshold_up" and ev["target_idx"] == 6 for ev in stacked_sc["events"])
            stacked_cmp = cli(port, "do", stacked["id"], "compare_tracks", '{"horizon":"short"}')
            assert stacked_cmp["consistent"] is True

            # 3C: basin-net-rigid（10 年刚性边界 + 侧向分流，低洼干盆地全程 0 积水 + 完整 10 年双轨一致）
            rigid = cli(port, "new", "basin-net-rigid", "compare")
            assert rigid["status"] == "completed" and rigid["consistent"] is True
            rigid_sc = cli(port, "scene", rigid["id"])
            assert_pure_hydrology_text(json.dumps(rigid_sc, ensure_ascii=False), "basin-net-rigid scene")
            assert_scene_knots(rigid_sc, "basin-net-rigid scene")
            assert rigid_sc["doors"][7]["breached"] is False
            assert rigid_sc["containers"][14]["volume_m3"] == 0.0
            assert not any(ev["kind"] == "threshold_up" and ev["target_idx"] == 14 for ev in rigid_sc["events"])
            print("[3] All presets (pump-loop, stacked-islands, basin-net-rigid) verified.", flush=True)

            # 4. basin-net-stub 运行中途全套人工交互 + 双向倒流观测 + 干预后双轨对账 + 存档/损坏拒绝/恢复
            exp = cli(port, "new", "basin-net-stub", "edit")
            uid = exp["id"]

            # 推进至 121.5 天验证姐妹湖局地通量输入引发双向通道负流量倒流
            exp = cli(port, "do", uid, "advance", str(121.5 * 86400))
            sc_121 = cli(port, "scene", uid)
            assert_pure_hydrology_text(json.dumps(sc_121, ensure_ascii=False), "basin-net-stub scene")
            assert_scene_knots(sc_121, "basin-net-stub scene")
            assert sc_121["doors"][1]["flow_m3s"] < -0.5, "双向通道应测得 b -> a 负值倒流"

            # 过期 rev 冲突拒绝
            expect_reject(port, {"id": uid, "rev": exp["rev"] - 1, "action": "step"}, status=400)

            # 非法门槛（低于基底高程 19.0m）在业务边界拒绝且不污染状态
            bad_sill_job = cli(port, "do", uid, "set_door_sill", '{"door_idx":7,"sill_m":15.0}', code=1)
            assert bad_sill_job["status"] == "failed"

            # 开新建可写实验做全套合法干预 + 双轨对账 + 快照测试
            exp2 = cli(port, "new", "basin-net-stub", "edit")
            uid2 = exp2["id"]
            cli(port, "do", uid2, "advance", str(30 * 86400))
            cli(port, "do", uid2, "bucket_op", '"scoop_20l"')
            cli(port, "do", uid2, "bucket_op", '"cap"')
            cli(port, "do", uid2, "flux_override", '"high_flux_24h"')
            cli(port, "do", uid2, "advance", str(86400))
            cli(port, "do", uid2, "set_door_sill", '{"door_idx":13,"sill_m":24.1}')
            cli(port, "do", uid2, "set_door_conductance", '{"door_idx":13,"conductance":30.0}')
            cli(port, "do", uid2, "set_boundary_stub", '{"door_idx":7,"mode":"rigid"}')
            cli(port, "do", uid2, "flux_override", '"dry_loss_30d"')
            cli(port, "do", uid2, "advance", str(10 * 86400))
            cli(port, "do", uid2, "flux_override", '"source_series"')
            cli(port, "do", uid2, "bucket_op", '"uncap"')
            cli(port, "do", uid2, "bucket_op", '"pour_10l"')
            cli(port, "do", uid2, "bucket_op", '"dump_500l"')
            cli(port, "do", uid2, "inject_container", '{"container_idx":7,"volume_m3":5000.0}')
            # 非法定点持续源汇拒绝校验
            cli(port, "do", uid2, "set_point_source", '{"container_idx":7,"rate_m3s":200000.0}', code=2)
            cli(port, "do", uid2, "set_point_source", '{"container_idx":7}', code=2)
            # 合法定点持续源汇 (+Q 注入 -> 推进 -> -Q 抽取 -> 推进 -> 归零)
            cli(port, "do", uid2, "set_point_source", '{"container_idx":7,"rate_m3s":25.0}')
            cli(port, "do", uid2, "advance", "100")
            ps_sc1 = cli(port, "scene", uid2)
            assert ps_sc1["ledger"]["point_in_m3"] >= 2499.0
            assert abs(ps_sc1["containers"][7]["point_source_m3s"] - 25.0) < 1e-6
            cli(port, "do", uid2, "set_point_source", '{"container_idx":7,"rate_m3s":-15.0}')
            cli(port, "do", uid2, "advance", "100")
            ps_sc2 = cli(port, "scene", uid2)
            assert ps_sc2["ledger"]["point_out_m3"] >= 1499.0
            cli(port, "do", uid2, "set_point_source", '{"container_idx":7,"rate_m3s":0.0}')

            # 连续播放 run & pause
            cli(port, "do", uid2, "run", "3600")
            time.sleep(0.25)
            paused = cli(port, "do", uid2, "pause")
            assert paused["status"] == "paused"

            # 保存完好快照 snap_good（供后续重启 fork 测试）
            snap_good = cli(port, "do", uid2, "save")
            seq_good = len(snap_good["events"])
            t_at_good = snap_good["elapsed_s"]

            # 再推进一段，验证中途全套修改后的双轨对账一致！
            cli(port, "do", uid2, "advance", str(3.0 * 365 * 86400))
            cmp_res = cli(port, "do", uid2, "compare_tracks", '{"horizon":"current"}')
            assert cmp_res["status"] == "completed" and cmp_res["consistent"] is True
            cmp_scene = cli(port, "scene", uid2)
            assert cmp_scene["compare"]["consistent"] is True
            assert cmp_scene["compare"]["event_seq_match"] is True
            print(f"[4] Mid-run interventions compare_tracks PASSED (speedup={cmp_scene['compare']['speedup']:.1f}x, max_diff_ml={cmp_scene['compare']['max_vol_abs_ml']:.3f} mL).", flush=True)

            # 测试恢复至 snap_good
            restored = cli(port, "do", uid2, "restore", str(seq_good))
            assert abs(restored["elapsed_s"] - t_at_good) < 1e-6

            # 再保存一个快照 snap_corrupt，故意篡改损坏字节，验证恢复被拒且不污染实验状态
            snap_corrupt = cli(port, "do", uid2, "save")
            seq_corrupt = len(snap_corrupt["events"])
            cli(port, "do", uid2, "advance", "3600")
            before_bad_restore = cli(port, "show", uid2)
            (store / uid2 / f"{seq_corrupt}.zzcw").write_bytes(b"corrupted-zzcw-bytes")
            cli(port, "do", uid2, "restore", str(seq_corrupt), code=2)
            assert cli(port, "show", uid2) == before_bad_restore

            # 再存一个最终完好快照用于重启后只读查询、fork 与 replay（先恢复回完好帧 seq_good 以消除损坏文件帧后重新线性推进，确保 replay 全程帧完好）
            exp3 = cli(port, "new", "basin-net-stub", "edit")
            uid3 = exp3["id"]
            cli(port, "do", uid3, "advance", str(15 * 86400))
            cli(port, "do", uid3, "flux_override", '"high_flux_24h"')
            cli(port, "do", uid3, "set_door_conductance", '{"door_idx":13,"conductance":32.0}')
            cli(port, "do", uid3, "set_point_source", '{"container_idx":14,"rate_m3s":2.0}')
            cli(port, "do", uid3, "advance", str(2 * 86400))
            sc3_mid = cli(port, "scene", uid3)
            assert sc3_mid["containers"][14]["volume_m3"] > 100.0
            assert sc3_mid["ledger"]["point_in_m3"] > 1e5
            assert abs(sc3_mid["ledger"]["mass_residual_m3"]) < 1e-4
            cli(port, "do", uid3, "set_point_source", '{"container_idx":14,"rate_m3s":-50.0}')
            saved3 = cli(port, "do", uid3, "save")
            seq3 = len(saved3["events"])
            end3 = cli(port, "do", uid3, "advance", str(5 * 86400))
            sc3_end = cli(port, "scene", uid3)
            assert sc3_end["containers"][14]["volume_m3"] == 0.0, "负源汇抽取后干盆地须钳位为 0.0"
            assert abs(sc3_end["ledger"]["mass_residual_m3"]) < 1e-4

        # 5. 重启服务：验证只读重开、存档帧场景读取、fork 分支复制续算与双轨一致、replay 原样重跑一致
        with service(store) as port:
            reopened = cli(port, "show", uid3)
            assert reopened["readonly"] is True
            assert reopened["elapsed_s"] == end3["elapsed_s"]
            cli(port, "do", uid3, "step", code=2)

            snap_scene = cli(port, "scene", uid3, str(seq3))
            assert abs(snap_scene["elapsed_s"] - saved3["elapsed_s"]) < 1e-6

            forked = cli(port, "do", uid3, "fork", str(seq3))
            assert forked["readonly"] is False
            assert abs(forked["elapsed_s"] - saved3["elapsed_s"]) < 1e-6
            forked_cont = cli(port, "do", forked["id"], "advance", str(5 * 86400))
            assert abs(forked_cont["events"][-1]["a"]["stored_m3"] - end3["events"][-1]["a"]["stored_m3"]) < 1e-6
            forked_cmp = cli(port, "do", forked["id"], "compare_tracks", '{"horizon":"current"}')
            assert forked_cmp["consistent"] is True

            replayed = cli(port, "do", uid3, "replay")
            assert replayed["status"] == "completed"
            assert replayed["events"][-1]["a"] == end3["events"][-1]["a"]
            print("[5] Service restart readonly reopen, snapshot scene, fork & replay verified.", flush=True)

            # 6. 外部实测数据源 6068-1（只读纯容器水网）全链路端到端核验
            isl = cli(port, "new", "island-6068-1", "edit")
            isl_id = isl["id"]
            assert "island_sha256" in isl["identity"] and len(isl["identity"]["island_sha256"]) == 4
            isl_sc0 = cli(port, "scene", isl_id)
            assert_pure_hydrology_text(json.dumps(isl_sc0, ensure_ascii=False), "island-6068-1 scene")
            assert_scene_knots(isl_sc0, "island-6068-1 scene")

            assert "basins" not in isl_sc0
            preset_meta = isl_sc0["preset"]
            for leaked_key in ("is_real_island", "rim_direct_area_km2", "weather_note",
                               "default_floodplain_door", "default_floodplain_container"):
                assert leaked_key not in preset_meta, f"preset 仍残留泄露字段 {leaked_key}"
            assert preset_meta["calendar_year_days"] == 336
            assert preset_meta["opening_day"] == 85
            assert abs(preset_meta["opening_seconds"] - 27000.0) < 1e-6
            assert "6068-1" in preset_meta["data_note"] and "149.4" in preset_meta["data_note"]

            assert isl_sc0["component_count"] == 19
            assert len(isl_sc0["components"]) == 19
            assert isl_sc0["components"][0]["label"] == "分组 #1"
            assert isl_sc0["components"][0]["container_count"] == 83

            for c in isl_sc0["containers"]:
                for leaked_ck in ("kind", "basin_id", "is_main_stem", "is_ephemeral"):
                    assert leaked_ck not in c, f"container 仍残留泄露字段 {leaked_ck}"
                assert "x_m" in c and "z_m" in c and "has_segment" in c and "width_m" in c and "wakes_from_dry" in c
                assert c["width_m"] > 0.0

            for d in isl_sc0["doors"]:
                for leaked_dk in ("kind", "basin_id"):
                    assert leaked_dk not in d, f"door 仍残留泄露字段 {leaked_dk}"
                assert "component_id" in d and "is_bypass" in d

            elongated = [c for c in isl_sc0["containers"] if c["has_segment"] is True]
            compact = [c for c in isl_sc0["containers"] if c["has_segment"] is False]
            compact_l = [c for c in compact if c["name"].startswith("L")]
            compact_p = [c for c in compact if c["name"].startswith("P-")]
            assert len(elongated) > 76
            assert all(c["name"].startswith("R") and (c["x0_m"] != c["x1_m"] or c["z0_m"] != c["z1_m"]) for c in elongated)
            assert len(compact) == len(compact_l) + len(compact_p)
            assert len(compact_l) == 30 and len(compact_p) >= 10
            assert all(c["wakes_from_dry"] is True and c["dormant"] is True and c["volume_m3"] == 0.0 for c in compact_p)
            assert any(d["is_bypass"] is True and "⇢" in d["name"] for d in isl_sc0["doors"])

            # 纯通过通用 wakes_from_dry、接触边界门槛余量与上游实时水位差定位休眠干容器 -> 拉低门槛 1.2m 推进 30 天唤醒 -> 存读与双轨对账 -> 10 历年完结
            top_comp_id = isl_sc0["components"][0]["component_id"]
            wake_pair = None
            for c in sorted(compact_p, key=lambda x: (x["component_id"] != top_comp_id, -x["capacity_m3"])):
                inlet = next(
                    (
                        d for d in isl_sc0["doors"]
                        if (d["b"] == c["idx"] or (d["two_way"] and d["a"] == c["idx"]))
                        and (d["default_sill_m"] - d["min_sill_m"]) >= 1.25
                        and (d["sill_m"] - isl_sc0["containers"][d["a"] if d["b"] == c["idx"] else d["b"]]["head_m"]) <= 0.95
                    ),
                    None,
                )
                if inlet is not None:
                    wake_pair = (inlet["idx"], c["idx"])
                    break
            assert wake_pair is not None, "未找到具有 >=1.25m 门槛下调空间且紧邻上游水位的休眠干容器样本"
            fp_door_idx, fp_cont_idx = wake_pair

            orig_fp_sill = isl_sc0["doors"][fp_door_idx]["default_sill_m"]
            lowered_fp_sill = max(isl_sc0["doors"][fp_door_idx]["min_sill_m"], orig_fp_sill - 1.2)
            cli(port, "do", isl_id, "set_door_sill", json.dumps({"door_idx": fp_door_idx, "sill_m": lowered_fp_sill}))
            cli(port, "do", isl_id, "advance", str(30 * 86400))

            isl_sc30 = cli(port, "scene", isl_id)
            assert_pure_hydrology_text(json.dumps(isl_sc30, ensure_ascii=False), "island-6068-1 30d scene")
            assert len(isl_sc30["trace"]) <= 48
            assert isl_sc30["containers"][fp_cont_idx]["volume_m3"] > 1000.0
            assert any(ev["kind"] == "threshold_up" and ev["target_idx"] == fp_cont_idx for ev in isl_sc30["events"])

            # 恢复默认门槛、存档 ZZCW、推进再回退验证存读事务一致
            cli(port, "do", isl_id, "set_door_sill", json.dumps({"door_idx": fp_door_idx, "sill_m": orig_fp_sill}))
            isl_snap = cli(port, "do", isl_id, "save")
            isl_snap_seq = len(isl_snap["events"])
            cli(port, "do", isl_id, "advance", str(5 * 86400))
            isl_restored = cli(port, "do", isl_id, "restore", str(isl_snap_seq))
            assert abs(isl_restored["elapsed_s"] - 30 * 86400) < 1e-6

            # 包含人工拉低与恢复门槛动作的双轨对账
            isl_cmp = cli(port, "do", isl_id, "compare_tracks", '{"horizon":"auto"}')
            assert isl_cmp["status"] == "completed" and isl_cmp["consistent"] is True
            isl_cmp_sc = cli(port, "scene", isl_id)
            assert isl_cmp_sc["compare"]["consistent"] is True
            assert isl_cmp_sc["compare"]["event_seq_match"] is True

            # 折叠快进跑完剩余 10 历年（共 3360 天），核验干容器排干归零与全域质量守恒
            rem_10y_s = (10 * 336 - 30) * 86400
            isl_10y = cli(port, "do", isl_id, "advance", str(rem_10y_s))
            assert isl_10y["status"] == "completed"
            assert abs(isl_10y["elapsed_s"] - 10 * 336 * 86400) < 1e-6
            isl_sc10y = cli(port, "scene", isl_id)
            assert abs(isl_sc10y["ledger"]["mass_residual_m3"]) < 1.0
            assert isl_sc10y["containers"][fp_cont_idx]["volume_m3"] == 0.0
            print(
                f"[6] External 6068-1 pure-container E2E verified (speedup={isl_cmp_sc['compare']['speedup']:.1f}x, "
                f"10y_mass_res={isl_sc10y['ledger']['mass_residual_m3']:.2e} m3).",
                flush=True,
            )

            # 7. 纯容器增删改拆合（改形状/改渗透率 / 旁侧新建盲端 & 跨组桥接 / 新增边界 / 一拆二 & 二合一合并 / 归档移除）+ ZZCW v3 存读 & 双轨对账
            dyn = cli(port, "new", "basin-net-stub", "edit")
            dyn_id = dyn["id"]
            cli(port, "do", dyn_id, "advance", str(10 * 86400))
            sc_dyn0 = cli(port, "scene", dyn_id)
            comps_before = sc_dyn0["component_count"]
            v7_before = sc_dyn0["containers"][7]["volume_m3"]
            h7_before = sc_dyn0["containers"][7]["head_m"]
            total_rain_before = sum(c["rain_area_m2"] for c in sc_dyn0["containers"])

            # 抬高底高 -> 水位抬高且水量守恒；下调底高 -> 水位降低；扩大容积 -> 水位降低；改底面渗透率
            cli(port, "do", dyn_id, "reshape_container", '{"container_idx":7,"mode":"fill_shallow","amount":1.0}')
            sc_fill = cli(port, "scene", dyn_id)
            assert abs(sc_fill["containers"][7]["volume_m3"] - v7_before) < 1e-6
            assert sc_fill["containers"][7]["head_m"] > h7_before + 0.5
            cli(port, "do", dyn_id, "reshape_container", '{"container_idx":7,"mode":"deepen","amount":1.5}')
            cli(port, "do", dyn_id, "reshape_container", '{"container_idx":7,"mode":"widen","amount":1.5}')
            cli(port, "do", dyn_id, "reshape_container", '{"container_idx":14,"mode":"set_seep_rate","amount":0.00001}')
            sc_seep = cli(port, "scene", dyn_id)
            assert abs(sc_seep["containers"][14]["seep_rate_ms"] - 1e-5) < 1e-12

            # 一拆二拆分容器 7 -> 新增容器 19 与拆分门
            cli(port, "do", dyn_id, "split_container", '{"container_idx":7,"split_ratio":0.5,"sill_offset_m":0.5,"conductance":10.0}')
            sc_split = cli(port, "scene", dyn_id)
            assert len(sc_split["containers"]) == 20
            doors_after_split = len(sc_split["doors"])
            assert sc_split["topology_mutated"] is True
            assert abs((sc_split["containers"][7]["volume_m3"] + sc_split["containers"][19]["volume_m3"]) - v7_before) < 1e-6

            # 旁侧新建盲端容器 20（second_target_idx=-2，验证仅增加 1 道门且绝不接 OUT）
            sill_dead = max(sc_split["containers"][7]["bed_m"], sc_split["containers"][7]["head_m"] - 0.5)
            cli(port, "do", dyn_id, "add_adjacent_container", json.dumps({
                "anchor_idx": 7, "sill_m": sill_dead, "bed_offset_m": -0.5,
                "conductance": 12.0, "two_way": True, "second_target_idx": -2,
                "rain_area_shift_m2": 100.0
            }))
            sc_dead = cli(port, "scene", dyn_id)
            assert len(sc_dead["containers"]) == 21
            assert len(sc_dead["doors"]) == doors_after_split + 1, "盲端旁侧容器仅应新增 1 道接触边界"
            assert sc_dead["doors"][-1]["a"] == 7 and sc_dead["doors"][-1]["b"] == 20 and sc_dead["doors"][-1]["two_way"] is True
            assert sc_dead["doors"][-1]["b"] != -1

            # 旁侧新建桥接容器 21（7 <-> 21 <-> 17），验证独立分组自动合并且受水面积总和守恒
            total_rain_pre_bridge = sum(c["rain_area_m2"] for c in sc_dead["containers"])
            cli(port, "do", dyn_id, "add_adjacent_container", json.dumps({
                "anchor_idx": 7, "sill_m": sill_dead, "bed_offset_m": -0.5,
                "conductance": 12.0, "two_way": True, "second_target_idx": 17,
                "rain_area_shift_m2": 50.0
            }))
            sc_br = cli(port, "scene", dyn_id)
            assert len(sc_br["containers"]) == 22
            assert sc_br["component_count"] == comps_before - 1, f"桥接后连通分组应合并: {comps_before} -> {sc_br['component_count']}"
            total_rain_post_bridge = sum(c["rain_area_m2"] for c in sc_br["containers"])
            assert abs(total_rain_post_bridge - total_rain_pre_bridge) < 1e-6, "受水面积划拨必须守恒"

            # 在两个已有容器之间直接新增边界（20 <-> 21）
            sill_d = max(sc_br["containers"][20]["bed_m"], sc_br["containers"][21]["bed_m"])
            doors_before_add = len(sc_br["doors"])
            cli(port, "do", dyn_id, "add_door", json.dumps({
                "a_idx": 20, "b_idx": 21, "sill_m": sill_d, "conductance": 8.0, "two_way": True
            }))
            sc_ad = cli(port, "scene", dyn_id)
            assert len(sc_ad["doors"]) == doors_before_add + 1

            # 二合一合并 19 -> 7，验证水量精确相加且 19 已归档
            v7_pre_m = sc_ad["containers"][7]["volume_m3"]
            v19_pre_m = sc_ad["containers"][19]["volume_m3"]
            cli(port, "do", dyn_id, "merge_containers", '{"keep_idx":7,"from_idx":19}')
            sc_mg = cli(port, "scene", dyn_id)
            assert sc_mg["containers"][19]["retired"] is True
            assert abs(sc_mg["containers"][7]["volume_m3"] - (v7_pre_m + v19_pre_m)) < 1e-6

            # 归档已干的 14 号容器必须成功
            assert sc_mg["containers"][14]["volume_m3"] == 0.0
            cli(port, "do", dyn_id, "retire_container", '{"container_idx":14,"drain_target_idx":-1}')
            sc_ret = cli(port, "scene", dyn_id)
            assert sc_ret["containers"][14]["retired"] is True

            # 有水容器 20 指定残水去向 7 后归档必须成功且守恒
            cli(port, "do", dyn_id, "inject_container", '{"container_idx":20,"volume_m3":25.0}')
            sc_pre_ret20 = cli(port, "scene", dyn_id)
            v7_pre_r = sc_pre_ret20["containers"][7]["volume_m3"]
            v20_pre_r = sc_pre_ret20["containers"][20]["volume_m3"]
            cli(port, "do", dyn_id, "retire_container", '{"container_idx":20,"drain_target_idx":7}')
            sc_ret20 = cli(port, "scene", dyn_id)
            assert sc_ret20["containers"][20]["retired"] is True
            assert abs(sc_ret20["containers"][7]["volume_m3"] - (v7_pre_r + v20_pre_r)) < 1e-6

            # 保存 ZZCW v3 快照 -> 推进 1 天 -> 恢复 -> 再推进 1 天 -> 执行双轨对账
            snap_dyn = cli(port, "do", dyn_id, "save")
            snap_dyn_seq = len(snap_dyn["events"])
            t_dyn_snap = snap_dyn["elapsed_s"]
            cli(port, "do", dyn_id, "advance", "86400")
            rest_dyn = cli(port, "do", dyn_id, "restore", str(snap_dyn_seq))
            assert abs(rest_dyn["elapsed_s"] - t_dyn_snap) < 1e-6
            cli(port, "do", dyn_id, "advance", "86400")
            cmp_dyn = cli(port, "do", dyn_id, "compare_tracks", '{"horizon":"current"}')
            assert cmp_dyn["status"] == "completed" and cmp_dyn["consistent"] is True

            # 有水且未指定去向时归档必须拒绝（放在实验末尾，因工作进程拒绝后 lab 会将其冻结为只读供排查）
            cli(port, "do", dyn_id, "retire_container", '{"container_idx":7,"drain_target_idx":-1}', code=1)

            # 外部实测数据 6068-1 动态旁侧新建容器（盲端）+ 一拆二 + ZZCW v3 几何持久化 + 3 天双轨对账验收
            isl_d = cli(port, "new", "island-6068-1", "edit")
            isl_d_id = isl_d["id"]
            isl_d0 = cli(port, "scene", isl_d_id)
            reach_idx = next(c["idx"] for c in isl_d0["containers"] if c["has_segment"] and not c["dormant"] and c["volume_m3"] > 100.0)
            rc_c = isl_d0["containers"][reach_idx]
            cli(port, "do", isl_d_id, "add_adjacent_container", json.dumps({
                "anchor_idx": reach_idx, "sill_m": max(rc_c["bed_m"], rc_c["head_m"] - 0.3),
                "bed_offset_m": -0.5, "conductance": 10.0, "two_way": True, "second_target_idx": -2
            }))
            cli(port, "do", isl_d_id, "split_container", json.dumps({"container_idx": reach_idx, "split_ratio": 0.5, "sill_offset_m": 0.5, "conductance": 10.0}))
            isl_d_mid = cli(port, "scene", isl_d_id)
            assert "x_m" in isl_d_mid["containers"][181] and "z_m" in isl_d_mid["containers"][181]
            x181_saved = isl_d_mid["containers"][181]["x_m"]
            z181_saved = isl_d_mid["containers"][181]["z_m"]
            isl_d_snap = cli(port, "do", isl_d_id, "save")
            isl_d_snap_seq = len(isl_d_snap["events"])
            cli(port, "do", isl_d_id, "advance", str(3 * 86400))
            cli(port, "do", isl_d_id, "restore", str(isl_d_snap_seq))
            isl_d_rest = cli(port, "scene", isl_d_id)
            assert abs(isl_d_rest["containers"][181]["x_m"] - x181_saved) < 1e-6
            assert abs(isl_d_rest["containers"][181]["z_m"] - z181_saved) < 1e-6
            cli(port, "do", isl_d_id, "advance", str(3 * 86400))
            isl_d_cmp = cli(port, "do", isl_d_id, "compare_tracks", '{"horizon":"current"}')
            assert isl_d_cmp["status"] == "completed" and isl_d_cmp["consistent"] is True
            isl_d_sc = cli(port, "scene", isl_d_id)
            assert len(isl_d_sc["containers"]) == 183 and isl_d_sc["topology_mutated"] is True
            print("[7] Pure container mutations (reshape/seep/split/adjacent/door/merge/retire+drain/ZZCWv3/6068-1) verified!", flush=True)

        print(f"ALL CONTAINER LAB TESTS PASSED in {time.perf_counter() - t0:.2f}s!", flush=True)
    finally:
        shutil.rmtree(store, ignore_errors=True)


if __name__ == "__main__":
    main()
