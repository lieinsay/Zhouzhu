"""州渚世界数据管理独立服务 · 本机 HTTP 控制台与同协议 CLI。"""
import sys
sys.dont_write_bytecode = True

import argparse
import json
import pathlib
import re
import shutil
import subprocess
import tempfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
CLI_EXE = ROOT / "cmake-build-debug" / "zhouzhu_world_data_cli.exe"
SEED42_DIR = ROOT / "game" / "planet" / "seed42"

SLUG_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,63}$")
STORE_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,63}$")
STATIC_FILES = {
    "/": ("index.html", "text/html"),
    "/app.js": ("app.js", "text/javascript"),
    "/lab.css": ("lab.css", "text/css"),
}

SCHEMA = {
    "service": "zhouzhu-world-data-lab",
    "version": "1.0.0",
    "backend": "cmake-build-debug/zhouzhu_world_data_cli.exe",
    "operations": [
        {"kind": "set_stock", "desc": "增减岛屿库存（拒绝负库存）", "params": ["island", "item_id", "delta"]},
        {"kind": "add_forward_rule", "desc": "登记跨岛自动转发规则", "params": ["rule_id", "hub", "next_dest", "item_id", "keep_amount", "leg_seconds"]},
        {"kind": "ship_cargo", "desc": "原子扣减出发岛库存并登记唯一权威在途记录", "params": ["origin", "dest", "item_id", "amount", "leg_seconds"]},
        {"kind": "mine_and_store", "desc": "原子扣矿并写入木箱/容器实体", "params": ["island", "item_id", "amount", "entity_id"]},
        {"kind": "move_entity", "desc": "跨岛移动实体并更新持有关系（保持稳定 entity_id）", "params": ["entity_id", "island", "x", "y", "z", "holder_entity_id"]},
        {"kind": "mark_visited", "desc": "更新区域细节生成或场景加载标记（不影响逻辑演化）", "params": ["island", "natural_detail_generated", "scene_loaded"]},
        {"kind": "write_partition", "desc": "写入内容寻址逻辑分区载荷", "params": ["key", "payload"]},
    ],
    "routes": {
        "GET /api": "服务能力、操作契约与路由说明",
        "GET /api/worlds": "列出工作区内全部世界实例与摘要",
        "POST /api/worlds": "创建新世界（slug, name, seed）",
        "GET /api/worlds/{slug}": "只读查看世界三层身份、状态与提交历史",
        "POST /api/worlds/{slug}/op": "提交跨模块原子事务（kind, params）",
        "POST /api/worlds/{slug}/advance": "推进权威模拟时间（seconds 或 days）",
        "POST /api/worlds/{slug}/fork": "从指定历史提交派生独立实验副本（new_slug, name, rev）",
        "POST /api/checks/equivalence": "运行「第三年甲→乙→丙转运 + 第十年首访乙岛」三路径等价对拍",
        "POST /api/checks/faults": "运行 6 环节故障注入与断电恢复全套演练",
        "POST /api/checks/module-persistence": "运行多模块原生二进制序列化、2PC 回滚、休眠欠账与版本迁移验收",
        "POST /api/checks/seed42": "只读校验正式发布包 game/planet/seed42 天然基线",
        "POST /api/checks/migrate-demo": "在隔离目录演示旧存档只读副本迁移并校验原档 SHA-256 不变",
    },
}


def run_cli(args: list[str], timeout_s: int = 30) -> tuple[int, dict]:
    if not CLI_EXE.is_file():
        raise RuntimeError(f"未找到命令行程序：{CLI_EXE}，请先构建 zhouzhu_world_data_cli")
    proc = subprocess.run(
        [str(CLI_EXE)] + args,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout_s,
    )
    line = proc.stdout.strip().splitlines()[-1] if proc.stdout.strip() else ""
    try:
        payload = json.loads(line) if line else {"ok": False, "error": proc.stderr.strip() or "CLI 无输出"}
    except json.JSONDecodeError:
        payload = {"ok": False, "error": f"CLI 输出不是有效 JSON：{line[:300]}", "stderr": proc.stderr.strip()}
    return proc.returncode, payload


class WorldDataLab:
    def __init__(self, store_dir: pathlib.Path):
        self.store_dir = store_dir.resolve()
        self.worlds_dir = self.store_dir / "worlds"
        self.checks_dir = self.store_dir / "checks"
        self.worlds_dir.mkdir(parents=True, exist_ok=True)
        self.checks_dir.mkdir(parents=True, exist_ok=True)

    def world_path(self, slug: str) -> pathlib.Path:
        if not SLUG_RE.fullmatch(slug):
            raise ValueError("世界标识只允许小写字母、数字、下划线和连字符（1~64 位）")
        target = (self.worlds_dir / slug).resolve()
        if target.parent != self.worlds_dir.resolve():
            raise ValueError("拒绝越界目录")
        return target

    def list_worlds(self) -> dict:
        items = []
        for entry in sorted(self.worlds_dir.iterdir()):
            if not entry.is_dir() or not (entry / "manifest.json").is_file():
                continue
            rc, data = run_cli(["inspect", "--dir", str(entry)])
            if rc == 0 and data.get("ok"):
                m = data["manifest"]
                items.append({
                    "slug": entry.name,
                    "world_id": m["world"]["id"],
                    "display_name": m["world"]["display_name"],
                    "is_experiment": m["world"]["is_experiment"],
                    "parent_world_id": m["world"]["parent_world_id"],
                    "parent_revision": m["world"]["parent_revision"],
                    "genesis": m["genesis"]["fingerprint"],
                    "seed": m["genesis"]["spec"]["seed_dec"],
                    "revision": data["current_revision"],
                    "world_time_days": data["world_time_days"],
                    "logical_digest": data["logical_digest"],
                    "entity_count": len(data["state"]["entities"]),
                    "transit_count": len(data["state"]["transits"]),
                })
            else:
                items.append({
                    "slug": entry.name,
                    "error": data.get("error", "无法读取"),
                })
        return {"ok": True, "worlds": items}

    def create_world(self, body: dict) -> tuple[int, dict]:
        slug = str(body.get("slug", "")).strip()
        name = str(body.get("name", slug)).strip() or slug
        seed = int(body.get("seed", 42))
        target = self.world_path(slug)
        if target.exists():
            raise ValueError(f"世界标识已存在：{slug}")
        rc, data = run_cli([
            "create", "--dir", str(target), "--name", name, "--seed", str(seed),
            "--gen-ver", str(body.get("generator_version", "absorbed-modular")),
            "--layout-rev", str(int(body.get("layout_revision", 3))),
        ])
        data["slug"] = slug
        return (200 if rc == 0 else 400), data

    def inspect_world(self, slug: str) -> tuple[int, dict]:
        target = self.world_path(slug)
        if not target.is_dir():
            return 404, {"ok": False, "error": f"未找到世界：{slug}"}
        rc, data = run_cli(["inspect", "--dir", str(target)])
        data["slug"] = slug
        return (200 if rc == 0 else 500), data

    def apply_op(self, slug: str, body: dict) -> tuple[int, dict]:
        target = self.world_path(slug)
        if not target.is_dir():
            return 404, {"ok": False, "error": f"未找到世界：{slug}"}
        kind = str(body.get("kind", "")).strip()
        params = body.get("params", {})
        if not isinstance(params, dict):
            raise ValueError("params 必须是 JSON 对象")
        rc, data = run_cli([
            "op", "--dir", str(target), "--kind", kind,
            "--json", json.dumps(params, ensure_ascii=False),
        ])
        data["slug"] = slug
        return (200 if rc == 0 else 400), data

    def advance_world(self, slug: str, body: dict) -> tuple[int, dict]:
        target = self.world_path(slug)
        if not target.is_dir():
            return 404, {"ok": False, "error": f"未找到世界：{slug}"}
        if "days" in body:
            args = ["advance", "--dir", str(target), "--days", str(float(body["days"]))]
        else:
            args = ["advance", "--dir", str(target), "--seconds", str(float(body.get("seconds", 0)))]
        rc, data = run_cli(args)
        data["slug"] = slug
        return (200 if rc == 0 else 400), data

    def fork_world(self, slug: str, body: dict) -> tuple[int, dict]:
        src = self.world_path(slug)
        if not src.is_dir():
            return 404, {"ok": False, "error": f"未找到源世界：{slug}"}
        new_slug = str(body.get("new_slug", "")).strip()
        dst = self.world_path(new_slug)
        if dst.exists():
            raise ValueError(f"目标实验标识已存在：{new_slug}")
        args = ["fork", "--src", str(src), "--dst", str(dst)]
        if body.get("name"):
            args += ["--name", str(body["name"])]
        if body.get("rev"):
            args += ["--rev", str(int(body["rev"]))]
        rc, data = run_cli(args)
        data["slug"] = new_slug
        return (200 if rc == 0 else 400), data

    def check_equivalence(self) -> tuple[int, dict]:
        wdir = self.checks_dir / "equivalence"
        rc, data = run_cli(["check-equivalence", "--work-dir", str(wdir)])
        return (200 if rc == 0 else 500), data

    def check_faults(self) -> tuple[int, dict]:
        wdir = self.checks_dir / "faults"
        rc, data = run_cli(["check-faults", "--work-dir", str(wdir)])
        return (200 if rc == 0 else 500), data

    def check_module_persistence(self) -> tuple[int, dict]:
        wdir = self.checks_dir / "module_persistence"
        rc, data = run_cli(["check-module-persistence", "--work-dir", str(wdir)])
        return (200 if rc == 0 else 500), data

    def check_seed42(self) -> tuple[int, dict]:
        rc, data = run_cli(["inspect-planet", "--planet-dir", str(SEED42_DIR)])
        return (200 if rc == 0 else 500), data

    def check_migrate_demo(self) -> tuple[int, dict]:
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="zhouzhu_mig_demo_", dir=str(self.checks_dir)))
        try:
            legacy = tmp / "legacy_save"
            (legacy / "memory").mkdir(parents=True, exist_ok=True)
            (legacy / "works").mkdir(parents=True, exist_ok=True)
            (legacy / "world.json").write_text('{"name":"演示旧存档","seed":42,"mode":"survival"}', encoding="utf-8")
            (legacy / "memory" / "6068.txt").write_text("# legacy memory\nledgers_at\t3600\nworld\t0\n", encoding="utf-8")
            (legacy / "works" / "6068.txt").write_text("# legacy works\nstructures\t0\n", encoding="utf-8")
            dst = tmp / "migrated_world"
            rc, data = run_cli(["migrate-legacy", "--src", str(legacy), "--dst", str(dst)])
            return (200 if rc == 0 else 500), data
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def make_handler(lab: WorldDataLab):
    class Handler(BaseHTTPRequestHandler):
        timeout = 15

        def log_message(self, *args):
            pass

        def send_payload(self, payload, status: int = 200, mime: str = "application/json"):
            raw = payload if isinstance(payload, bytes) else json.dumps(payload, ensure_ascii=False, allow_nan=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", f"{mime}; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'; base-uri 'none'")
            self.end_headers()
            self.wfile.write(raw)

        def check_local_origin(self) -> bool:
            host = f"127.0.0.1:{self.server.server_port}"
            if self.headers.get("Host") != host:
                self.send_payload({"ok": False, "error": "仅允许本机 127.0.0.1 Host 访问"}, 403)
                return False
            origin = self.headers.get("Origin")
            if origin and origin != f"http://{host}":
                self.send_payload({"ok": False, "error": "仅允许同源 Origin 访问"}, 403)
                return False
            return True

        def read_json_body(self) -> dict:
            size = int(self.headers.get("Content-Length", "0"))
            if self.headers.get("Transfer-Encoding") or size < 0 or size > 65536:
                raise ValueError("仅接受最多 65536 字节的非分块 JSON 请求体")
            if size == 0:
                return {}
            if self.headers.get_content_type() != "application/json":
                raise ValueError("Content-Type 必须为 application/json")
            data = json.loads(self.rfile.read(size).decode("utf-8"))
            if not isinstance(data, dict):
                raise ValueError("请求体必须是 JSON 对象")
            return data

        def do_GET(self):
            if not self.check_local_origin():
                return
            try:
                route = urlsplit(self.path).path
                if route in STATIC_FILES:
                    fname, mime = STATIC_FILES[route]
                    return self.send_payload((HERE / fname).read_bytes(), 200, mime)
                if route == "/api":
                    return self.send_payload(SCHEMA)
                if route == "/api/worlds":
                    return self.send_payload(lab.list_worlds())
                m = re.fullmatch(r"/api/worlds/([a-z0-9][a-z0-9_-]{0,63})", route)
                if m:
                    status, data = lab.inspect_world(m[1])
                    return self.send_payload(data, status)
                return self.send_payload({"ok": False, "error": "未知路径"}, 404)
            except ValueError as exc:
                return self.send_payload({"ok": False, "error": str(exc)}, 400)
            except Exception as exc:
                return self.send_payload({"ok": False, "error": str(exc)}, 500)

        def do_POST(self):
            if not self.check_local_origin():
                return
            try:
                route = urlsplit(self.path).path
                body = self.read_json_body()
                if route == "/api/worlds":
                    status, data = lab.create_world(body)
                    return self.send_payload(data, status)
                m = re.fullmatch(r"/api/worlds/([a-z0-9][a-z0-9_-]{0,63})/(op|advance|fork)", route)
                if m:
                    slug, action = m[1], m[2]
                    if action == "op":
                        status, data = lab.apply_op(slug, body)
                    elif action == "advance":
                        status, data = lab.advance_world(slug, body)
                    else:
                        status, data = lab.fork_world(slug, body)
                    return self.send_payload(data, status)
                if route == "/api/checks/equivalence":
                    status, data = lab.check_equivalence()
                    return self.send_payload(data, status)
                if route == "/api/checks/faults":
                    status, data = lab.check_faults()
                    return self.send_payload(data, status)
                if route == "/api/checks/module-persistence":
                    status, data = lab.check_module_persistence()
                    return self.send_payload(data, status)
                if route == "/api/checks/seed42":
                    status, data = lab.check_seed42()
                    return self.send_payload(data, status)
                if route == "/api/checks/migrate-demo":
                    status, data = lab.check_migrate_demo()
                    return self.send_payload(data, status)
                return self.send_payload({"ok": False, "error": "未知路径"}, 404)
            except (ValueError, json.JSONDecodeError) as exc:
                return self.send_payload({"ok": False, "error": str(exc)}, 400)
            except Exception as exc:
                return self.send_payload({"ok": False, "error": str(exc)}, 500)

    return Handler


def http_call(port: int, method: str, path: str, body: dict | None = None) -> tuple[int, dict]:
    url = f"http://127.0.0.1:{port}{path}"
    data = None if body is None else json.dumps(body, ensure_ascii=False).encode("utf-8")
    headers = {"Content-Type": "application/json"} if data is not None else {}
    req = Request(url, data=data, headers=headers, method=method)
    try:
        with urlopen(req, timeout=30) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except HTTPError as err:
        raw = err.read().decode("utf-8", errors="replace")
        try:
            return err.code, json.loads(raw)
        except json.JSONDecodeError:
            return err.code, {"ok": False, "error": raw}


DEFAULT_PORT = 4207


def serve(port: int, store: str, auto_port: bool = False):
    if not STORE_RE.fullmatch(store):
        raise ValueError("store 目录名只允许小写字母、数字、下划线和连字符")
    if not CLI_EXE.is_file():
        raise RuntimeError(f"请先构建 zhouzhu_world_data_cli：{CLI_EXE}")
    lab = WorldDataLab(ROOT / "build" / store)
    server = None
    candidates = range(port, port + 32) if auto_port else (port,)
    last_err = None
    for p in candidates:
        try:
            server = ThreadingHTTPServer(("127.0.0.1", p), make_handler(lab))
            break
        except OSError as exc:
            last_err = exc
    if server is None:
        if auto_port:
            raise RuntimeError(f"端口 {port}~{port + 31} 均被占用，请使用 --port 指定空闲端口：{last_err}")
        raise RuntimeError(f"端口 {port} 已被其他进程占用，请改用 --port <其他空闲端口>（例如 --port 4208）")
    with server:
        print(f"http://127.0.0.1:{server.server_port}/  build/{store}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def main():
    parser = argparse.ArgumentParser(description="州渚世界数据管理独立服务与本机控制台")
    parser.add_argument("--port", type=int, default=None, help=f"监听/连接端口（默认 {DEFAULT_PORT}；启动服务未指定时自动避让占用端口）")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_serve = sub.add_parser("serve", help="启动本机 HTTP 控制台")
    p_serve.add_argument("--store", default="world-data-lab")

    sub.add_parser("schema", help="查看服务接口契约")
    sub.add_parser("list", help="列出全部世界实例")

    p_create = sub.add_parser("create", help="创建新世界")
    p_create.add_argument("slug")
    p_create.add_argument("--name", default="")
    p_create.add_argument("--seed", type=int, default=42)

    p_inspect = sub.add_parser("inspect", help="查看世界详情")
    p_inspect.add_argument("slug")

    p_adv = sub.add_parser("advance", help="推进世界时间")
    p_adv.add_argument("slug")
    p_adv.add_argument("--days", type=float, default=1.0)

    p_fork = sub.add_parser("fork", help="从世界派生实验副本")
    p_fork.add_argument("slug")
    p_fork.add_argument("new_slug")
    p_fork.add_argument("--rev", type=int, default=0)

    sub.add_parser("check-equivalence", help="运行跨岛转运三路径等价对拍")
    sub.add_parser("check-faults", help="运行 6 环节故障注入与恢复测试")
    sub.add_parser("check-module-persistence", help="运行多模块序列化、2PC 与版本迁移验收")
    sub.add_parser("check-seed42", help="只读检验 seed42 正式包基线")

    args = parser.parse_args()
    auto_port = args.port is None
    port = DEFAULT_PORT if args.port is None else args.port
    if args.cmd == "serve":
        serve(port, args.store, auto_port=auto_port)
        return 0
    args.port = port
    if args.cmd == "schema":
        status, data = http_call(args.port, "GET", "/api")
    elif args.cmd == "list":
        status, data = http_call(args.port, "GET", "/api/worlds")
    elif args.cmd == "create":
        status, data = http_call(args.port, "POST", "/api/worlds", {"slug": args.slug, "name": args.name or args.slug, "seed": args.seed})
    elif args.cmd == "inspect":
        status, data = http_call(args.port, "GET", f"/api/worlds/{args.slug}")
    elif args.cmd == "advance":
        status, data = http_call(args.port, "POST", f"/api/worlds/{args.slug}/advance", {"days": args.days})
    elif args.cmd == "fork":
        payload = {"new_slug": args.new_slug}
        if args.rev > 0:
            payload["rev"] = args.rev
        status, data = http_call(args.port, "POST", f"/api/worlds/{args.slug}/fork", payload)
    elif args.cmd == "check-equivalence":
        status, data = http_call(args.port, "POST", "/api/checks/equivalence", {})
    elif args.cmd == "check-faults":
        status, data = http_call(args.port, "POST", "/api/checks/faults", {})
    elif args.cmd == "check-module-persistence":
        status, data = http_call(args.port, "POST", "/api/checks/module-persistence", {})
    elif args.cmd == "check-seed42":
        status, data = http_call(args.port, "POST", "/api/checks/seed42", {})
    else:
        return 2

    print(json.dumps(data, ensure_ascii=False, indent=2))
    return 0 if 200 <= status < 300 else 1


if __name__ == "__main__":
    raise SystemExit(main())
