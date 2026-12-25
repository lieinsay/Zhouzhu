"""方案 A 端到端验收：本机只读实时观察、零干扰逐比特等价、安全红线、真实 world_data 存档只读查看与一键抓现场。"""
import sys
sys.dont_write_bytecode = True

import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import threading
import time
from urllib.error import HTTPError
from urllib.request import Request, urlopen

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BRIDGE = ROOT / "cmake-build-debug" / "zhouzhu_container_live_bridge.exe"
LAB_PY = HERE / "lab.py"


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def tree_hashes(folder: Path) -> dict[str, str]:
    out = {}
    for p in sorted(folder.rglob("*")):
        if p.is_file():
            h = hashlib.sha256(p.read_bytes()).hexdigest()
            out[str(p.relative_to(folder))] = h
    return out


def http_raw_get(port: int, path: str, headers: dict | None = None, method: str = "GET"):
    req = Request(f"http://127.0.0.1:{port}{path}", headers=headers or {}, method=method)
    try:
        with urlopen(req, timeout=5) as resp:
            return resp.status, json.loads(resp.read().decode("utf8"))
    except HTTPError as exc:
        raw = exc.read().decode("utf8", errors="replace")
        try:
            data = json.loads(raw)
        except json.JSONDecodeError:
            data = {"raw": raw}
        return exc.code, data


def wait_http_ok(port: int, path: str, timeout_s: float = 15.0):
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            st, data = http_raw_get(port, path)
            if st == 200:
                return data
        except OSError:
            pass
        time.sleep(0.1)
    raise TimeoutError(f"等待 127.0.0.1:{port}{path} 超时")


def main():
    assert BRIDGE.is_file(), f"缺少 {BRIDGE}，请先构建 zhouzhu_container_live_bridge"
    t0 = time.monotonic()
    tmp = Path(tempfile.mkdtemp(prefix="zz_live_obs_"))
    procs = []
    try:
        # 1. 零干扰逐比特等价 + 不唤醒休眠岛
        port_polled = free_port()
        port_quiet = free_port()
        dump_polled = tmp / "polled.json"
        dump_quiet = tmp / "quiet.json"

        p_polled = subprocess.Popen(
            [str(BRIDGE), "serve-demo", "--port", str(port_polled), "--preset", "basin-net-stub",
             "--rate", "18000", "--max-sim-s", "43200", "--dump-final", str(dump_polled)],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf8"
        )
        p_quiet = subprocess.Popen(
            [str(BRIDGE), "serve-demo", "--port", str(port_quiet), "--preset", "basin-net-stub",
             "--rate", "18000", "--max-sim-s", "43200", "--dump-final", str(dump_quiet)],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf8"
        )
        procs.extend([p_polled, p_quiet])

        # 高频轮询进程 A（status + scene + snapshot），进程 B 全程零请求
        polled_count = 0
        dormant_modes = set()
        while p_polled.poll() is None:
            try:
                st, sdata = http_raw_get(port_polled, "/api/live/status")
                if st == 200:
                    polled_count += 1
                    for ds in sdata.get("dormant_scopes", []):
                        for fs in ds.get("fold_summary", []):
                            dormant_modes.add(fs.get("mode"))
                    http_raw_get(port_polled, "/api/live/scene")
                    http_raw_get(port_polled, "/api/live/snapshot")
            except OSError:
                pass
            time.sleep(0.05)

        assert p_polled.wait(timeout=10) == 0, f"polled 失败: {p_polled.stderr.read()}"
        assert p_quiet.wait(timeout=15) == 0, f"quiet 失败: {p_quiet.stderr.read()}"
        assert polled_count >= 5, f"轮询次数过少: {polled_count}"
        assert dormant_modes == {"dormant"}, f"休眠岛被意外唤醒: {dormant_modes}"

        d_polled = json.loads(dump_polled.read_text(encoding="utf8"))
        d_quiet = json.loads(dump_quiet.read_text(encoding="utf8"))
        assert d_polled["t_s"] == d_quiet["t_s"]
        assert d_polled["events"] == d_quiet["events"]
        assert d_polled["dormant_t_s"] == 0 and d_polled["dormant_stored"] == 0
        max_diff = max(abs(a - b) for a, b in zip(d_polled["volumes"], d_quiet["volumes"]))
        assert max_diff == 0.0, f"开关监控导致偏差: {max_diff}"
        print(f"[1] Zero-interference bit-exact PASS (polls={polled_count}, max_diff={max_diff}, dormant=PASS)")

        # 2. 持续运行实况口 + 安全红线 + 真实存档生成
        live_port = free_port()
        lab_port = free_port()
        wd_root = tmp / "worlds"
        sample_world = wd_root / "obs-sample"
        seed = subprocess.run(
            [str(BRIDGE), "seed-sample-world", "--world-dir", str(sample_world), "--preset", "basin-net-stub"],
            cwd=ROOT, capture_output=True, text=True, encoding="utf8", check=True
        )
        assert json.loads(seed.stdout.strip())["ok"] is True
        hashes_before = tree_hashes(sample_world)

        p_live = subprocess.Popen(
            [str(BRIDGE), "serve-demo", "--port", str(live_port), "--preset", "basin-net-stub", "--rate", "1200"],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf8"
        )
        procs.append(p_live)
        wait_http_ok(live_port, "/api/live/status")

        # 安全红线：POST -> 405，错误 Host -> 403
        st_post, _ = http_raw_get(live_port, "/api/live/status", method="POST")
        assert st_post == 405, f"POST 应被拒绝 405，实得 {st_post}"
        with socket.create_connection(("127.0.0.1", live_port), timeout=3) as sock:
            sock.sendall(b"GET /api/live/status HTTP/1.1\r\nHost: evil.example\r\nConnection: close\r\n\r\n")
            raw_resp = sock.recv(4096).decode("utf8", errors="replace")
        assert "403 Forbidden" in raw_resp, f"伪造 Host 应返回 403，实得: {raw_resp[:120]}"
        print("[2] Live observer security (GET-only 405, Host 403) PASS")

        # 3. 启动临时 lab.py 验证只读观察与一键抓现场
        env = dict(os.environ, ZHOUZHU_WORLD_DATA_DIR=str(wd_root))
        store_name = "p3-dev-live-obs-test"
        store_dir = ROOT / "build" / store_name
        p_lab = subprocess.Popen(
            [sys.executable, str(LAB_PY), "--mode", "container", "--port", str(lab_port), "serve", "--store", store_name],
            cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf8"
        )
        procs.append(p_lab)
        wait_http_ok(lab_port, "/api")

        st, lstat = http_raw_get(lab_port, f"/api/observe/live/status?port={live_port}")
        assert st == 200 and lstat["connected"] is True
        active_scope = lstat["active_scopes"][0]["scope_id"]
        st, lscene = http_raw_get(lab_port, f"/api/observe/live/scene?port={live_port}&scope={active_scope}")
        assert st == 200 and lscene["observation"]["mode"] == "live" and lscene["observation"]["readonly"] is True
        assert len(lscene["containers"]) == 19 and len(lscene["fold_summary"]) >= 1

        # 一键抓取实时现场为离线实验并推进
        cap_req = Request(
            f"http://127.0.0.1:{lab_port}/api/observe/capture",
            headers={"Content-Type": "application/json"},
            data=json.dumps({"kind": "live", "port": live_port, "scope": active_scope}).encode("utf8"),
            method="POST",
        )
        with urlopen(cap_req, timeout=15) as resp:
            assert resp.status == 202
            cap_job = json.loads(resp.read().decode("utf8"))
        deadline = time.monotonic() + 30
        while cap_job["status"] == "running":
            assert time.monotonic() < deadline, "抓取实验超时"
            time.sleep(0.15)
            _, cap_job = http_raw_get(lab_port, f"/api/jobs/{cap_job['id']}")
        assert cap_job["status"] == "completed", f"抓取实验失败: {cap_job.get('error')}"
        _, cap_scene = http_raw_get(lab_port, f"/api/jobs/{cap_job['id']}/map")
        assert cap_scene["elapsed_s"] > 0 and len(cap_scene["containers"]) == 19
        # 验证抓下来的副本可以独立推进
        adv_req = Request(
            f"http://127.0.0.1:{lab_port}/api/jobs",
            headers={"Content-Type": "application/json"},
            data=json.dumps({"id": cap_job["id"], "rev": cap_job["rev"], "action": "advance", "value": 3600}).encode("utf8"),
            method="POST",
        )
        with urlopen(adv_req, timeout=15) as resp:
            adv_job = json.loads(resp.read().decode("utf8"))
        while adv_job["status"] == "running":
            time.sleep(0.15)
            _, adv_job = http_raw_get(lab_port, f"/api/jobs/{adv_job['id']}")
        assert adv_job["status"] == "completed"
        print(f"[3] Live observe & capture-to-experiment PASS (captured t={cap_scene['elapsed_s']:.1f}s)")

        # 4. 真实 world_data 存档只读观察 + 抓副本不改原档
        st, arc_list = http_raw_get(lab_port, "/api/observe/archives")
        assert st == 200
        arcs = [a for a in arc_list["archives"] if a["slug"] == "obs-sample"]
        assert len(arcs) == 1 and len(arcs[0]["records"]) == 2
        st, arc_act = http_raw_get(lab_port, "/api/observe/archive/scene?world=obs-sample&scope=island/6068/1")
        assert st == 200 and arc_act["observation"]["mode"] == "archive" and arc_act["observation"]["dormant_clean"] is False, (st, arc_act)
        st, arc_dorm = http_raw_get(lab_port, "/api/observe/archive/scene?world=obs-sample&scope=island/6068/99")
        assert st == 200 and arc_dorm["observation"]["mode"] == "archive" and arc_dorm["observation"]["dormant_clean"] is True, (st, arc_dorm)
        # 路径穿越防护
        st_bad, _ = http_raw_get(lab_port, "/api/observe/archive/scene?world=../evil&scope=island/6068/1")
        assert st_bad == 400

        cap_arc_req = Request(
            f"http://127.0.0.1:{lab_port}/api/observe/capture",
            headers={"Content-Type": "application/json"},
            data=json.dumps({"kind": "archive", "world": "obs-sample", "scope": "island/6068/1"}).encode("utf8"),
            method="POST",
        )
        with urlopen(cap_arc_req, timeout=15) as resp:
            cap_arc = json.loads(resp.read().decode("utf8"))
        while cap_arc["status"] == "running":
            time.sleep(0.15)
            _, cap_arc = http_raw_get(lab_port, f"/api/jobs/{cap_arc['id']}")
        assert cap_arc["status"] == "completed"

        hashes_after = tree_hashes(sample_world)
        assert hashes_before == hashes_after, "只读存档观察与抓现场绝不得改动原存档！"
        print("[4] Archive read-only observe, dormant clean, path traversal guard & SHA-256 unchanged PASS")

        print(f"ALL LIVE OBSERVATION TESTS PASSED in {time.monotonic() - t0:.2f}s!")
    finally:
        for p in procs:
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
        shutil.rmtree(tmp, ignore_errors=True)
        store_dir = ROOT / "build" / "p3-dev-live-obs-test"
        if store_dir.exists():
            shutil.rmtree(store_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
