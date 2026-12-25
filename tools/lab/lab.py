"""本机 HTTP 入口与同协议命令行客户端。"""
import sys
sys.dont_write_bytecode = True

import argparse
import json
import re
import socket
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit
from urllib.request import Request, urlopen
from urllib.error import HTTPError

import container_water
import water
from workspace import Workspace

FILES = {"/": ("index.html", "text/html"), "/app.js": ("app.js", "text/javascript"),
         "/lab.css": ("lab.css", "text/css")}


class Handler(BaseHTTPRequestHandler):
    timeout = 8

    def log_message(self, *args):
        pass

    def send(self, data, status=200, mime="application/json"):
        if not isinstance(data, bytes):
            data = json.dumps(data, ensure_ascii=False, allow_nan=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'; base-uri 'none'")
        self.end_headers()
        self.wfile.write(data)

    def handle_request(self):
        host = f"127.0.0.1:{self.server.server_port}"
        if self.headers.get("Host") != host or self.headers.get("Origin", "http://" + host) != "http://" + host:
            return self.send({"error": "仅允许本机同源"}, 403)
        lab = self.server.lab
        try:
            parsed = urlsplit(self.path)
            path = parsed.path
            qs = parse_qs(parsed.query)
            if self.command == "POST":
                size = int(self.headers.get("Content-Length", "0"))
                if (self.headers.get_content_type() != "application/json"
                        or not 0 < size <= 4096 or self.headers.get("Transfer-Encoding")):
                    return self.send({"error": "只接受 JSON，最多 4096 字节"}, 400)
                if path == "/api/jobs":
                    body = json.loads(self.rfile.read(size).decode("utf8"))
                    if isinstance(body, dict) and "source" in body and hasattr(lab.module, "refresh_samples"):
                        lab.module.refresh_samples()
                    return self.send(lab.submit(body), 202)
                if path == "/api/observe/capture" and hasattr(lab.module, "capture_live_snapshot"):
                    body = json.loads(self.rfile.read(size).decode("utf8"))
                    if not isinstance(body, dict):
                        return self.send({"error": "抓取参数须为 JSON 对象"}, 400)
                    kind = body.get("kind")
                    if kind == "live":
                        port = body.get("port", lab.module.DEFAULT_LIVE_PORT)
                        scope = body.get("scope")
                        pid, tmp_path, sha, label = lab.module.capture_live_snapshot(port, scope)
                    elif kind == "archive":
                        pid, tmp_path, sha, label = lab.module.capture_archive_snapshot(
                            body.get("world"), body.get("scope"))
                    else:
                        return self.send({"error": "抓取来源 kind 仅支持 live 或 archive"}, 400)
                    try:
                        return self.send(lab.import_external(pid, tmp_path, sha, label), 202)
                    finally:
                        tmp_path.unlink(missing_ok=True)
                return self.send({"error": "未知路径"}, 404)
            files = getattr(lab.module, "FILES", FILES)
            here = getattr(lab.module, "HERE", water.HERE)
            if path in files:
                file, mime = files[path]
                return self.send((here / file).read_bytes(), mime=mime)
            if path == "/api":
                if hasattr(lab.module, "refresh_samples"):
                    lab.module.refresh_samples()
                routes = {
                    "GET /api/jobs": "实验与任务摘要", "GET /api/jobs/{id}": "操作、输入身份与结果",
                    "GET /api/jobs/{id}/map": "最近发布的空间/场景探针（同 /scene）",
                    "GET /api/jobs/{id}/map/{seq}": "存档帧空间/场景探针（同 /scene/{seq}）",
                    "POST /api/jobs": [{"source": next(iter(lab.module.SOURCES)), "mode": "compare"},
                                       {"id": "实验 ID", "rev": 1, "action": "advance", "value": 10}],
                }
                if hasattr(lab.module, "observe_live_status"):
                    routes.update({
                        "GET /api/observe/live/status": "探测运行中进程本机只读实况口（默认 4194）",
                        "GET /api/observe/live/scene": "只读获取实时作用域场景 JSON（可选 ?port=&scope=）",
                        "GET /api/observe/archives": "只读列出真实 world_data 存档及其液态水作用域",
                        "GET /api/observe/archive/scene": "只读打开存档作用域场景 JSON（?world=&scope=）",
                        "POST /api/observe/capture": "一键抓取实时现场或存档作用域为独立离线实验",
                    })
                return self.send(dict(**lab.module.SCHEMA, routes=routes,
                    modes={"view": "只读开局", "edit": "可写副本", "compare": "新副本并运行双轨对照"},
                    errors="400 参数、只读或版本冲突；404 未登记；运行失败见 status=failed 和 error"))
            if path == "/api/observe/live/status" and hasattr(lab.module, "observe_live_status"):
                port = qs.get("port", [lab.module.DEFAULT_LIVE_PORT])[0]
                return self.send(lab.module.observe_live_status(port))
            if path == "/api/observe/live/scene" and hasattr(lab.module, "observe_live_scene"):
                port = qs.get("port", [lab.module.DEFAULT_LIVE_PORT])[0]
                scope = qs.get("scope", [None])[0]
                return self.send(lab.module.observe_live_scene(port, scope))
            if path == "/api/observe/archives" and hasattr(lab.module, "observe_archives"):
                return self.send(lab.module.observe_archives())
            if path == "/api/observe/archive/scene" and hasattr(lab.module, "observe_archive_scene"):
                world = qs.get("world", [""])[0]
                scope = qs.get("scope", [""])[0]
                return self.send(lab.module.observe_archive_scene(world, scope))
            if path == "/api/jobs":
                return self.send(lab.listing())
            match = re.fullmatch(r"/api/jobs/([0-9a-f]{32})(/(?:map|scene)(?:/([1-9][0-9]{0,3}))?)?", path)
            if match:
                return self.send(lab.get(match[1], bool(match[2]), int(match[3]) if match[3] else None))
            return self.send({"error": "未知路径"}, 404)
        except KeyError:
            self.send({"error": "未找到实验"}, 404)
        except (ValueError, OverflowError, RecursionError) as exc:
            self.send({"error": str(exc)}, 400)
        except OSError as exc:
            self.send({"error": str(exc)}, 500)

    do_GET = do_POST = handle_request


class ExclusiveHTTPServer(ThreadingHTTPServer):
    allow_reuse_address = False

    def server_bind(self):
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        super().server_bind()


def serve(port, store, mode="container"):
    if not re.fullmatch("p3-dev-[a-z0-9-]{1,64}", store):
        raise ValueError("目录名限 p3-dev- 后接小写字母、数字和连字符")
    mod = water if mode == "legacy" else container_water
    exe = mod.resolve_exe() if hasattr(mod, "resolve_exe") else mod.EXE
    if not exe.is_file():
        target = "zhouzhu_water_lab_worker" if mode == "legacy" else "zhouzhu_container_water_lab_worker"
        raise ValueError(f"请先构建 {target}")
    try:
        server = ExclusiveHTTPServer(("127.0.0.1", port), Handler)
    except OSError as exc:
        raise ValueError(f"端口 {port} 已被占用（可能有旧调试台未关闭），请先关闭旧服务或改用 --port {port + 1} 启动（{exc}）") from exc
    with server:
        server.lab = Workspace(mod, mod.ROOT / "build" / store)
        print(f"http://127.0.0.1:{server.server_port}/  build/{store}  [{mode}]", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            server.lab.close()


def main():
    parser = argparse.ArgumentParser(description="州渚 · 本机调试台")
    parser.add_argument("--port", type=int, default=4193)
    parser.add_argument("--mode", choices=["container", "legacy"], default=None,
                        help="服务模式：默认 container（纯容器液态水台），legacy 切回旧版 P3 液态水台")
    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("serve").add_argument("--store", default=None)
    sub.add_parser("schema")
    sub.add_parser("list")
    for name in ("show", "map", "scene"):
        sub.add_parser(name).add_argument("id")
    for name in ("map", "scene"):
        sub.choices[name].add_argument("seq", type=int, nargs="?")
    new = sub.add_parser("new")
    new.add_argument("source")
    new.add_argument("mode", choices=["edit", "view", "compare"], default="edit", nargs="?")
    do = sub.add_parser("do")
    do.add_argument("id")
    all_actions = sorted(set(container_water.ACTIONS) | set(water.ACTIONS))
    do.add_argument("action", choices=all_actions)
    do.add_argument("value", nargs="?", type=json.loads)
    for p in (new, do):
        p.add_argument("--async", dest="background", action="store_true")
    a = parser.parse_args()
    if a.cmd == "serve":
        srv_mode = a.mode or "container"
        default_store = "p3-dev-lab" if srv_mode == "legacy" else "p3-dev-container-lab"
        return serve(a.port, a.store or default_store, srv_mode)

    def call(path, body=None):
        req = Request(f"http://127.0.0.1:{a.port}/api" + path, headers={"Content-Type": "application/json"},
                      data=None if body is None else json.dumps(body, allow_nan=False).encode())
        with urlopen(req, timeout=15) as response:
            return json.load(response)

    if a.cmd in ("schema", "list"):
        result = call("" if a.cmd == "schema" else "/jobs")
    elif a.cmd in ("show", "map", "scene"):
        path = "/jobs/" + a.id
        if a.cmd in ("map", "scene"):
            path += "/map" + (f"/{a.seq}" if a.seq is not None else "")
        result = call(path)
    else:
        if a.cmd == "new":
            body = dict(source=a.source, mode=a.mode)
        else:
            rev = call("/jobs/" + a.id)["rev"]
            body = dict(id=a.id, rev=rev, action=a.action, value=a.value)
        result = call("/jobs", body)
        deadline = time.monotonic() + 300
        while not a.background and body.get("action") != "run" and result["status"] == "running":
            if time.monotonic() > deadline:
                raise TimeoutError("等待超时，任务仍可查询 " + result["id"])
            time.sleep(.2)
            result = call("/jobs/" + result["id"])
    print(json.dumps(result, ensure_ascii=False, indent=2))
    if isinstance(result, dict) and result.get("status") == "failed":
        return 1


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf8")
    sys.stderr.reconfigure(encoding="utf8")
    try:
        sys.exit(main())
    except HTTPError as e:
        print(e.read().decode(), file=sys.stderr)
        sys.exit(2)
    except (OSError, ValueError) as e:
        print(e, file=sys.stderr)
        sys.exit(2)
