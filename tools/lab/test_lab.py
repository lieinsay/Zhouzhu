"""在独立新目录启动、关闭并重启同一个本机服务。需要已登记实岛。"""
import sys
sys.dont_write_bytecode = True
from contextlib import contextmanager
import json
import subprocess
import threading
import time
from urllib.request import Request, urlopen
from urllib.error import HTTPError
import uuid

import lab
import water
from workspace import Workspace

store = water.ROOT / "build" / ("p3-dev-test-" + uuid.uuid4().hex[:10])


@contextmanager
def service():
    with lab.ThreadingHTTPServer(("127.0.0.1", 0), lab.Handler) as http:
        http.lab = Workspace(water, store)
        thread = threading.Thread(target=http.serve_forever)
        thread.start()
        try:
            yield http.server_port
        finally:
            http.shutdown()
            thread.join()
            http.lab.close()


def cli(*args, code=0):
    result = subprocess.run([sys.executable, water.HERE / "lab.py", "--port", str(port), *args],
                            capture_output=True, encoding="utf8", timeout=180)
    print(*args, "exit", result.returncode, flush=True)
    assert result.returncode == code, result.stderr + result.stdout[-1500:]
    return json.loads(result.stdout) if code != 2 else None


def reject(body, status=400, origin=None):
    headers = {"Content-Type": "application/json"}
    if origin:
        headers["Origin"] = origin
    req = Request(f"http://127.0.0.1:{port}/api/jobs", headers=headers, data=json.dumps(body).encode())
    try:
        urlopen(req, timeout=3)
        raise AssertionError("错误请求被接受")
    except HTTPError as e:
        assert e.code == status, e


def verify(r):
    assert r["status"] == "completed" and r["consistent"] is False
    saved, end = r["events"][-2:]
    assert abs(saved["x_m"] + 73726.04) < 1e-6 and abs(saved["z_m"] - 32837.48) < 1e-6
    assert saved["a"]["elapsed_s"] == saved["b"]["elapsed_s"] == .175
    assert abs(saved["a"]["depth_m"] - .06976651) < 1e-8 and saved["consistent"]
    assert end["a"]["elapsed_s"] == end["b"]["elapsed_s"] == 1.175
    assert end["a"]["stock_m3"] == end["b"]["stock_m3"]
    assert abs(end["a"]["depth_m"] - .25408976) < 1e-8
    assert abs(end["b"]["depth_m"] - .15813557) < 1e-8
    assert set(end["differences"]) == {"depth_m", "vx_m_s", "vz_m_s"}
    print(r["id"], end["a"], end["b"], flush=True)


if __name__ == "__main__":
    print(store, flush=True)
    with service() as port:
        assert cli("schema")["actions"]
        reject({"source": "../"})
        reject({"source": "tank", "path": ".."})
        reject({"source": "tank"}, 403, "https://example.com")
        view = cli("new", "tank", "view")
        cli("do", view["id"], "step", code=2)
        tank = cli("new", "tank", "compare")
        uid = tank["id"]
        assert tank["consistent"] and tank["events"][-1]["a"]["injected_m3"] > 1
        before = cli("show", uid)
        assert cli("map", uid)["a"][512][0] == before["events"][-1]["a"]["depth_m"]
        assert cli("show", uid) == before
        cli("do", uid, "reset")
        cli("do", uid, "step")
        updated = cli("do", uid, "inject", "2")
        reject(dict(id=uid, action="inject", value=2, rev=updated["rev"]-1))
        checkpoint = cli("do", uid, "save")
        seq = str(len(checkpoint["events"]))
        filled = cli("do", uid, "advance", "0.25")
        assert filled["events"][-1]["a"]["injected_m3"] > .4
        restored = cli("do", uid, "restore", seq)
        assert restored["elapsed_s"] == checkpoint["elapsed_s"]
        cli("do", uid, "run", "0.25")
        time.sleep(.3)
        paused = cli("do", uid, "pause")
        assert paused["status"] == "paused" and paused["elapsed_s"] > restored["elapsed_s"]
        assert paused["tasks"][-1]["status"] == "paused"
        # 只损坏本次新建的测试输出。错误必须在移交水域前被拒绝。
        (store / uid / f"{seq}.zhws").write_bytes(b"broken")
        cli("do", uid, "restore", seq, code=2)
        assert cli("show", uid) == paused
        src = water.SOURCES["6070-43"]
        src["day"] = 42
        bad = cli("new", "6070-43", code=1)
        print(bad["error"])
        assert not bad["events"] and cli("show", uid) == paused
        src["day"] = 42.5
        r = cli("new", "6070-43", "compare", "--async")
        assert r["status"] == "running" and cli("list")[0]["id"] == r["id"]
        r = cli("show", r["id"])
        deadline = time.monotonic() + 120
        while r["status"] == "running":
            assert time.monotonic() < deadline
            time.sleep(.5)
            r = cli("show", r["id"])
        verify(r)
        saved = cli("do", r["id"], "save")
        for key in ("6070-1", "6068-0", "6068-1", "hydro2"):
            control = cli("new", key, "compare")
            assert control["consistent"] and control["events"][-1]["a"]["injected_m3"] > 1
    with service() as port:
        loaded = cli("show", r["id"])
        assert loaded["readonly"] and loaded["events"] == saved["events"]
        assert cli("map", r["id"])["seq"] == len(saved["events"])
        assert cli("map", r["id"], "5")["b"][512][0] == r["events"][4]["b"]["depth_m"]
        replay = cli("do", r["id"], "replay")
        verify(dict(replay, events=replay["events"][:-1]))
        assert replay["events"][-1]["b"] == saved["events"][-1]["b"]
        fork = cli("do", r["id"], "fork", "5")
        assert fork["elapsed_s"] == .175
        continued = cli("do", fork["id"], "advance", "1")
        assert continued["events"][-1]["a"] == r["events"][-1]["b"]
        assert cli("show", r["id"]) == loaded
    print("OK", store)
