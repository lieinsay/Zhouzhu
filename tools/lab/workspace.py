"""本机实验工作区。后台线程独占可写域，HTTP 只读最后一次发布的结果。"""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import json
from pathlib import Path
import threading
import time
import uuid


def now():
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def write_json(path, data):
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(data, ensure_ascii=False, allow_nan=False, separators=(",", ":")), encoding="utf8")
    temp.replace(path)


class Workspace:
    def __init__(self, module, root):
        self.module = module
        self.root = Path(root)
        self.root.mkdir(parents=True, exist_ok=True)
        self.lock = threading.RLock()
        self.executor = ThreadPoolExecutor(max_workers=3)
        self.workers = {}
        self.stops = {}
        self.records = {}
        self.closing = False
        for path in sorted(self.root.glob("*/record.json")):
            record = json.loads(path.read_text(encoding="utf8"))
            if record["id"] == path.parent.name and uuid.UUID(hex=record["id"]).hex == record["id"]:
                record.update(readonly=True)
                self.records[record["id"]] = record

    def close(self):
        with self.lock:
            self.closing = True
            for stop in self.stops.values():
                stop.set()
        self.executor.shutdown(wait=True)
        for worker in self.workers.values():
            worker.close()

    def get(self, key, grid=False, saved=None):
        with self.lock:
            r = self.records[key]
            if grid:
                seq = r.get("grid_seq")
                if not seq:
                    raise ValueError("尚无已发布地图")
                if saved is not None:
                    if not 1 <= saved <= seq or "sha256" not in r["events"][saved-1]:
                        raise ValueError("只能查询已发布的存档地图")
                    seq = saved
                return json.loads((self.root / key / f"map-{seq}.json").read_text(encoding="utf8"))
            return dict(r, events=r["events"].copy(), tasks=r.get("tasks", []).copy())

    def listing(self):
        with self.lock:
            fields = ("id", "source", "mode", "created", "readonly", "task", "status", "rev",
                      "progress", "consistent", "error", "elapsed_s", "updated")
            return sorted(({k: r.get(k) for k in fields} for r in self.records.values()),
                          key=lambda r: r["created"], reverse=True)

    def _release(self, key):
        self.records[key]["readonly"] = True
        worker = self.workers.pop(key, None)
        if worker:
            self.executor.submit(worker.close)

    def _new(self, key, mode, parent=None):
        if not isinstance(key, str) or key not in self.module.SOURCES or mode not in ("view", "edit", "compare"):
            raise ValueError("未知登记样本或模式")
        if len(self.stops) >= 3:
            raise ValueError("已有三个后台任务，请稍后再试")
        uid = uuid.uuid4().hex
        (self.root / uid).mkdir()
        r = dict(id=uid, source=key, mode=mode, created=now(), rev=0, events=[], readonly=mode == "view",
                 parent=parent, status="ready", consistent=None)
        self.records[uid] = r
        return r

    def submit(self, body):
        if not isinstance(body, dict) or set(body) - {"source", "mode", "id", "action", "value", "rev"}:
            raise ValueError("未知请求字段")
        with self.lock:
            if self.closing:
                raise ValueError("服务正在关闭")
            expected = imported = None
            if "source" in body:
                if set(body) - {"source", "mode"}:
                    raise ValueError("创建实验字段错误")
                mode = body.get("mode", "edit")
                r = self._new(body["source"], mode)
                action, value = mode, None
                plan = [("open", None)] + (self.module.COMPARE if mode == "compare" else [])
            else:
                key, action, value = body.get("id"), body.get("action"), body.get("value")
                if not isinstance(key, str) or not isinstance(action, str) or "mode" in body:
                    raise ValueError("操作缺少实验或动作")
                r = self.records[key]
                if type(body.get("rev")) != int or body["rev"] != r["rev"]:
                    raise ValueError("实验已更新，请刷新后再操作")
                plan = self.module.plan(action, value, r["events"])
                if action == "pause" and key in self.stops and not r["readonly"]:
                    self.stops[key].set()
                    r["phase"] = "等待当前段完成"
                    return self.get(key)
                if key in self.stops or action == "pause":
                    raise ValueError("任务冲突或已暂停")
                if action in ("replay", "fork"):
                    if not r["events"]:
                        raise ValueError("没有可用的接受帧")
                    expected = r["identity"]
                    ext = getattr(self.module, "STATE_EXT", ".zhws")
                    make_imp = getattr(self.module, "make_import_spec",
                                       lambda folder, seq, ev: (folder / f"{seq}{ext}", ev["sha256"]))
                    if action == "fork":
                        plan = [("open", None), ("import", None)]
                        imported = make_imp(self.root / key, value, r["events"][value-1])
                    else:
                        plan = [(e["op"], e["value"]) for e in r["events"]]
                        for e in r["events"]:
                            if e["op"] == "import":
                                imported = make_imp(self.root / key, e["seq"], e)
                    r = self._new(r["source"], "edit", key)
                elif r["readonly"]:
                    raise ValueError("现场或归档只读，可在新实验重跑或从存档复制")
                elif action == "restore":
                    self.module.verify_frame(self.root / key, value, r["events"])
                elif action == "archive":
                    self._release(key)
                    r["rev"] += 1
                    write_json(self.root / key / "record.json", r)
                    return self.get(key)
            uid = r["id"]
            if len(r["events"]) + len(plan) > 5000:
                raise ValueError("已达实验记录上限，请从接受帧另开实验")
            self.stops[uid] = stop = threading.Event()
            r.update(rev=r["rev"] + 1, task=action, status="running", phase="准备", updated=now(), wall_ms=None,
                     progress=0, error=None, requested=value, actual_rate=None)
            self.executor.submit(self._run, r, plan, stop, expected, imported)
            return self.get(uid)

    def import_external(self, source_key, zzcw_path, sha256, origin_label=None):
        """将只读观察抓取到的外部 ZZCW 快照同步拷贝进新实验目录，并启动后台导入。"""
        import shutil
        with self.lock:
            if self.closing:
                raise ValueError("服务正在关闭")
            r = self._new(source_key, "edit", origin_label)
            uid = r["id"]
            staged = self.root / uid / "_captured.zzcw"
            shutil.copyfile(zzcw_path, staged)
            plan = [("open", None), ("import", None)]
            imported = (staged, sha256, None)
            self.stops[uid] = stop = threading.Event()
            r.update(rev=r["rev"] + 1, task="capture", status="running", phase="抓取现场", updated=now(),
                     wall_ms=None, progress=0, error=None, requested=origin_label, actual_rate=None)
            self.executor.submit(self._run, r, plan, stop, None, imported)
            return self.get(uid)

    def _run(self, r, plan, stop, expected, imported):
        uid, key = r["id"], r["source"]
        folder = self.root / uid
        worker = self.workers.get(uid)
        start = time.perf_counter()
        submitted, previous_grid = r["updated"], r.get("grid_seq")
        running = r["task"] == "run"
        status, error = "completed", None
        advanced = 0.
        try:
            if not worker:
                identity = self.module.identity(key)
                if expected and identity != expected:
                    raise ValueError("原实验与当前输入或求解器指纹不一致，保留原记录")
                with self.lock:
                    r["identity"] = identity
                    r["phase"] = "装载开局"
                worker = self.module.Worker(folder, key)
            count = 5000 - len(r["events"]) if running else len(plan)
            run_step = getattr(self.module, "run_step", lambda req: ("advance", .125))
            last_grid = 0
            for index in range(count):
                if stop.is_set() and r["events"]:
                    status = "paused"
                    break
                op, value = run_step(r["requested"]) if running else plan[index]
                seq = len(r["events"]) + 1
                with self.lock:
                    r["phase"] = op
                before = time.perf_counter()
                data = worker.execute(op, value, seq, r["events"], imported)
                event = dict(seq=seq, op=op, value=value, at=now(), task_rev=r["rev"], task=r["task"],
                             requested=r["requested"], wall_ms=(time.perf_counter()-before)*1000, **data)
                if op in ("advance", "step", "macro", "compare_tracks"):
                    advanced += max(0., data["a"]["elapsed_s"] - r.get("elapsed_s", 0.))
                with self.lock:
                    r["events"].append(event)
                    if data.get("consistent") is False:
                        r["consistent"] = False
                    elif "consistent" in data and r["consistent"] is None:
                        r["consistent"] = True
                    r.update(elapsed_s=data["a"]["elapsed_s"], updated=event["at"],
                             progress=None if running else (index+1)/count,
                             actual_rate=advanced / max(.000001, time.perf_counter()-start))
                if index+1 == count or time.perf_counter() - last_grid > .6 or "sha256" in data:
                    self._publish_map(worker, folder, r, seq, previous_grid)
                    last_grid = time.perf_counter()
                if running and r["requested"]:
                    stop.wait(max(0, advanced/r["requested"] - (time.perf_counter()-start)))
            if r["events"] and r.get("grid_seq") != len(r["events"]):
                self._publish_map(worker, folder, r, len(r["events"]), previous_grid)
            if running and status != "paused":
                status = "limit"
        except Exception as exc:
            status, error = "failed", str(exc)
        with self.lock:
            if worker and (error or r["readonly"] or self.closing):
                self.workers.pop(uid, None)
                if self.closing:
                    worker.close()
                else:
                    self.executor.submit(worker.close)
            elif worker:
                self.workers[uid] = worker
                # 新输入成功后才收起旧副本，活动任务不会被挤掉。
                idle = [k for k in self.workers if k not in self.stops]
                max_idle = getattr(self.module, "MAX_IDLE_WORKERS", 3)
                if len(self.workers) > max_idle and idle:
                    self._release(min(idle, key=lambda k: self.records[k]["updated"]))
            if error:
                r["readonly"] = True
            wall = time.perf_counter()-start
            r.update(status=status, phase=None, error=error, wall_ms=wall*1000, updated=now(),
                     actual_rate=advanced/max(.000001, wall))
            r.setdefault("tasks", []).append(dict(submitted=submitted, finished=r["updated"], rev=r["rev"],
                action=r["task"], requested=r["requested"], status=status, through=len(r["events"]),
                wall_ms=r["wall_ms"], actual_rate=r["actual_rate"], error=error))
            self.stops.pop(uid)
            try:
                write_json(folder / "record.json", r)
                if previous_grid and previous_grid != r.get("grid_seq"):
                    self._discard_map(folder, r, previous_grid)
            except OSError as exc:
                r.update(status="failed", error=f"记录写入失败 {exc}")

    def _publish_map(self, worker, folder, r, seq, previous_grid):
        grid = worker.grid()
        write_json(folder / f"map-{seq}.json", dict(seq=seq, **grid))
        with self.lock:
            old = r.get("grid_seq")
            r["grid_seq"] = seq
        if old and old != previous_grid:
            self._discard_map(folder, r, old)

    @staticmethod
    def _discard_map(folder, r, seq):
        if "sha256" not in r["events"][seq-1]:
            (folder / f"map-{seq}.json").unlink(missing_ok=True)
