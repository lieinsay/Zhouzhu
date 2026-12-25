"""历史水系统问题全量回归测试（H1–H12，经真实 lab HTTP/CLI + C++ worker 端到端核验）。"""
import sys
sys.dont_write_bytecode = True

from contextlib import contextmanager
import json
import math
import shutil
import subprocess
import threading
import time
from urllib.error import HTTPError
from urllib.request import Request, urlopen
import uuid

import container_water
import lab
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


def assert_pure_text(text, label):
    for w in FORBIDDEN_WORDS:
        assert w not in text, f"{label} 含跨模块禁用词: {w}"


def assert_single_ledger(scene, init_stored_m3, tol_m3=1e-2, label=""):
    lg = scene["ledger"]
    lhs = (
        lg["stored_m3"]
        + lg["evap_out_m3"]
        + lg["deep_seep_out_m3"]
        + lg["point_out_m3"]
        + lg["island_export_m3"]
    )
    rhs = (
        init_stored_m3
        + lg["rain_in_m3"]
        + lg["external_in_m3"]
        + lg["point_in_m3"]
    )
    diff = abs(lhs - rhs)
    assert diff <= tol_m3, f"{label} 单账本不闭合: lhs={lhs:.6f} rhs={rhs:.6f} diff={diff:.6e}"
    assert abs(lg["mass_residual_m3"]) <= tol_m3, f"{label} mass_residual_m3 超限: {lg['mass_residual_m3']}"


@contextmanager
def service(store_dir):
    with lab.ThreadingHTTPServer(("127.0.0.1", 0), lab.Handler) as http:
        http.lab = Workspace(container_water, store_dir)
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
    res = subprocess.run(cmd, capture_output=True, encoding="utf8", timeout=180)
    assert res.returncode == code, (
        f"CLI {args} expected {code}, got {res.returncode}\n"
        f"STDERR: {res.stderr}\nSTDOUT: {res.stdout[-1200:]}"
    )
    return json.loads(res.stdout) if code != 2 and res.stdout.strip() else None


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
        assert e.code == status, f"期望 HTTP {status}, 实际 {e.code}"


def main():
    t0 = time.perf_counter()
    store = container_water.ROOT / "build" / ("p3-dev-hist-" + uuid.uuid4().hex[:10])
    passed = []
    try:
        with service(store) as port:
            # H1: 开局稳态与防首帧坍塌/假警报
            j1 = cli(port, "new", "basin-net-stub", "edit")
            sc1_0 = cli(port, "scene", j1["id"])
            init1 = sc1_0["ledger"]["stored_m3"]
            assert all(c["volume_m3"] >= 0.0 for c in sc1_0["containers"])
            assert all(not d["breached"] for d in sc1_0["doors"])
            assert_single_ledger(sc1_0, init1, 1e-9, "H1-init")
            for dt in ("1", "60", "3600"):
                cli(port, "do", j1["id"], "advance", dt)
                sc_step = cli(port, "scene", j1["id"])
                assert all(c["volume_m3"] >= 0.0 for c in sc_step["containers"])
                assert all(not d["breached"] for d in sc_step["doors"])
                assert_single_ledger(sc_step, init1, 1e-5, f"H1-stub-{dt}s")
            isl = cli(port, "new", "island-6068-1", "edit")
            isl_id = isl["id"]
            isl0 = cli(port, "scene", isl_id)
            init_isl = isl0["ledger"]["stored_m3"]
            assert isl0["component_count"] == 19 and len(isl0["containers"]) == 181
            assert all(c["volume_m3"] >= 0.0 and len(c["knots"]) >= 2 for c in isl0["containers"])
            cli(port, "do", isl_id, "advance", "60")
            isl_60 = cli(port, "scene", isl_id)
            assert_single_ledger(isl_60, init_isl, 1e-4, "H1-6068-60s")
            passed.append("H1")
            print("[H1] Opening stability & zero false alarms PASS", flush=True)

            # H2: 折叠/展开/存档/恢复/分叉/重演 全等价（回归旧 6070-43 折展不一致）
            j2 = cli(port, "new", "basin-net-stub", "edit")
            cli(port, "do", j2["id"], "advance", str(120 * 86400))
            s2 = cli(port, "do", j2["id"], "save")
            seq2 = len(s2["events"])
            t2 = s2["elapsed_s"]
            cli(port, "do", j2["id"], "advance", str(30 * 86400))
            end2 = cli(port, "do", j2["id"], "restore", str(seq2))
            assert abs(end2["elapsed_s"] - t2) < 1e-6
            cli(port, "do", j2["id"], "advance", str(30 * 86400))
            cmp2 = cli(port, "do", j2["id"], "compare_tracks", '{"horizon":"current"}')
            assert cmp2["consistent"] is True
            fk2 = cli(port, "do", j2["id"], "fork", str(seq2))
            fk2_end = cli(port, "do", fk2["id"], "advance", str(30 * 86400))
            sc_j2 = cli(port, "scene", j2["id"])
            sc_fk2 = cli(port, "scene", fk2["id"])
            assert abs(sc_j2["ledger"]["stored_m3"] - sc_fk2["ledger"]["stored_m3"]) < 1e-6
            rp2 = cli(port, "do", j2["id"], "replay")
            assert rp2["status"] == "completed"
            sc_rp2 = cli(port, "scene", rp2["id"])
            assert abs(sc_rp2["ledger"]["stored_m3"] - sc_j2["ledger"]["stored_m3"]) < 1e-6
            passed.append("H2")
            print("[H2] Fold/unfold/save/restore/fork/replay equivalence PASS", flush=True)

            # H3: 悬崖瀑布 10.1s 在途延迟 & 关闸不瞬间落地
            j3 = cli(port, "new", "basin-net-stub", "edit")
            sc3_0 = cli(port, "scene", j3["id"])
            init3 = sc3_0["ledger"]["stored_m3"]
            t_close = (365.0 + 200.0) * 86400.0
            cli(port, "do", j3["id"], "advance", str(t_close))
            sc3_at = cli(port, "scene", j3["id"])
            assert sc3_at["ledger"]["inflight_m3"] > 0.1, "关闸时刻须有在途瀑布水"
            cli(port, "do", j3["id"], "advance", "5")
            sc3_5 = cli(port, "scene", j3["id"])
            assert sc3_5["ledger"]["inflight_m3"] > 0.05, "关闸后 +5s 仍有空中在途水"
            cli(port, "do", j3["id"], "advance", "6")
            sc3_11 = cli(port, "scene", j3["id"])
            assert sc3_11["ledger"]["inflight_m3"] == 0.0, "关闸后 +11s 在途水须全部落地归零"
            assert_single_ledger(sc3_11, init3, 1e-2, "H3-waterfall")
            passed.append("H3")
            print("[H3] Waterfall 10.1s inflight delay & gate-close landing PASS", flush=True)

            # H4: -Q 负源汇钳位、干槽直通与湿/干容器归档守卫
            j4 = cli(port, "new", "basin-net-stub", "edit")
            init4 = cli(port, "scene", j4["id"])["ledger"]["stored_m3"]
            cli(port, "do", j4["id"], "set_point_source", '{"container_idx":14,"rate_m3s":2.0}')
            cli(port, "do", j4["id"], "advance", "200")
            sc4_in = cli(port, "scene", j4["id"])
            # 容器 14 有底面下渗（1.2e-5 m/s），200s 注入 400 m3 后约余 ~370 m3，下渗进入容器 13
            assert sc4_in["containers"][14]["volume_m3"] > 350.0
            assert sc4_in["ledger"]["point_in_m3"] >= 399.9
            cli(port, "do", j4["id"], "set_point_source", '{"container_idx":14,"rate_m3s":-50.0}')
            cli(port, "do", j4["id"], "advance", "60")
            sc4_dry = cli(port, "scene", j4["id"])
            assert sc4_dry["containers"][14]["volume_m3"] == 0.0, "-Q 抽取后须钳位为 0"
            assert_single_ledger(sc4_dry, init4, 1e-4, "H4-clamp-zero")
            # 干容器继续带负源汇 + 降雨推进（干槽直通），不负不死锁
            cli(port, "do", j4["id"], "flux_override", '"high_flux_24h"')
            cli(port, "do", j4["id"], "advance", "3600")
            sc4_pass = cli(port, "scene", j4["id"])
            assert sc4_pass["containers"][14]["volume_m3"] == 0.0
            assert_single_ledger(sc4_pass, init4, 1e-3, "H4-dry-passthrough")
            cli(port, "do", j4["id"], "set_point_source", '{"container_idx":14,"rate_m3s":0.0}')
            cli(port, "do", j4["id"], "retire_container", '{"container_idx":14,"drain_target_idx":-1}')
            assert cli(port, "scene", j4["id"])["containers"][14]["retired"] is True
            # 湿容器无残水去向拒绝归档且不污染原状态
            before_ret_fail = cli(port, "scene", j4["id"])["containers"][7]["volume_m3"]
            cli(port, "do", j4["id"], "retire_container", '{"container_idx":7,"drain_target_idx":-1}', code=1)
            after_ret_fail = cli(port, "scene", j4["id"])["containers"][7]["volume_m3"]
            assert after_ret_fail == before_ret_fail
            passed.append("H4")
            print("[H4] Negative sink clamp, dry pass-through & retire guards PASS", flush=True)

            # H5: 独立连通分组隔离（改一个分组绝不扰动其余分组）
            isl_a = cli(port, "new", "island-6068-1", "edit")
            isl_b = cli(port, "new", "island-6068-1", "edit")
            ia0 = cli(port, "scene", isl_a["id"])
            top_comp = ia0["components"][0]["component_id"]
            other_comp = ia0["components"][1]["component_id"]
            # 只给 top_comp 的一个容器注水 10000 m³
            target_c = next(c["idx"] for c in ia0["containers"] if c["component_id"] == top_comp)
            cli(port, "do", isl_b["id"], "inject_container", json.dumps({"container_idx": target_c, "volume_m3": 10000.0}))
            cli(port, "do", isl_a["id"], "advance", "86400")
            cli(port, "do", isl_b["id"], "advance", "86400")
            sa = cli(port, "scene", isl_a["id"])
            sb = cli(port, "scene", isl_b["id"])
            for ca, cb in zip(sa["containers"], sb["containers"]):
                if ca["component_id"] != top_comp:
                    assert ca["volume_m3"] == cb["volume_m3"], f"跨分组泄漏: {ca['name']}"
            assert any(cb["component_id"] == other_comp for cb in sb["containers"])
            passed.append("H5")
            print("[H5] Connected component isolation across 19 groups PASS", flush=True)

            # H6: 上下双浮空岛 500m 瀑布级联
            st = cli(port, "new", "stacked-islands", "edit")
            st0 = cli(port, "scene", st["id"])
            init_st = st0["ledger"]["stored_m3"]
            assert st0["component_count"] == 1
            cli(port, "do", st["id"], "advance", str(TEN_YEARS_S))
            st_end = cli(port, "scene", st["id"])
            assert st_end["doors"][1]["breached"] is True
            assert any(ev["kind"] == "threshold_up" and ev["target_idx"] == 6 for ev in st_end["events"])
            assert_single_ledger(st_end, init_st, 1e-1, "H6-stacked-10y")
            st_cmp = cli(port, "do", st["id"], "compare_tracks", '{"horizon":"short"}')
            assert st_cmp["consistent"] is True
            passed.append("H6")
            print("[H6] Stacked-islands 500m waterfall cascade PASS", flush=True)

            # H7: 多源单账本防重复计账 B1 & 受水面积划拨守恒
            j7 = cli(port, "new", "basin-net-stub", "edit")
            sc7_0 = cli(port, "scene", j7["id"])
            init7 = sc7_0["ledger"]["stored_m3"]
            rain_area_0 = sum(c["rain_area_m2"] for c in sc7_0["containers"])
            cli(port, "do", j7["id"], "flux_override", '"high_flux_24h"')
            cli(port, "do", j7["id"], "set_point_source", '{"container_idx":7,"rate_m3s":12.5}')
            cli(port, "do", j7["id"], "inject_container", '{"container_idx":7,"volume_m3":3000.0}')
            sill7 = max(sc7_0["containers"][7]["bed_m"], sc7_0["containers"][7]["head_m"] - 0.3)
            cli(port, "do", j7["id"], "add_adjacent_container", json.dumps({
                "anchor_idx": 7, "sill_m": sill7, "bed_offset_m": -0.5,
                "conductance": 10.0, "two_way": True, "second_target_idx": -2,
                "rain_area_shift_m2": 250.0,
            }))
            cli(port, "do", j7["id"], "advance", "3600")
            sc7_1 = cli(port, "scene", j7["id"])
            rain_area_1 = sum(c["rain_area_m2"] for c in sc7_1["containers"])
            assert abs(rain_area_1 - rain_area_0) < 1e-6, "受水面积划拨须守恒"
            assert sc7_1["ledger"]["rain_in_m3"] > 0.0
            assert sc7_1["ledger"]["point_in_m3"] >= 44999.0
            assert sc7_1["ledger"]["external_in_m3"] == 3000.0
            assert_single_ledger(sc7_1, init7, 1e-3, "H7-multi-source-single-ledger")
            passed.append("H7")
            print("[H7] Multi-source single-ledger B1 & rain area shift conservation PASS", flush=True)

            # H8: 动态改容器长链 C01–C12 + 6068-1 ZZCW v3 几何持久化
            j8 = cli(port, "new", "basin-net-stub", "edit")
            cli(port, "do", j8["id"], "advance", str(5 * 86400))
            sc8_0 = cli(port, "scene", j8["id"])
            v7 = sc8_0["containers"][7]["volume_m3"]
            cli(port, "do", j8["id"], "reshape_container", '{"container_idx":7,"mode":"fill_shallow","amount":0.8}')
            cli(port, "do", j8["id"], "reshape_container", '{"container_idx":7,"mode":"deepen","amount":1.2}')
            cli(port, "do", j8["id"], "reshape_container", '{"container_idx":7,"mode":"widen","amount":1.3}')
            cli(port, "do", j8["id"], "reshape_container", '{"container_idx":14,"mode":"set_seep_rate","amount":0.00002}')
            cli(port, "do", j8["id"], "split_container", '{"container_idx":7,"split_ratio":0.5,"sill_offset_m":0.4,"conductance":10.0}')
            sc8_s = cli(port, "scene", j8["id"])
            assert abs((sc8_s["containers"][7]["volume_m3"] + sc8_s["containers"][19]["volume_m3"]) - v7) < 1e-6
            sill8 = max(sc8_s["containers"][7]["bed_m"], sc8_s["containers"][7]["head_m"] - 0.3)
            cli(port, "do", j8["id"], "add_adjacent_container", json.dumps({
                "anchor_idx": 7, "sill_m": sill8, "bed_offset_m": -0.5,
                "conductance": 12.0, "two_way": True, "second_target_idx": 17,
            }))
            cli(port, "do", j8["id"], "add_door", json.dumps({
                "a_idx": 19, "b_idx": 20, "sill_m": sill8, "conductance": 6.0, "two_way": True,
            }))
            cli(port, "do", j8["id"], "merge_containers", '{"keep_idx":7,"from_idx":19}')
            cli(port, "do", j8["id"], "retire_container", '{"container_idx":14,"drain_target_idx":-1}')
            sn8 = cli(port, "do", j8["id"], "save")
            cli(port, "do", j8["id"], "advance", "86400")
            cli(port, "do", j8["id"], "restore", str(len(sn8["events"])))
            cli(port, "do", j8["id"], "advance", "86400")
            cmp8 = cli(port, "do", j8["id"], "compare_tracks", '{"horizon":"current"}')
            assert cmp8["consistent"] is True

            # 6068-1 几何持久化验证
            j8i = cli(port, "new", "island-6068-1", "edit")
            s8i0 = cli(port, "scene", j8i["id"])
            ridx = next(c["idx"] for c in s8i0["containers"] if c["has_segment"] and not c["dormant"] and c["volume_m3"] > 100.0)
            rc = s8i0["containers"][ridx]
            cli(port, "do", j8i["id"], "add_adjacent_container", json.dumps({
                "anchor_idx": ridx, "sill_m": max(rc["bed_m"], rc["head_m"] - 0.3),
                "bed_offset_m": -0.5, "conductance": 10.0, "two_way": True, "second_target_idx": -2,
            }))
            s8im = cli(port, "scene", j8i["id"])
            gx, gz = s8im["containers"][181]["x_m"], s8im["containers"][181]["z_m"]
            sn8i = cli(port, "do", j8i["id"], "save")
            cli(port, "do", j8i["id"], "advance", "3600")
            cli(port, "do", j8i["id"], "restore", str(len(sn8i["events"])))
            s8ir = cli(port, "scene", j8i["id"])
            assert abs(s8ir["containers"][181]["x_m"] - gx) < 1e-6 and abs(s8ir["containers"][181]["z_m"] - gz) < 1e-6
            passed.append("H8")
            print("[H8] Dynamic mutations C01-C12 & ZZCW v3 geometry persistence PASS", flush=True)

            # H9: step/advance/run+pause 零越界 & 10y 守恒
            j9 = cli(port, "new", "basin-net-rigid", "edit")
            init9 = cli(port, "scene", j9["id"])["ledger"]["stored_m3"]
            t_prev = 0.0
            for cmd_a, val_a in (("step", "1.0"), ("advance", "300"), ("step", "5.0")):
                res9 = cli(port, "do", j9["id"], cmd_a, val_a)
                assert res9["elapsed_s"] > t_prev
                t_prev = res9["elapsed_s"]
            cli(port, "do", j9["id"], "run", "3600")
            time.sleep(0.25)
            p9 = cli(port, "do", j9["id"], "pause")
            assert p9["status"] == "paused" and p9["elapsed_s"] >= t_prev
            rem9 = TEN_YEARS_S - p9["elapsed_s"]
            cli(port, "do", j9["id"], "advance", str(rem9))
            sc9 = cli(port, "scene", j9["id"])
            assert abs(sc9["elapsed_s"] - TEN_YEARS_S) < 1e-6
            assert_single_ledger(sc9, init9, 1e-1, "H9-rigid-10y")
            passed.append("H9")
            print("[H9] step/advance/run+pause zero overshoot & 10y conservation PASS", flush=True)

            # H10: 封闭容器 200d 零蒸发 + 10L/500L 湿膜门槛 + pump-loop 势能单调耗散
            # 注：basin-net-stub 内置时间表已含 10d cap / 10d+1s scoop_20l / 210d uncap / 220d pour_10l
            j10 = cli(port, "new", "basin-net-stub", "edit")
            cli(port, "do", j10["id"], "advance", str(209.5 * 86400))
            sc10_b = cli(port, "scene", j10["id"])
            assert abs(sc10_b["containers"][15]["volume_m3"] - 0.020) < 1e-12, "盖盖水桶 199.5 天须零蒸发"
            cli(port, "do", j10["id"], "advance", str(10.5 * 86400 + 60.0))
            assert cli(port, "scene", j10["id"])["containers"][18]["volume_m3"] == 0.0, "10L 不应越过 50L 湿膜门槛"
            cli(port, "do", j10["id"], "bucket_op", '"dump_500l"')
            cli(port, "do", j10["id"], "advance", "300")
            assert any(ev["kind"] == "threshold_up" and ev["target_idx"] == 18 for ev in cli(port, "scene", j10["id"])["events"])
            cli(port, "do", j10["id"], "advance", str(10 * 86400))
            assert cli(port, "scene", j10["id"])["containers"][18]["volume_m3"] == 0.0, "干坡 500L 退干后须重回 0 积水休眠"

            pl = cli(port, "new", "pump-loop", "compare")
            assert pl["consistent"] is True
            pl_sc = cli(port, "scene", pl["id"])
            assert pl_sc["ledger"]["potential_energy_mj"] < pl_sc["ledger"]["initial_energy_mj"] * 0.5
            passed.append("H10")
            print("[H10] Bucket 200d zero-evap, 10L/500L threshold & pump-loop dissipation PASS", flush=True)

            # H11: 真实 6068-1 漫滩唤醒 -> 退水干透回休眠
            j11 = cli(port, "new", "island-6068-1", "edit")
            s11_0 = cli(port, "scene", j11["id"])
            init11 = s11_0["ledger"]["stored_m3"]
            top_c = s11_0["components"][0]["component_id"]
            compact_p = [c for c in s11_0["containers"] if not c["has_segment"] and c["name"].startswith("P-")]
            wake_pair = None
            for c in sorted(compact_p, key=lambda x: (x["component_id"] != top_c, -x["capacity_m3"])):
                inlet = next(
                    (
                        d for d in s11_0["doors"]
                        if (d["b"] == c["idx"] or (d["two_way"] and d["a"] == c["idx"]))
                        and (d["default_sill_m"] - d["min_sill_m"]) >= 1.25
                        and (d["sill_m"] - s11_0["containers"][d["a"] if d["b"] == c["idx"] else d["b"]]["head_m"]) <= 0.95
                    ),
                    None,
                )
                if inlet is not None:
                    wake_pair = (inlet["idx"], c["idx"])
                    break
            assert wake_pair is not None
            fp_d, fp_c = wake_pair
            orig_sill = s11_0["doors"][fp_d]["default_sill_m"]
            low_sill = max(s11_0["doors"][fp_d]["min_sill_m"], orig_sill - 1.2)
            cli(port, "do", j11["id"], "set_door_sill", json.dumps({"door_idx": fp_d, "sill_m": low_sill}))
            cli(port, "do", j11["id"], "advance", str(30 * 86400))
            s11_30 = cli(port, "scene", j11["id"])
            assert s11_30["containers"][fp_c]["volume_m3"] > 1000.0
            assert any(ev["kind"] == "threshold_up" and ev["target_idx"] == fp_c for ev in s11_30["events"])
            cli(port, "do", j11["id"], "set_door_sill", json.dumps({"door_idx": fp_d, "sill_m": orig_sill}))
            cli(port, "do", j11["id"], "advance", str((10 * 336 - 30) * 86400))
            s11_end = cli(port, "scene", j11["id"])
            assert s11_end["containers"][fp_c]["volume_m3"] == 0.0
            assert_single_ledger(s11_end, init11, 1.0, "H11-6068-10y")
            passed.append("H11")
            print("[H11] 6068-1 dry basin wake -> dry reclaim & 10y conservation PASS", flush=True)

            # H12: 安全边界、CRC 损坏拒绝、CSP、零业务污染词
            for route in ("/", "/container.css", "/container_3d.js", "/container_2d.js", "/container_app.js"):
                st_code, hdrs, raw = http_get_raw(port, route)
                assert st_code == 200 and "default-src 'self'" in hdrs.get("Content-Security-Policy", "")
                txt = raw.decode("utf8")
                assert_pure_text(txt, f"H12 asset {route}")
                if route == "/":
                    assert 'style="' not in txt and "<style" not in txt
                if route.endswith(".js"):
                    assert ".style." not in txt and 'style="' not in txt and "<style" not in txt
            assert_pure_text(json.dumps(cli(port, "schema"), ensure_ascii=False), "H12 schema")
            expect_reject(port, {"source": "basin-net-stub"}, status=403, headers={"Origin": "https://evil.example"})
            expect_reject(port, {}, status=400, raw_bytes=b"{invalid")
            expect_reject(port, {}, status=400, raw_bytes=b'{"a":"' + b"x" * 4200 + b'"}')
            j12 = cli(port, "new", "basin-net-stub", "edit")
            expect_reject(port, {"id": j12["id"], "rev": j12["rev"] + 99, "action": "step"}, status=400)
            sn12 = cli(port, "do", j12["id"], "save")
            seq12 = len(sn12["events"])
            cli(port, "do", j12["id"], "advance", "60")
            before12 = cli(port, "show", j12["id"])
            (store / j12["id"] / f"{seq12}.zzcw").write_bytes(b"bad-crc-corrupt")
            cli(port, "do", j12["id"], "restore", str(seq12), code=2)
            assert cli(port, "show", j12["id"]) == before12
            passed.append("H12")
            print("[H12] Security, CRC corruption rejection, CSP & zero business words PASS", flush=True)

        assert len(passed) == 12
        print(f"\nALL 12 HISTORICAL WATER ISSUE TESTS (H1-H12) PASSED in {time.perf_counter() - t0:.2f}s!", flush=True)
    finally:
        shutil.rmtree(store, ignore_errors=True)


if __name__ == "__main__":
    main()
