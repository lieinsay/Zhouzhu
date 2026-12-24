"""液态水模块。仅本地登记表能指定读包位置，进程协议不对网页开放。"""
import hashlib
import json
import math
import re
from pathlib import Path
import shutil
import subprocess
import threading

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
EXE = ROOT / "cmake-build-debug/zhouzhu_water_lab_worker.exe"
SOURCES = json.loads((HERE / "sources.json").read_text(encoding="utf8"))


def refresh_samples():
    """从本机固定样本目录登记，不请求自然生成器，也不接受清单提供的路径。"""
    root = ROOT / "build/nature/.samples"
    if not root.is_dir() or root.is_symlink():
        return
    for manifest in root.glob("*/source.json"):
        key = manifest.parent.name
        if key in SOURCES or not re.fullmatch(r"[a-f0-9]{32}-\d+-\d+-[a-f0-9]{12}", key):
            continue
        try:
            if manifest.resolve().parent.parent != root.resolve() or manifest.stat().st_size > 32768:
                continue
            s = json.loads(manifest.read_text(encoding="utf8"))
            if (s["key"] != key or s["weather"] != "ZWW2" or s["day"] != 85.3125 or
                    not all(type(s[k]) is int and 0 <= s[k] <= 0xffffffff for k in ("seed", "island", "node")) or
                    not all(re.fullmatch("[0-9a-f]{40}", s[k]) for k in ("config_sha1", "island_sha1")) or
                    not isinstance(s["sha256"], dict)):
                continue
            s["group"] = manifest.parent.relative_to(ROOT).as_posix()
            s["name"] = f"自然样本 {key[:8]} · {s['node']} 群 {s['island']} 号岛"
            SOURCES[key] = s
        except (OSError, ValueError, TypeError, KeyError):
            continue


refresh_samples()
COMPARE = [("advance", .05), ("inject", 1), ("advance", .125), ("checkpoint", None), ("macro", 1)]
METRICS = {
    "elapsed_s": ["模拟时刻", "s"], "depth_m": ["水深", "m"], "vx_m_s": ["流速 X", "m/s"],
    "vz_m_s": ["流速 Z", "m/s"], "stock_m3": ["贴床库存", "m³"], "flight_m3": ["在途水", "m³"],
    "supply_m3": ["天然供水", "m³"], "injected_m3": ["工程注入", "m³"], "pumped_m3": ["抽排", "m³"],
    "rim_m3": ["边缘外流", "m³"], "mass_error": ["相对残差", "1"], "fold": ["折叠状态", ""],
    "units": ["观测单元", "个"]
}
ACTIONS = {
    "step": "接受一步，最多 0.125 s", "advance": "指定时长 0.001–60 s",
    "run": "连续运行，倍率 0.25 / 1 / 4 / 16，0 表示不限速", "pause": "请求在下一段边界暂停",
    "inject": "中心 4 × 4 m 持续注水，0–10 m³/s，0 关闭，替换原源",
    "reset": "重置到原始开局", "save": "保存当前接受帧 ZHWS",
    "restore": "恢复本实验的存档序号", "checkpoint": "撤窗存档，创建恢复轨 B",
    "macro": "双轨宏观追算 0.001–60 s", "compare": "从开局运行双轨预设（已有操作时先重置）",
    "archive": "收起为只读记录", "replay": "在新实验按原顺序重跑", "fork": "从存档序号复制到新实验"
}
SCHEMA = dict(module="液态水", sources=SOURCES, metrics=METRICS, actions=ACTIONS, compare=COMPARE,
              fields="x_m,z_m 中心坐标 m；action_ms / observe_ms / map_ms 毫秒；a 连续轨，b ZHWS 恢复轨",
              grid="中心对齐，行向 +Z、列向 +X，pitch_m 间隔；[水深 m, vx m/s, vz m/s, 床高 m]，null 缺测",
              verdict="consistent 仅核对 P2 主探针及水账与折叠；缺少双轨时不判定。异常见 differences。")


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def verify_frame(folder, seq, events):
    path = folder / f"{seq}.zhws"
    if not path.is_file() or digest(path) != events[seq-1]["sha256"]:
        raise ValueError("存档缺失或指纹不符")


def identity(key):
    source = SOURCES[key]
    if key != "tank":
        group = ROOT / source["group"]
        stem = f"watershed/island-{source['island']}"
        files = {"weather.tsv", "watershed/config.tsv", "watershed/weather.bin", stem + ".zib", stem + ".hydro"}
        if files != set(source["sha256"]):
            raise ValueError("登记的配套文件清单不全")
        for name in sorted(files):
            if digest(group / name) != source["sha256"][name]:
                raise ValueError(f"{name} 与登记指纹不符")
    return dict(source=source, worker_sha256=digest(EXE))


def plan(action, value, events):
    if action not in ACTIONS:
        raise ValueError("未知操作")
    if action in ("inject", "advance", "run", "macro", "restore", "fork"):
        if type(value) not in (float, int) or not math.isfinite(value):
            raise ValueError("需要有限数字")
        if action == "run" and value not in (0, .25, 1, 4, 16):
            raise ValueError(ACTIONS[action])
        if action == "inject" and not 0 <= value <= 10:
            raise ValueError(ACTIONS[action])
        if action in ("advance", "macro") and not .001 <= value <= 60:
            raise ValueError(ACTIONS[action])
        if action in ("restore", "fork") and (type(value) != int or not 1 <= value <= len(events)
                                             or "sha256" not in events[value - 1]):
            raise ValueError("需指定有效 ZHWS 序号")
    elif value is not None:
        raise ValueError("多余参数")
    if action == "macro" and (not events or "b" not in events[-1]):
        raise ValueError("请先撤窗存档建立两轨")
    if action == "compare":
        return ([("reset", None)] if len(events) > 1 else []) + COMPARE
    if action == "advance" and events and events[-1]["fine"]:
        # 精细窗使用可暂停段。撤窗后保留一次完整宏观调用，重现原追算步长。
        parts, rest = divmod(value, .125)
        return [("advance", .125)] * int(parts) + ([("advance", rest)] if rest > 1e-12 else [])
    return [(action, value)]


class Worker:
    def __init__(self, folder, key):
        self.folder = folder
        s = SOURCES[key]
        args = ["--tank"] if key == "tank" else [
            "--island", s["group"], s["seed"], s["node"], s["island"], s["day"],
            s["config_sha1"], s["island_sha1"], s["weather"]]
        if key != "tank":
            args[1] = (ROOT / s["group"]).resolve()
        self.proc = subprocess.Popen([EXE, *map(str, args)], cwd=folder, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf8",
                                     errors="replace", creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

    def close(self):
        self.proc.stdin.close()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.proc.stdout.close()
        self.proc.stderr.close()

    def request(self, command, value=0):
        p = self.proc
        timer = threading.Timer(150, p.kill)
        timer.start()
        try:
            if command != "open":
                p.stdin.write(f"{command} {value}\n")
                p.stdin.flush()
            line = p.stdout.readline()
            if not line:
                raise RuntimeError(p.stderr.read().strip() or f"水域进程中断或超时，退出码 {p.wait()}")
            return json.loads(line)
        finally:
            timer.cancel()

    def execute(self, op, value, seq, history, imported):
        if op == "import":
            path, sha = imported
            target = self.folder / f"{seq}.zhws"
            shutil.copyfile(path, target)
            if digest(target) != sha:
                raise ValueError("复制的存档指纹不符")
            result = self.request("restore", seq)
        else:
            if op == "restore":
                verify_frame(self.folder, value, history)
            result = self.request(op, seq if op in ("save", "checkpoint") else value or 0)
        if op in ("save", "checkpoint", "import"):
            result["sha256"] = digest(self.folder / f"{seq}.zhws")
        if "b" in result:
            result["differences"] = [k for k in METRICS if k not in ("mass_error", "stock_m3")
                                     and result["a"][k] != result["b"][k]]
            if not result["stock_ok"]:
                result["differences"].append("stock_m3")
        return result

    def grid(self):
        return self.request("map")
