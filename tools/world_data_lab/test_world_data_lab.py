"""世界数据管理本机 HTTP 服务与同协议 CLI 端到端测试（自动清理临时工作区与服务进程）。"""
import json
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer
from urllib.error import HTTPError
from urllib.request import Request, urlopen

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import world_data_lab as lab_mod  # noqa: E402


def find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def raw_req(port: int, method: str, path: str, body=None, extra_headers=None):
    headers = dict(extra_headers or {})
    data = None
    if body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = Request(f"http://127.0.0.1:{port}{path}", data=data, headers=headers, method=method)
    try:
        with urlopen(req, timeout=30) as resp:
            return resp.status, dict(resp.headers), resp.read()
    except HTTPError as err:
        return err.code, dict(err.headers), err.read()


def start_server(store_dir: pathlib.Path, port: int):
    lab = lab_mod.WorldDataLab(store_dir)
    srv = ThreadingHTTPServer(("127.0.0.1", port), lab_mod.make_handler(lab))
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, t


def main():
    tmp_store = pathlib.Path(tempfile.mkdtemp(prefix="zhouzhu_wd_lab_e2e_"))
    port = find_free_port()
    srv = None
    try:
        srv, t = start_server(tmp_store, port)

        # 1. 静态页面与安全响应头
        for path in ("/", "/app.js", "/lab.css", "/api"):
            st, hdrs, raw = raw_req(port, "GET", path)
            assert st == 200 and len(raw) > 0, f"{path} 返回异常: {st}"
            assert hdrs.get("X-Content-Type-Options") == "nosniff"
            assert hdrs.get("Cache-Control") == "no-store"

        # 2. 跨源 Origin 拒绝（403）
        st, _, _ = raw_req(port, "GET", "/api/worlds", extra_headers={"Origin": "https://evil.example"})
        assert st == 403, f"跨源 Origin 应返回 403，实际 {st}"

        # 3. 创建世界 -> 原子事务 -> 推进时间 -> 派生实验
        st, _, raw = raw_req(port, "POST", "/api/worlds", {"slug": "alpha", "name": "阿尔法世界", "seed": 42})
        assert st == 200, raw.decode("utf-8", errors="replace")
        created = json.loads(raw.decode("utf-8"))
        orig_world_id = created["manifest"]["world"]["id"]

        st, _, _ = raw_req(port, "POST", "/api/worlds/alpha/op", {
            "kind": "set_stock",
            "params": {"island": {"group_node": 6068, "island_id": 0}, "item_id": "millet", "delta": 10},
        })
        assert st == 200
        st, _, _ = raw_req(port, "POST", "/api/worlds/alpha/op", {
            "kind": "add_forward_rule",
            "params": {"rule_id": "r1", "hub": {"group_node": 6068, "island_id": 1}, "next_dest": {"group_node": 6068, "island_id": 2}, "item_id": "millet", "keep_amount": 6, "leg_seconds": 86400},
        })
        assert st == 200
        st, _, _ = raw_req(port, "POST", "/api/worlds/alpha/op", {
            "kind": "ship_cargo",
            "params": {"origin": {"group_node": 6068, "island_id": 0}, "dest": {"group_node": 6068, "island_id": 1}, "item_id": "millet", "amount": 10, "leg_seconds": 86400},
        })
        assert st == 200
        st, _, raw = raw_req(port, "POST", "/api/worlds/alpha/advance", {"days": 2})
        assert st == 200
        adv = json.loads(raw.decode("utf-8"))
        assert adv["state"]["island_stocks"]["6068:1"]["millet"] == 6
        assert adv["state"]["island_stocks"]["6068:2"]["millet"] == 4
        orig_digest = adv["logical_digest"]

        st, _, raw = raw_req(port, "POST", "/api/worlds/alpha/fork", {"new_slug": "alpha-exp", "name": "分支实验"})
        assert st == 200
        forked = json.loads(raw.decode("utf-8"))
        assert forked["manifest"]["world"]["is_experiment"] is True
        assert forked["manifest"]["world"]["parent_world_id"] == orig_world_id

        st, _, _ = raw_req(port, "POST", "/api/worlds/alpha-exp/advance", {"days": 30})
        assert st == 200

        # 4. 重启服务后重新查询，原世界保持持久化且未被实验污染
        srv.shutdown()
        srv.server_close()
        srv = None
        srv, t = start_server(tmp_store, port)
        st, _, raw = raw_req(port, "GET", "/api/worlds/alpha")
        assert st == 200
        reloaded = json.loads(raw.decode("utf-8"))
        assert reloaded["logical_digest"] == orig_digest, "重启后或实验修改后原世界摘要不得改变"

        # 5. CLI 同协议查询烟雾
        cli_proc = subprocess.run(
            [sys.executable, str(HERE / "world_data_lab.py"), "--port", str(port), "list"],
            capture_output=True, text=True, encoding="utf-8", timeout=20,
        )
        assert cli_proc.returncode == 0, cli_proc.stderr
        cli_list = json.loads(cli_proc.stdout)
        assert len(cli_list["worlds"]) == 2

        # 6. 四大内置验收接口
        st, _, raw = raw_req(port, "POST", "/api/checks/equivalence", {})
        assert st == 200 and json.loads(raw.decode("utf-8"))["consistent"] is True

        st, _, raw = raw_req(port, "POST", "/api/checks/faults", {})
        faults = json.loads(raw.decode("utf-8"))
        assert st == 200 and faults["all_passed"] is True and faults["passed_count"] == 6

        st, _, raw = raw_req(port, "POST", "/api/checks/module-persistence", {})
        modp = json.loads(raw.decode("utf-8"))
        assert st == 200 and modp["all_passed"] is True and modp["passed_count"] == 6

        st, _, raw = raw_req(port, "POST", "/api/checks/seed42", {})
        seed42 = json.loads(raw.decode("utf-8"))
        assert st == 200 and seed42["ok"] is True

        st, _, raw = raw_req(port, "POST", "/api/checks/migrate-demo", {})
        mig = json.loads(raw.decode("utf-8"))
        assert st == 200 and mig["source_untouched"] is True and len(mig["missing_fields"]) >= 4

        print(json.dumps({
            "ok": True,
            "equivalence": "consistent",
            "faults": f"{faults['passed_count']}/{faults['total_count']}",
            "module_persistence": f"{modp['passed_count']}/{modp['total_count']}",
            "seed42_genesis": seed42["genesis"]["fingerprint"][:20],
            "migration_source_untouched": mig["source_untouched"],
        }, ensure_ascii=False))
    finally:
        if srv is not None:
            srv.shutdown()
            srv.server_close()
        shutil.rmtree(tmp_store, ignore_errors=True)


if __name__ == "__main__":
    main()
