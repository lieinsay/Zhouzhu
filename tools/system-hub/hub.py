"""州渚系统管理台。网页和命令行共用本机接口。"""
import sys
sys.dont_write_bytecode = True

import argparse
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import socket
import subprocess
import threading
import time
import webbrowser

from services import HERE, HIDDEN, HOST, NETWORK_ERRORS, ROOT, Service, available, catalog, local_json

DEFAULT_PORT = 4191
IDENTITY = "zhouzhu.system-hub.v1"
LOGS = ROOT / "build/system-hub"
FILES = {"/": ("index.html", "text/html"), "/app.js": ("app.js", "text/javascript"),
         "/style.css": ("style.css", "text/css"), "/islands.svg": ("islands.svg", "image/svg+xml"),
         "/mark.svg": ("mark.svg", "image/svg+xml")}
ACTIONS = ("start", "stop", "restart")


class Hub:
    def __init__(self, port, folder=HERE / "services", logs=LOGS):
        self.folder, self.port, self.logs = folder, port, logs
        specs, self.errors = catalog(folder, port)
        self.events = deque(maxlen=120)
        self.log_lock = threading.Lock()
        self.services = {s.id: Service(s, logs, self.record) for s in specs}
        self.pool = ThreadPoolExecutor(max_workers=8)
        self.control = threading.Lock()
        self.closing = False
        self.record("", f"管理台已就绪，已登记 {len(specs)} 个系统")

    def record(self, key, message, failed=False):
        with self.log_lock:
            self.events.appendleft(dict(time=time.strftime("%H:%M:%S"), id=key, message=message, failed=failed))

    def status(self):
        services = self.services
        rows = list(self.pool.map(Service.snapshot, services.values()))
        with self.log_lock:
            return dict(service=IDENTITY, root=str(ROOT), services=rows,
                        errors=self.errors, events=list(self.events))

    def reload(self):
        specs, errors = catalog(self.folder, self.port)
        pending = {}
        for spec in specs:
            old = self.services.get(spec.id)
            pending[spec.id] = old if old and old.spec == spec else Service(spec, self.logs, self.record)
        for key, service in self.services.items():
            if pending.get(key) is not service and service.child is not None:
                errors.append(f"请先停止「{service.spec.name}」再变更其配置")
        self.errors = errors
        if errors:
            self.record("", "配置未更新，已保留原有系统", True)
            return dict(ok=False, error="\n".join(errors))
        if pending != self.services:
            self.services = pending
            self.record("", f"已更新配置，当前共 {len(pending)} 个系统")
        return dict(ok=True, ids=list(pending))

    def run(self, body):
        if not isinstance(body, dict) or set(body) != {"action", "ids"}:
            raise ValueError("请求只接受 action 与 ids")
        action, ids = body["action"], body["ids"]
        if action not in (*ACTIONS, "quit", "reload") or not isinstance(ids, list):
            raise ValueError("无效操作或系统列表")
        if not self.control.acquire(False):
            return dict(ok=False, error="正在处理上一次操作，请稍后再试")
        try:
            if self.closing:
                return dict(ok=False, error="管理台正在退出")
            if action in ("quit", "reload"):
                if ids:
                    raise ValueError("退出或刷新时请勿指定系统")
                if action == "reload":
                    return self.reload()
                ids = list(self.services)
            elif not ids:
                raise ValueError("请指定需要操作的系统")
            if not all(isinstance(k, str) and k in self.services for k in ids) or len(ids) != len(set(ids)):
                raise ValueError("系统未登记或 ID 重复")
            op = "stop" if action == "quit" else action
            results = list(self.pool.map(lambda k: self.services[k].execute(op), ids))
            ok = all(r["ok"] for r in results)
            self.closing = action == "quit" and ok
            return dict(ok=ok, results=results, closing=self.closing)
        finally:
            self.control.release()

    def close(self):
        with self.control:
            self.closing = True
            for service in self.services.values():
                if service.child:
                    try:
                        service.shutdown()
                    except RuntimeError as exc:
                        service.note(str(exc), True)
        self.pool.shutdown()


class Server(ThreadingHTTPServer):
    allow_reuse_address = False

    def server_bind(self):
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        super().server_bind()


class Handler(BaseHTTPRequestHandler):
    timeout = 8

    def log_message(self, *args):
        pass

    def send(self, data, status=200, mime="application/json"):
        raw = data if isinstance(data, bytes) else json.dumps(data, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; frame-ancestors 'none'; base-uri 'none'; object-src 'none'")
        self.end_headers()
        self.wfile.write(raw)

    def handle_request(self):
        hub = self.server.hub
        host = f"{HOST}:{self.server.server_port}"
        if (self.headers.get("Host") != host or self.headers.get("Origin", "http://" + host) != "http://" + host
                or self.headers.get("Sec-Fetch-Site", "none") not in ("none", "same-origin")):
            return self.send({"error": "仅允许本机同源访问"}, 403)
        try:
            if self.command == "GET":
                if self.path == "/api":
                    return self.send(hub.status())
                if self.path in FILES:
                    path, mime = FILES[self.path]
                    return self.send((HERE / path).read_bytes(), mime=mime)
                if self.path.startswith("/api/logs/"):
                    service = hub.services.get(self.path[10:])
                    if service:
                        return self.send({"id": service.spec.id, "text": service.tail()})
            elif self.path == "/api/control":
                size = int(self.headers.get("Content-Length", 0))
                if (not 0 < size <= 8192 or self.headers.get("Transfer-Encoding")
                        or self.headers.get_content_type() != "application/json"):
                    raise ValueError("只接受最多 8192 字节的 JSON")
                result = hub.run(json.loads(self.rfile.read(size).decode()))
                try:
                    return self.send(result)
                finally:
                    if result.get("closing"):
                        self.server.shutdown()
            return self.send({"error": "未知路径"}, 404)
        except (ValueError, RecursionError) as exc:
            self.send({"error": str(exc)}, 400)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except OSError as exc:
            self.send({"error": str(exc)}, 500)

    do_GET = do_POST = handle_request


def serve(port):
    with Server((HOST, port), Handler) as server:
        server.hub = Hub(server.server_port)
        print(f"http://{HOST}:{server.server_port}/", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            server.hub.close()


def connect(port, launch):
    child = None
    if available(port):
        if not launch:
            raise ValueError("管理台尚未启动")
        LOGS.mkdir(parents=True, exist_ok=True)
        with (LOGS / "hub.log").open("ab") as log:
            child = subprocess.Popen([sys.executable, "-X", "utf8", str(HERE / "hub.py"),
                                      "--port", str(port), "serve"], cwd=ROOT, creationflags=HIDDEN,
                                     stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
    for _ in range(70):
        try:
            if child and available(port):
                if child.poll() is not None:
                    break
                time.sleep(0.1)
                continue
            data = local_json(port, "/api", timeout=12)
        except NETWORK_ERRORS:
            if not child:
                break
            time.sleep(0.1)
            continue
        if isinstance(data, dict) and data.get("service") == IDENTITY and data.get("root") == str(ROOT):
            return data
        break
    raise ValueError(f"无法连接当前仓库的管理台，请检查端口 {port} 或 build/system-hub/hub.log")


def main():
    parser = argparse.ArgumentParser(description="州渚系统管理台")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    commands = parser.add_subparsers(dest="cmd", required=True)
    for name in ("serve", "open", "status", "check", "reload", "quit"):
        commands.add_parser(name)
    commands.add_parser("logs").add_argument("id")
    for name in ACTIONS:
        p = commands.add_parser(name)
        p.add_argument("ids", nargs="*")
        p.add_argument("--all", action="store_true")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("端口须为 1～65535")
    if args.cmd == "serve":
        serve(args.port)
        return 0
    if args.cmd == "check":
        specs, errors = catalog(HERE / "services", args.port)
        for spec in specs:
            message = spec.missing()
            print(spec.id, spec.port, message or "就绪")
            if message:
                errors.append(f"{spec.id} · {message}")
        for error in errors:
            print(error, file=sys.stderr)
        return int(bool(errors))
    if args.cmd in ACTIONS and bool(args.ids) == args.all:
        parser.error("请提供系统 ID 列表或 --all")
    data = connect(args.port, args.cmd in ("open", "start"))
    ids = [s["id"] for s in data["services"]]
    if args.cmd == "open":
        url = f"http://{HOST}:{args.port}/"
        if not webbrowser.open(url):
            raise ValueError(f"请在浏览器中打开 {url}")
        return 0
    if args.cmd == "logs":
        if args.id not in ids:
            parser.error("系统未登记")
        print(local_json(args.port, "/api/logs/" + args.id)["text"])
        return 0
    if args.cmd != "status":
        if args.cmd in ("quit", "reload"):
            ids = []
        elif not args.all:
            ids = args.ids
        if not all(k in {s["id"] for s in data["services"]} for k in ids):
            parser.error("系统未登记")
        data = local_json(args.port, "/api/control", {"action": args.cmd, "ids": ids},
                          timeout=35 * (1 + len(data["services"]) // 8))
    print(json.dumps(data, ensure_ascii=False, indent=2))
    return int(not data.get("ok", True))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except NETWORK_ERRORS as error:
        sys.exit(str(error))
