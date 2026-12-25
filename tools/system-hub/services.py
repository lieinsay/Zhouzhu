"""只读的本地登记表、探活和进程管理。进程所有权只来自本次 Popen。"""
from dataclasses import dataclass
import http.client
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import threading
import time

from metrics import Metrics

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
HOST = "127.0.0.1"
HIDDEN = getattr(subprocess, "CREATE_NO_WINDOW", 0)
NETWORK_ERRORS = (OSError, http.client.HTTPException, ValueError, RecursionError)


def local_json(port, path, payload=None, timeout=1):
    # 不经过系统代理、不跟随重定向，也不接受配置之外的目标地址。
    conn = http.client.HTTPConnection(HOST, port, timeout=timeout)
    try:
        if payload is None:
            conn.request("GET", path)
        else:
            conn.request("POST", path, json.dumps(payload).encode(), {"Content-Type": "application/json"})
        response = conn.getresponse()
        limit = 4 * 1024 * 1024
        data = response.read(limit + 1)
        if len(data) > limit:
            raise ValueError("接口响应过大")
        if response.status != 200:
            raise ValueError(f"HTTP {response.status}")
        return json.loads(data)
    finally:
        conn.close()


def available(port):
    # 在 Windows 上避免对未监听端口逐个等待连接超时。绑定后立即释放。
    with socket.socket() as sock:
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        try:
            sock.bind((HOST, port))
        except OSError:
            return False
        return True


def strings(values):
    return isinstance(values, list) and all(isinstance(v, str) and v.strip() and "\0" not in v for v in values)


def relative_file(path):
    return not Path(path).is_absolute() and (ROOT / path).resolve().is_relative_to(ROOT)


@dataclass(frozen=True)
class Spec:
    id: str
    name: str
    description: str
    port: int
    command: list[str]
    probe: list[str]
    binaries: tuple[str, ...] = ()
    target: str = ""
    jobs: str = ""

    @classmethod
    def load(cls, path):
        data = json.loads(path.read_text(encoding="utf-8-sig"))
        if not re.fullmatch(r"[a-z][a-z0-9-]{0,47}", path.stem):
            raise ValueError("文件名须为小写字母开头的系统 ID")
        if not isinstance(data, dict):
            raise ValueError("根节点须为对象")
        extra = set(data) - {"name", "description", "port", "command", "probe", "jobs", "binaries", "target"}
        if extra:
            raise ValueError(f"未知字段 {sorted(extra)}")
        if not strings([data.get("name"), data.get("description")]):
            raise ValueError("缺少名称 name 或说明 description")
        port = data.get("port")
        if type(port) is not int or not 1 <= port <= 65535:
            raise ValueError("port 需为 1～65535 的整数")
        cmd, probe = data.get("command"), data.get("probe")
        if not strings(cmd) or not cmd or not any("{port}" in arg for arg in cmd[1:]):
            raise ValueError("command 需为包含 {port} 参数的字符串数组")
        if cmd[0] in ("python", "node"):
            suffixes = (".py",) if cmd[0] == "python" else (".js", ".mjs", ".cjs")
            if not relative_file(cmd[1]) or not cmd[1].endswith(suffixes) or cmd[1].startswith("-"):
                raise ValueError("command 第二项需为仓库内的入口脚本")
        elif not relative_file(cmd[0]) or not cmd[0].lower().endswith(".exe"):
            raise ValueError("首项须为 python、node 或仓库内的 .exe 路径")
        if not strings(probe) or len(probe) != 3:
            raise ValueError("probe 需依次填写接口路径、字段名、预期值")
        jobs = data.get("jobs", "")
        for route in [probe[0], "/" if jobs == "" else jobs]:
            if not isinstance(route, str) or not re.fullmatch(r"/[a-zA-Z0-9_.-]+(?:/[a-zA-Z0-9_.-]+)*|/", route):
                raise ValueError("probe 和 jobs 必须使用本机路径")
        binaries, target = data.get("binaries", []), data.get("target", "")
        if not strings(binaries) or not all(map(relative_file, binaries)) or not isinstance(target, str):
            raise ValueError("检查 binaries 路径列表与 target 名称")
        return cls(path.stem, data["name"], data["description"], port, cmd, probe, tuple(binaries), target, jobs)

    def program(self):
        runtime, *args = self.command
        if runtime == "python":
            prefix = [sys.executable, "-X", "utf8", "-u", str(HERE / "python_host.py")]
        elif runtime == "node":
            prefix = [shutil.which("node") or "node", "--import", (HERE / "node_host.mjs").as_uri()]
        else:
            prefix = [str(ROOT / runtime)]
        return prefix + [v.replace("{port}", str(self.port)) for v in args]

    def missing(self):
        name = self.command[0]
        if name == "node" and not shutil.which("node"):
            return "未找到 Node.js，请检查 PATH"
        script = self.command[1] if name in ("python", "node") else name
        if not (ROOT / script).is_file():
            return f"未找到入口 {script}"
        if self.binaries and not any((ROOT / path).is_file() for path in self.binaries):
            return "请先构建 " + (self.target or self.binaries[0])
        return ""


def catalog(folder, port):
    specs, errors, ports = [], [], {port: "管理台"}
    for path in sorted(folder.glob("*.json")):
        try:
            spec = Spec.load(path)
            if spec.port in ports:
                raise ValueError(f"端口 {spec.port} 与 {ports[spec.port]} 重复")
            ports[spec.port] = spec.id
            specs.append(spec)
        except (ValueError, OSError, RecursionError) as exc:
            errors.append(f"{path.name} · {exc}")
    if not specs and not errors:
        errors.append("services 目录没有登记文件")
    return specs, errors


def running_count(data):
    # 两种既有任务清单：水台返回数组，生成器还单列岛群活动。
    jobs = data.get("jobs") if isinstance(data, dict) else data
    activity = data.get("activity", []) if isinstance(data, dict) else []
    if not isinstance(jobs, list) or not isinstance(activity, list):
        return None
    return len(activity) + sum(1 for j in jobs if isinstance(j, dict)
                               and j.get("status") == "running" and not j.get("readonly"))


def probe(spec):
    route, key, expected = spec.probe
    try:
        data = local_json(spec.port, route)
    except NETWORK_ERRORS as exc:
        return f"接口未响应或端口被占用（{exc}）", None
    if not isinstance(data, dict) or data.get(key) != expected:
        return f"端口 {spec.port} 的服务身份不匹配", None
    if not spec.jobs:
        return "", None
    try:
        jobs = data if route == spec.jobs else local_json(spec.port, spec.jobs)
        return "", running_count(jobs)
    except NETWORK_ERRORS:
        return "", None


class Service:
    def __init__(self, spec, logs, report):
        self.spec = spec
        self.log = logs / (spec.id + ".log")
        self.report = report
        self.lock = threading.Lock()
        self.child = None
        self.phase = ""
        self.failure = ""
        self.started = 0
        self.metrics = Metrics()
        self.base = dict(id=spec.id, name=spec.name, description=spec.description,
                         port=spec.port, url=f"http://{HOST}:{spec.port}/", target=spec.target)

    def note(self, message, failed=False):
        self.report(self.spec.id, message, failed)

    def tail(self):
        if not self.log.is_file():
            return ""
        with self.log.open("rb") as stream:
            stream.seek(max(0, stream.seek(0, 2) - 16384))
            return stream.read().decode("utf8", errors="replace")

    def reap(self):
        if self.child is None or self.child.poll() is None:
            return
        self.failure = f"进程已退出，退出码 {self.child.returncode}，请查看日志"
        self.child.stdin.close()
        self.child = None
        self.note(self.failure, True)

    def inspect(self):
        self.reap()
        if not self.child and available(self.spec.port):
            missing = self.spec.missing()
            state = "missing" if missing else "failed" if self.failure else "stopped"
            return state, missing or self.failure, None
        error, jobs = probe(self.spec)
        self.reap()
        if error:
            return "unhealthy" if self.child else "conflict", error, None
        return "running" if self.child else "external", "", jobs

    def snapshot(self):
        with self.lock:
            if self.phase:
                state, detail, jobs = self.phase, "", None
            else:
                state, detail, jobs = self.inspect()
            child = self.child if not self.phase else None
            pid = child.pid if child else None
            cpu, memory = self.metrics.read(pid) if pid else (None, None)
            return dict(self.base, state=state, detail=detail, jobs=jobs, pid=pid,
                        uptime=int(time.monotonic() - self.started) if pid else None, cpu=cpu, memory=memory)

    def spawn(self):
        self.log.parent.mkdir(parents=True, exist_ok=True)
        with self.log.open("wb") as output:
            self.child = subprocess.Popen(self.spec.program(), cwd=ROOT, stdin=subprocess.PIPE,
                                          stdout=output, stderr=subprocess.STDOUT, creationflags=HIDDEN)
        self.metrics = Metrics()
        self.started = time.monotonic()
        self.failure = ""
        self.note(f"已启动进程 {self.child.pid}，等待服务就绪")
        while time.monotonic() - self.started < 12:
            self.reap()
            if not self.child:
                raise RuntimeError(self.failure)
            if not available(self.spec.port) and not probe(self.spec)[0]:
                self.reap()
                if self.child:
                    return
            time.sleep(0.10)
        raise RuntimeError("启动超时，进程仍由管理台持有，请查看日志或停止后再试")

    def shutdown(self):
        # 管道只属于本次启动的子进程。绝不按端口或缓存 PID 结束其他实例。
        child = self.child
        child.stdin.close()
        try:
            child.wait(timeout=10)
        except subprocess.TimeoutExpired:
            raise RuntimeError("等待服务退出超时，已保留进程，请查看日志") from None
        self.child = None
        self.failure = ""

    def execute(self, action):
        with self.lock:
            if self.phase:
                return dict(id=self.spec.id, ok=False, message="操作进行中，请稍后再试")
            self.phase = "starting" if action == "start" else "stopping"
        try:
            state, detail, jobs = self.inspect()
            if state == "external":
                message = "复用已有服务" if action == "start" else "跳过外部服务"
            elif action == "start" and state == "running":
                message = "服务已就绪"
            else:
                if self.child and action != "start":
                    if jobs:
                        raise RuntimeError(f"仍有 {jobs} 个任务，请先在系统内暂停或等待完成")
                    self.shutdown()
                if action == "stop":
                    message = "已停止" if state in ("running", "unhealthy") else "无需停止"
                else:
                    if self.child or state in ("conflict", "missing"):
                        raise RuntimeError(detail or "服务正在运行")
                    self.phase = "starting"
                    if not available(self.spec.port):
                        raise RuntimeError(f"端口 {self.spec.port} 尚未释放")
                    self.spawn()
                    message = "已重启" if action == "restart" else "已就绪"
            self.note(message)
            return dict(id=self.spec.id, ok=True, message=message)
        except (OSError, RuntimeError, ValueError) as exc:
            if not self.child:
                self.failure = str(exc)
            self.note(str(exc), True)
            return dict(id=self.spec.id, ok=False, message=str(exc))
        finally:
            with self.lock:
                self.phase = ""
