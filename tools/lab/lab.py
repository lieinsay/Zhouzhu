"""本机 HTTP 入口与同协议命令行客户端。"""
import sys
sys.dont_write_bytecode = True

import argparse
import json
import re
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import Request, urlopen
from urllib.error import HTTPError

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
            if self.command == "POST":
                size = int(self.headers.get("Content-Length", "0"))
                if (self.path != "/api/jobs" or self.headers.get_content_type() != "application/json"
                        or not 0 < size <= 4096 or self.headers.get("Transfer-Encoding")):
                    return self.send({"error": "只接受 JSON，最多 4096 字节"}, 400)
                body = json.loads(self.rfile.read(size).decode("utf8"))
                if isinstance(body, dict) and "source" in body:
                    water.refresh_samples()
                return self.send(lab.submit(body), 202)
            if self.path in FILES:
                file, mime = FILES[self.path]
                return self.send((water.HERE / file).read_bytes(), mime=mime)
            if self.path == "/api":
                water.refresh_samples()
                return self.send(dict(**lab.module.SCHEMA, routes={
                    "GET /api/jobs": "实验与任务摘要", "GET /api/jobs/{id}": "操作、输入身份与结果",
                    "GET /api/jobs/{id}/map": "最近发布的空间探针",
                    "GET /api/jobs/{id}/map/{seq}": "存档帧空间探针",
                    "POST /api/jobs": [{"source": "6070-43", "mode": "compare"},
                                       {"id": "实验 ID", "rev": 1, "action": "inject", "value": 1}]},
                    modes={"view": "只读开局", "edit": "可写副本", "compare": "新副本并运行对照"},
                    errors="400 参数、只读或版本冲突；404 未登记；运行失败见 status=failed 和 error"))
            if self.path == "/api/jobs":
                return self.send(lab.listing())
            match = re.fullmatch(r"/api/jobs/([0-9a-f]{32})(/map(?:/([1-9][0-9]{0,3}))?)?", self.path)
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


def serve(port, store):
    if not re.fullmatch("p3-dev-[a-z0-9-]{1,64}", store):
        raise ValueError("目录名限 p3-dev- 后接小写字母、数字和连字符")
    if not water.EXE.is_file():
        raise ValueError("请先构建 zhouzhu_water_lab_worker")
    with ThreadingHTTPServer(("127.0.0.1", port), Handler) as server:
        server.lab = Workspace(water, water.ROOT / "build" / store)
        print(f"http://127.0.0.1:{server.server_port}/  build/{store}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            server.lab.close()


def main():
    parser = argparse.ArgumentParser(description="州渚 · 本机调试台")
    parser.add_argument("--port", type=int, default=4193)
    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("serve").add_argument("--store", default="p3-dev-lab")
    sub.add_parser("schema")
    sub.add_parser("list")
    for name in ("show", "map"):
        sub.add_parser(name).add_argument("id")
    sub.choices["map"].add_argument("seq", type=int, nargs="?")
    new = sub.add_parser("new")
    new.add_argument("source")
    new.add_argument("mode", choices=["edit", "view", "compare"], default="edit", nargs="?")
    do = sub.add_parser("do")
    do.add_argument("id")
    do.add_argument("action", choices=water.ACTIONS)
    do.add_argument("value", nargs="?", type=json.loads)
    for p in (new, do):
        p.add_argument("--async", dest="background", action="store_true")
    a = parser.parse_args()
    if a.cmd == "serve":
        return serve(a.port, a.store)

    def call(path, body=None):
        req = Request(f"http://127.0.0.1:{a.port}/api" + path, headers={"Content-Type": "application/json"},
                      data=None if body is None else json.dumps(body, allow_nan=False).encode())
        with urlopen(req, timeout=10) as response:
            return json.load(response)

    if a.cmd in ("schema", "list"):
        result = call("" if a.cmd == "schema" else "/jobs")
    elif a.cmd in ("show", "map"):
        path = "/jobs/" + a.id
        if a.cmd == "map":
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
