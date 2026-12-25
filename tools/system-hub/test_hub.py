"""无头验收，只在临时端口与新建的工作区内启动三个真实服务。"""
import sys
sys.dont_write_bytecode = True

from contextlib import contextmanager
import http.client
import json
from pathlib import Path
import shutil
import socket
import tempfile
import threading
import unittest
from unittest.mock import patch
import uuid

from hub import Handler, Hub, Server
from services import HOST, ROOT, HERE, available, catalog, local_json, running_count


def free_port(taken):
    while True:
        with socket.socket() as sock:
            sock.bind((HOST, 0))
            port = sock.getsockname()[1]
        if port not in taken:
            taken.add(port)
            return port


@contextmanager
def isolated_hub():
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build, prefix="hub-test-") as folder, Server((HOST, 0), Handler) as server:
        scratch = Path(folder)
        taken = {server.server_port}
        stores = []
        for path in (HERE / "services").glob("*.json"):
            if path.stem not in ("nature", "water", "world-data"):
                continue
            data = json.loads(path.read_text(encoding="utf8"))
            data["port"] = free_port(taken)
            if path.stem == "nature":
                data["command"] += ["--root", str(scratch / "nature")]
            else:
                dest = build / ("p3-dev-hub-" + uuid.uuid4().hex)
                dest.mkdir()
                stores.append(dest)
                data["command"] += ["--store", dest.name]
            (scratch / path.name).write_text(json.dumps(data), encoding="utf8")
        server.hub = Hub(server.server_port, scratch, scratch / "logs")
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, scratch
        finally:
            server.shutdown()
            thread.join(3)
            server.hub.close()
            for dest in stores:
                if dest.resolve().parent == build.resolve() and dest.name.startswith("p3-dev-hub-"):
                    shutil.rmtree(dest)


class HubTests(unittest.TestCase):
    def test_registration(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            sample = dict(name="新系统", description="无需修改前端", port=4198,
                          command=["node", "tools/nature/server.mjs", "--port", "{port}"],
                          probe=["/api", "service", "example"])
            for key, changes in [("a", {}), ("b", {}), ("c", {"port": "4199"}),
                                 ("d", {"command": ["cmd", "{port}"]}),
                                 ("e", {"probe": ["http://example.org", "id", "ex"]})]:
                (folder / (key + ".json")).write_text(json.dumps(sample | changes), encoding="utf8")
            entries, errors = catalog(folder, 4191)
            self.assertEqual([e.id for e in entries], ["a"])
            self.assertEqual(len(errors), 4)
            self.assertEqual(entries[0].program()[-1], "4198")
            self.assertEqual(catalog(folder, 4198)[0], [])

    def test_jobs(self):
        self.assertEqual(running_count({"jobs": [{"status": "running"}], "activity": [{}]}), 2)
        self.assertEqual(running_count([{"status": "running", "readonly": True}, {"status": "ready"}]), 0)
        self.assertIsNone(running_count({}))

    def test_reload(self):
        with isolated_hub() as (server, scratch):
            hub = server.hub
            svc = hub.services["water"]
            def reload_catalog():
                return hub.run({"action": "reload", "ids": []})

            new = scratch / "example.json"
            data = json.loads((scratch / "water.json").read_text(encoding="utf8"))
            new.write_text(json.dumps(data), encoding="utf8")
            self.assertFalse(reload_catalog()["ok"])
            self.assertNotIn("example", hub.services)
            ports = {server.server_port} | {s.spec.port for s in hub.services.values()}
            data.update(port=free_port(ports), name="新增系统")
            new.write_text(json.dumps(data), encoding="utf8")
            self.assertTrue(reload_catalog()["ok"])
            self.assertEqual(hub.services["example"].spec.name, "新增系统")
            self.assertIs(hub.services["water"], svc)
            with patch.object(svc, "child", object()):
                (scratch / "water.json").write_text(json.dumps(dict(data, port=svc.spec.port)), encoding="utf8")
                self.assertFalse(reload_catalog()["ok"])
                self.assertIs(hub.services["water"], svc)

    def test_http_boundary(self):
        with isolated_hub() as (server, scratch):
            port = server.server_port

            def request(route, data=None, **headers):
                conn = http.client.HTTPConnection(HOST, port, timeout=4)
                try:
                    conn.request("POST" if data else "GET", route, data,
                                 {"Content-Type": "application/json", **headers})
                    return conn.getresponse().status
                finally:
                    conn.close()

            self.assertEqual(request("/api", Host="other"), 403)
            self.assertEqual(request("/api/control", "{}", Origin="https://example.org"), 403)
            self.assertEqual(request("/api/control", '{"action":"start","ids":["water","bad"]}'), 400)
            self.assertEqual(request("/api/control", '{"action":"start","ids":["water"],"command":"x"}'), 400)
            self.assertEqual(request("/api/control", "[]" * 5000), 400)
            self.assertEqual(request("/api/logs/../water"), 404)
            self.assertEqual(request("/services/water.json"), 404)
            self.assertFalse(any(s.child for s in server.hub.services.values()))

    def test_foreign_port(self):
        with isolated_hub() as (server, scratch):
            svc = server.hub.services["water"]
            with socket.socket() as sock:
                sock.bind((HOST, svc.spec.port))
                sock.listen()
                self.assertEqual(svc.snapshot()["state"], "conflict")
                self.assertFalse(svc.execute("start")["ok"])
                self.assertIsNone(svc.child)
                self.assertTrue(svc.execute("stop")["ok"])
                self.assertGreaterEqual(sock.fileno(), 0)

    def test_three_real_services(self):
        with isolated_hub() as (server, scratch):
            port = server.server_port
            ids = ["nature", "water", "world-data"]

            def run(action, keys=ids):
                result = local_json(port, "/api/control", {"action": action, "ids": keys}, timeout=35)
                self.assertTrue(result["ok"], result)
                return result

            def rows():
                return {s["id"]: s for s in local_json(port, "/api", timeout=8)["services"]}

            self.assertEqual({s["state"] for s in rows().values()}, {"stopped"})
            run("start")
            first = rows()
            self.assertEqual(len(first), 3)
            for s in first.values():
                self.assertEqual(s["state"], "running", s)
                conn = http.client.HTTPConnection(HOST, s["port"], timeout=4)
                try:
                    conn.request("GET", "/")
                    response = conn.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertIn(b"<html", response.read().lower())
                finally:
                    conn.close()
            run("start")
            self.assertEqual([s["pid"] for s in first.values()], [s["pid"] for s in rows().values()])
            self.assertIn("127.0.0.1", local_json(port, "/api/logs/water")["text"])
            other = Hub(port, scratch, scratch / "other")
            try:
                self.assertEqual({s["state"] for s in other.status()["services"]}, {"external"})
                for op in ("start", "restart", "stop"):
                    other.run({"action": op, "ids": ids})
                self.assertFalse(any(s.child for s in other.services.values()))
                self.assertEqual({s["state"] for s in rows().values()}, {"running"})
            finally:
                other.close()
            with patch("services.probe", return_value=("", 1)):
                self.assertFalse(server.hub.services["water"].execute("stop")["ok"])
            run("restart", ["water"])
            current = rows()
            self.assertNotEqual(current["water"]["pid"], first["water"]["pid"])
            self.assertEqual(current["nature"]["pid"], first["nature"]["pid"])
            run("stop", ["nature", "world-data"])
            self.assertEqual(rows()["water"]["state"], "running")
            self.assertTrue(run("quit", [])["closing"])
            self.assertTrue(all(not svc.child for svc in server.hub.services.values()))
            for s in first.values():
                self.assertTrue(available(s["port"]), s)


if __name__ == "__main__":
    unittest.main(verbosity=2)
