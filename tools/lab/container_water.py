"""纯容器液态水独立调试台模块（方案 A：纯水文容器、接触边界与双轨对账）。"""
import base64
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
STATE_EXT = ".zzcw"
MAX_IDLE_WORKERS = 8
TEN_YEARS_S = 10.0 * 365.0 * 86400.0
EXTERNAL_PKG_YEAR_DAYS = 336
SOURCES_MANIFEST = json.loads((HERE / "sources.json").read_text(encoding="utf8"))

FILES = {
    "/": ("container.html", "text/html"),
    "/favicon.svg": ("favicon.svg", "image/svg+xml"),
    "/favicon.ico": ("favicon.svg", "image/svg+xml"),
    "/container.css": ("container.css", "text/css"),
    "/container_3d.js": ("container_3d.js", "text/javascript"),
    "/container_2d.js": ("container_2d.js", "text/javascript"),
    "/container_app.js": ("container_app.js", "text/javascript"),
}

SOURCES = {
    "basin-net-stub": {
        "title": "多容器水网 · 边界突发测试桩",
        "containers": 19,
        "doors": 18,
        "horizon_s": TEN_YEARS_S,
        "summary": "含双湖双向倒流、三段阶梯槽、主挡水边界外部冲刷测试桩、侧向分流槽、下渗土层、低洼干盆地、悬崖在途水与封闭移动容器",
    },
    "basin-net-rigid": {
        "title": "多容器水网 · 刚性边界与侧分流",
        "containers": 19,
        "doors": 18,
        "horizon_s": TEN_YEARS_S,
        "summary": "同拓扑 10 年周期外部面通量，主挡水边界设为刚性并开启侧向分流槽，对照低洼干盆地全程 0 积水休眠",
    },
    "pump-loop": {
        "title": "落水驱动回抽闭环",
        "containers": 2,
        "doors": 1,
        "horizon_s": 86400.0,
        "summary": "高位塔盆 → 落水驱动槽 → 低位承接水池 + 机械回抽端口 η=0.55，直观核验重力势能单调耗散、无永动机",
    },
    "stacked-islands": {
        "title": "上下双浮空岛 · 500m 瀑布串联",
        "containers": 7,
        "doors": 8,
        "horizon_s": TEN_YEARS_S,
        "summary": "上岛(510~568m) 与下岛(8~28m) 锁定同一因果组，上岛主边界突发失稳经 500m 瀑布级联唤醒下岛低洼干盆地",
    },
    "island-6068-1": {
        "package_key": "6068-1",
        "title": "外部实测数据 · 6068-1（只读）",
        "containers": 181,
        "doors": 201,
        "horizon_s": 10.0 * EXTERNAL_PKG_YEAR_DAYS * 86400.0,
        "summary": "只读导入 6068-1 标准数据包转译的 181 容器 / 201 接触边界 / 19 独立连通分组水网，支持 10 历年折叠快进与双轨对账",
    },
}

COMPARE = [("compare_tracks", {"horizon": "auto"})]

METRICS = {
    "elapsed_s": ["模拟时刻", "s"],
    "stored_m3": ["域内总存水（含在途）", "m³"],
    "inflight_m3": ["悬崖空中在途水", "m³"],
    "rain_in_m3": ["累计面注入入账", "m³"],
    "external_in_m3": ["累计外部注水", "m³"],
    "point_in_m3": ["累计定点源注入", "m³"],
    "evap_out_m3": ["累计面散失出账", "m³"],
    "deep_seep_out_m3": ["累计深层下渗导出", "m³"],
    "point_out_m3": ["累计定点汇抽取", "m³"],
    "export_m3": ["累计离岛导出", "m³"],
    "mass_residual_m3": ["全域质量守恒残差", "m³"],
    "energy_mj": ["总重力势能", "MJ"],
    "event_count": ["水文事件累计数", "条"],
    "breached_count": ["已失稳边界数", "处"],
    "alarm_count": ["越线激活阈值数", "处"],
}

ACTIONS = {
    "step": "推进一个精细观测步（默认 1.0 s，可选 0.001~60 s）",
    "advance": "折叠快进指定时长（0.001 s ~ 10 年 315360000 s）",
    "run": "连续倍速播放（倍率 s/s，0 表示不限速）",
    "pause": "请求在下一段边界暂停播放",
    "set_door_sill": "调整接触边界门槛高度 {\"door_idx\": int, \"sill_m\": float}",
    "set_door_conductance": "调整接触边界导水开度 {\"door_idx\": int, \"conductance\": float}",
    "set_boundary_stub": "切换外部边界响应桩模式 {\"door_idx\": int, \"mode\": \"rigid\"|\"erodible\"}",
    "flux_override": "切换外部面通量输入 {\"preset\": \"high_flux_24h\"|\"dry_loss_30d\"|\"source_series\"}",
    "set_point_source": "设置容器定点持续源汇 {\"container_idx\": int, \"rate_m3s\": float}（正值持续注入，负值持续抽取，0 关闭）",
    "reshape_container": "重塑容器形状或渗透率 {\"container_idx\": int, \"mode\": \"deepen\"|\"fill_shallow\"|\"widen\"|\"set_seep_rate\", \"amount\": float}",
    "split_container": "按拆前水位守恒拆分容器 {\"container_idx\": int, \"split_ratio\": float, \"sill_offset_m\": float, \"conductance\": float}",
    "add_adjacent_container": "在锚点容器旁新建相连容器（默认盲端，可选再连至另一容器或 OUT）",
    "add_door": "在两个已有容器之间或至外部导出新增接触边界 {\"a_idx\": int, \"b_idx\": int, \"sill_m\": float, \"conductance\": float, \"two_way\": bool}",
    "merge_containers": "二合一合并两个活动容器 {\"keep_idx\": int, \"from_idx\": int}",
    "retire_container": "填平归档干容器（或将残水转至目标）{\"container_idx\": int, \"drain_target_idx\": int}",
    "bucket_op": "封闭移动容器与干坡实验 {\"op\": \"scoop_20l\"|\"cap\"|\"uncap\"|\"pour_10l\"|\"dump_500l\"}",
    "inject_container": "向指定容器单次注水 {\"container_idx\": int, \"volume_m3\": float}",
    "compare_tracks": "执行持续展开轨 vs 折叠快进轨全历史对账（可选 auto / current / short / full_10y）",
    "compare": "从开局运行标准双轨对账（已有操作时先重置）",
    "reset": "重置实验至原始开局初态",
    "save": "保存当前规范状态快照（ZZCW）",
    "restore": "事务式恢复到指定存档序号",
    "archive": "归档为只读实验记录",
    "replay": "在新实验中按完整操作历史原样重跑",
    "fork": "从指定快照序号分支复制出可写新实验",
}

SCHEMA = dict(
    module="纯容器液态水",
    sources=SOURCES,
    metrics=METRICS,
    actions=ACTIONS,
    compare=COMPARE,
    fields="a 为当前折叠轨状态摘要；执行 compare_tracks 后附带 b（持续展开轨摘要）与 compare_summary；完整容器/边界/事件/对账明细通过 GET /api/jobs/{id}/scene（或 /map）读取。",
    verdict="consistent 同时核验全量水文事件顺序与时差、逐容器相对误差(<1e-5)、边界门槛高度差(<1e-6 m)及全域质量守恒残差。",
)


def resolve_exe():
    primary = ROOT / "build-water/zhouzhu_container_water_lab_worker.exe"
    if primary.is_file():
        return primary
    fallback = ROOT / "cmake-build-debug/zhouzhu_container_water_lab_worker.exe"
    return fallback


def resolve_bridge_exe():
    primary = ROOT / "build-water/zhouzhu_container_live_bridge.exe"
    if primary.is_file():
        return primary
    fallback = ROOT / "cmake-build-debug/zhouzhu_container_live_bridge.exe"
    return fallback


DEFAULT_LIVE_PORT = 4194
_WORLD_SLUG_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,63}$")


def _validate_live_port(port):
    try:
        p = int(port)
    except (TypeError, ValueError):
        raise ValueError("实况观察端口须为整数")
    if not 1024 <= p <= 65535:
        raise ValueError("实况观察端口须在 1024..65535 内")
    return p


def _archive_roots():
    roots = []
    env_dir = os.environ.get("ZHOUZHU_WORLD_DATA_DIR", "").strip()
    if env_dir:
        roots.append(Path(env_dir))
    roots.append(ROOT / "build" / "world-data-lab")
    return roots


def _resolve_world_dir(world_slug):
    if not isinstance(world_slug, str) or not _WORLD_SLUG_RE.fullmatch(world_slug):
        raise ValueError("世界存档标识格式非法")
    for base in _archive_roots():
        cand = base / world_slug
        if (cand / "manifest.json").is_file():
            return cand
    raise ValueError(f"未找到世界存档: {world_slug}")


def _live_get_json(port, path_and_query, timeout_s=0.6):
    p = _validate_live_port(port)
    req = Request(f"http://127.0.0.1:{p}{path_and_query}", headers={"Accept": "application/json"})
    with urlopen(req, timeout=timeout_s) as resp:
        return json.loads(resp.read().decode("utf8"))


def observe_live_status(port=DEFAULT_LIVE_PORT):
    p = _validate_live_port(port)
    try:
        data = _live_get_json(p, "/api/live/status", timeout_s=0.6)
        data["connected"] = True
        data["port"] = p
        return data
    except (HTTPError, URLError, OSError, TimeoutError, ValueError):
        return {"connected": False, "port": p, "active_scopes": [], "dormant_scopes": []}


def observe_live_scene(port=DEFAULT_LIVE_PORT, scope=None):
    p = _validate_live_port(port)
    qs = ("?" + urlencode({"scope": scope})) if scope else ""
    try:
        return _live_get_json(p, "/api/live/scene" + qs, timeout_s=2.0)
    except HTTPError as exc:
        raw = exc.read().decode("utf8", errors="replace")
        try:
            err = json.loads(raw).get("error", raw)
        except json.JSONDecodeError:
            err = raw
        raise ValueError(f"实时观察口返回错误: {err}") from exc
    except (URLError, OSError, TimeoutError) as exc:
        raise ValueError(f"未连接到运行中进程 127.0.0.1:{p}") from exc


def _run_bridge_json(args, timeout_s=30):
    exe = resolve_bridge_exe()
    if not exe.is_file():
        raise ValueError("请先构建 zhouzhu_container_live_bridge")
    proc = subprocess.run(
        [str(exe)] + args,
        cwd=ROOT,
        capture_output=True,
        text=True,
        encoding="utf8",
        errors="replace",
        timeout=timeout_s,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    line = proc.stdout.strip().splitlines()[-1] if proc.stdout.strip() else ""
    if not line:
        raise RuntimeError(proc.stderr.strip() or f"桥接程序无输出，退出码 {proc.returncode}")
    data = json.loads(line)
    if proc.returncode != 0 or (isinstance(data, dict) and data.get("ok") is False):
        raise ValueError(data.get("error") or proc.stderr.strip() or "桥接程序拒绝该请求")
    return data


def _optional_island_args():
    try:
        d, _ = resolve_package_dir("6068-1")
        return ["--island-dir", str(d)]
    except ValueError:
        return []


def observe_archives():
    items = []
    seen = set()
    isl_args = _optional_island_args()
    for base in _archive_roots():
        if not base.is_dir():
            continue
        for child in sorted(base.iterdir()):
            if not child.is_dir() or not (child / "manifest.json").is_file():
                continue
            slug = child.name
            if not _WORLD_SLUG_RE.fullmatch(slug) or slug in seen:
                continue
            seen.add(slug)
            try:
                info = _run_bridge_json(["inspect-archive", "--world-dir", str(child)] + isl_args, timeout_s=15)
                items.append({
                    "slug": slug,
                    "display_name": info.get("display_name", slug),
                    "world_id": info.get("world_id", ""),
                    "revision": info.get("revision", 0),
                    "records": info.get("records", []),
                })
            except (ValueError, RuntimeError, OSError, json.JSONDecodeError) as exc:
                items.append({"slug": slug, "display_name": slug, "error": str(exc), "records": []})
    return {"archives": items}


def observe_archive_scene(world_slug, scope_key):
    wdir = _resolve_world_dir(world_slug)
    if not isinstance(scope_key, str) or not 1 <= len(scope_key) <= 128:
        raise ValueError("存档作用域标识非法")
    args = ["export-archive-scene", "--world-dir", str(wdir), "--scope", scope_key] + _optional_island_args()
    return _run_bridge_json(args, timeout_s=30)


def capture_live_snapshot(port=DEFAULT_LIVE_PORT, scope=None):
    p = _validate_live_port(port)
    qs = ("?" + urlencode({"scope": scope})) if scope else ""
    try:
        snap = _live_get_json(p, "/api/live/snapshot" + qs, timeout_s=5.0)
    except (HTTPError, URLError, OSError, TimeoutError) as exc:
        raise ValueError(f"抓取实时快照失败: {exc}") from exc
    preset_id = snap.get("preset_id") or ""
    if preset_id not in SOURCES:
        raise ValueError(f"该实时作用域的预设类型暂不支持转为离线实验: {preset_id}")
    raw = base64.b64decode(snap.get("zzcw_b64") or "")
    if not raw:
        raise ValueError("实时快照载荷为空")
    fd, tmp_name = tempfile.mkstemp(prefix="zz_live_cap_", suffix=".zzcw")
    os.close(fd)
    tmp_path = Path(tmp_name)
    tmp_path.write_bytes(raw)
    sha = digest(tmp_path)
    label = f"live:{p}:{snap.get('scope_id', '')}"
    return preset_id, tmp_path, sha, label


def capture_archive_snapshot(world_slug, scope_key):
    wdir = _resolve_world_dir(world_slug)
    if not isinstance(scope_key, str) or not 1 <= len(scope_key) <= 128:
        raise ValueError("存档作用域标识非法")
    fd, tmp_name = tempfile.mkstemp(prefix="zz_arc_cap_", suffix=".zzcw")
    os.close(fd)
    tmp_path = Path(tmp_name)
    args = ["export-archive-scene", "--world-dir", str(wdir), "--scope", scope_key,
            "--dump-zzcw", str(tmp_path)] + _optional_island_args()
    scene = _run_bridge_json(args, timeout_s=30)
    preset_id = (scene.get("preset") or {}).get("id") or ""
    if preset_id not in SOURCES:
        raise ValueError(f"该存档作用域的预设类型暂不支持转为离线实验: {preset_id}")
    sha = digest(tmp_path)
    label = f"archive:{world_slug}:{scope_key}"
    return preset_id, tmp_path, sha, label


EXE = resolve_exe()


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def verify_frame(folder, seq, events):
    ev = events[seq - 1]
    path = folder / f"{seq}.zzcw"
    if not path.is_file() or digest(path) != ev["sha256"]:
        raise ValueError("存档缺失或指纹不符")
    env_sha = ev.get("env_sha256")
    if env_sha is not None:
        env_file = folder / f"{seq}.env.json"
        if not env_file.is_file() or digest(env_file) != env_sha:
            raise ValueError("存档环境元数据缺失或指纹不符")


def make_import_spec(folder, seq, ev):
    return (folder / f"{seq}.zzcw", ev["sha256"], ev.get("env_sha256"))


def resolve_package_dir(pkg_key="6068-1"):
    if pkg_key not in SOURCES_MANIFEST:
        raise ValueError(f"未在 sources.json 登记外部数据源: {pkg_key}")
    manifest = SOURCES_MANIFEST[pkg_key]
    rel_group = manifest["group"]
    island_num = manifest["island"]
    req_files = (
        "watershed/config.tsv",
        "watershed/weather.bin",
        f"watershed/island-{island_num}.zib",
        f"watershed/island-{island_num}.hydro",
    )
    expected_shas = manifest.get("sha256", {})

    def check_dir(base_dir):
        file_shas = {}
        for rel in req_files:
            fp = base_dir / rel
            if not fp.is_file():
                raise ValueError(f"外部只读数据文件缺失: {fp}")
            actual = digest(fp)
            exp = expected_shas.get(rel)
            if exp and actual != exp:
                raise ValueError(f"外部只读数据文件 {rel} 指纹不符")
            file_shas[rel] = actual
        return base_dir.resolve(), file_shas

    env_val = os.environ.get("ZHOUZHU_ISLAND_6068_DIR", "").strip() if pkg_key == "6068-1" else ""
    if env_val:
        cand = Path(env_val)
        if not cand.is_dir():
            raise ValueError(f"ZHOUZHU_ISLAND_6068_DIR 目录不存在: {cand}")
        return check_dir(cand)

    candidates = [
        ROOT / rel_group,
        ROOT.parent / "Zhouzhu" / rel_group,
    ]
    last_err = None
    for cand in candidates:
        if cand.is_dir():
            try:
                return check_dir(cand)
            except ValueError as exc:
                last_err = exc
    if last_err is not None:
        raise last_err
    raise ValueError(f"未找到只读数据包 {pkg_key} 目录（期望位于 {rel_group}）")


def identity(key):
    if key not in SOURCES:
        raise ValueError("未知预设工况")
    exe = resolve_exe()
    if not exe.is_file():
        raise ValueError("请先构建 zhouzhu_container_water_lab_worker")
    res = dict(source=SOURCES[key], worker_sha256=digest(exe))
    if "package_key" in SOURCES[key]:
        _, file_shas = resolve_package_dir(SOURCES[key]["package_key"])
        res["island_sha256"] = file_shas
    return res


def run_step(requested):
    rate = float(requested) if isinstance(requested, (int, float)) and requested > 0 else 86400.0
    dt = max(1.0, min(TEN_YEARS_S, rate * 0.125))
    return ("advance", dt)


def _is_num(x):
    return type(x) in (int, float) and math.isfinite(x)


def _is_int(x):
    return type(x) is int and -2147483647 <= x <= 2147483647


def plan(action, value, events):
    if action not in ACTIONS:
        raise ValueError("未知操作")

    if action in ("pause", "reset", "save", "archive", "replay"):
        if value is not None:
            raise ValueError("该操作不接受多余参数")
        return [(action, None)]

    if action == "compare":
        if value is not None:
            raise ValueError("compare 不接受参数，指定范围请用 compare_tracks")
        return ([("reset", None)] if len(events) > 1 else []) + COMPARE

    if action == "step":
        if value is None:
            return [("step", 1.0)]
        if not _is_num(value) or not 0.001 <= float(value) <= 60.0:
            raise ValueError("step 步长须在 0.001 ~ 60 秒之间")
        return [("step", float(value))]

    if action == "advance":
        dt = value.get("dt") if isinstance(value, dict) and set(value) == {"dt"} else value
        if not _is_num(dt) or not 0.001 <= float(dt) <= TEN_YEARS_S:
            raise ValueError("advance 时长须在 0.001 秒 ~ 10 年之间")
        return [("advance", float(dt))]

    if action == "run":
        if not _is_num(value) or not (value == 0 or 0.1 <= float(value) <= 30.0 * 86400.0):
            raise ValueError("run 倍速须为 0 或 0.1 ~ 2592000 秒/秒")
        return [("run", float(value))]

    if action in ("restore", "fork"):
        if not _is_int(value) or not 1 <= value <= len(events) or "sha256" not in events[value - 1]:
            raise ValueError("需指定有效 ZZCW 快照序号")
        return [(action, value)]

    if action == "set_door_sill":
        if (not isinstance(value, dict) or set(value) != {"door_idx", "sill_m"}
                or not _is_int(value["door_idx"]) or value["door_idx"] < 0
                or not _is_num(value["sill_m"]) or not -500.0 <= float(value["sill_m"]) <= 5000.0):
            raise ValueError(ACTIONS[action])
        return [(action, {"door_idx": value["door_idx"], "sill_m": float(value["sill_m"])})]

    if action == "set_door_conductance":
        if (not isinstance(value, dict) or set(value) != {"door_idx", "conductance"}
                or not _is_int(value["door_idx"]) or value["door_idx"] < 0
                or not _is_num(value["conductance"]) or not 0.0 <= float(value["conductance"]) <= 10000.0):
            raise ValueError(ACTIONS[action])
        return [(action, {"door_idx": value["door_idx"], "conductance": float(value["conductance"])})]

    if action == "set_boundary_stub":
        if (not isinstance(value, dict) or set(value) != {"door_idx", "mode"}
                or not _is_int(value["door_idx"]) or value["door_idx"] < 0
                or value["mode"] not in ("rigid", "erodible")):
            raise ValueError(ACTIONS[action])
        return [(action, {"door_idx": value["door_idx"], "mode": value["mode"]})]

    if action == "flux_override":
        preset = value.get("preset") if isinstance(value, dict) and set(value) == {"preset"} else value
        if preset not in ("high_flux_24h", "dry_loss_30d", "source_series"):
            raise ValueError(ACTIONS[action])
        return [(action, {"preset": preset})]

    if action == "set_point_source":
        if (not isinstance(value, dict) or set(value) != {"container_idx", "rate_m3s"}
                or not _is_int(value["container_idx"]) or value["container_idx"] < 0
                or not _is_num(value["rate_m3s"]) or not -1.0e5 <= float(value["rate_m3s"]) <= 1.0e5):
            raise ValueError(ACTIONS[action])
        return [(action, {"container_idx": value["container_idx"], "rate_m3s": float(value["rate_m3s"])})]

    if action == "reshape_container":
        if (not isinstance(value, dict) or set(value) != {"container_idx", "mode", "amount"}
                or not _is_int(value["container_idx"]) or value["container_idx"] < 0
                or value["mode"] not in ("deepen", "fill_shallow", "widen", "set_seep_rate")
                or not _is_num(value["amount"])):
            raise ValueError(ACTIONS[action])
        amt = float(value["amount"])
        if value["mode"] == "set_seep_rate":
            if not 0.0 <= amt <= 1.0e-2:
                raise ValueError("底面渗透率须在 [0, 0.01] m/s 内")
        elif amt <= 0.0:
            raise ValueError(ACTIONS[action])
        return [(action, {"container_idx": value["container_idx"], "mode": value["mode"], "amount": amt})]

    if action == "split_container":
        if (not isinstance(value, dict) or not {"container_idx"} <= set(value) <= {"container_idx", "split_ratio", "sill_offset_m", "conductance"}
                or not _is_int(value["container_idx"]) or value["container_idx"] < 0):
            raise ValueError(ACTIONS[action])
        sr = float(value.get("split_ratio", 0.5))
        so = float(value.get("sill_offset_m", 0.5))
        cd = float(value.get("conductance", 8.0))
        if not (_is_num(sr) and 0.15 <= sr <= 0.85 and _is_num(so) and -50.0 <= so <= 200.0 and _is_num(cd) and 0.0 <= cd <= 10000.0):
            raise ValueError(ACTIONS[action])
        return [(action, {"container_idx": value["container_idx"], "split_ratio": sr, "sill_offset_m": so, "conductance": cd})]

    if action == "add_adjacent_container":
        allowed = {
            "anchor_idx", "sill_m", "bed_offset_m", "capacity_m3", "seep_rate_ms",
            "conductance", "two_way", "second_target_idx", "second_sill_m",
            "second_conductance", "second_two_way", "rain_area_shift_m2",
        }
        if (not isinstance(value, dict) or not {"anchor_idx", "sill_m"} <= set(value) <= allowed
                or not _is_int(value["anchor_idx"]) or value["anchor_idx"] < 0
                or not _is_num(value["sill_m"]) or not -500.0 <= float(value["sill_m"]) <= 5000.0):
            raise ValueError(ACTIONS[action])
        payload = {"anchor_idx": value["anchor_idx"], "sill_m": float(value["sill_m"])}
        for key, lo, hi, default in (
            ("bed_offset_m", -100.0, 100.0, -0.5),
            ("capacity_m3", 10.0, 1.0e9, 20000.0),
            ("seep_rate_ms", 0.0, 1.0e-2, 0.0),
            ("conductance", 0.0, 10000.0, 12.0),
            ("second_conductance", 0.0, 10000.0, 12.0),
            ("rain_area_shift_m2", 0.0, 1.0e9, 0.0),
        ):
            v = float(value.get(key, default))
            if not (_is_num(v) and lo <= v <= hi):
                raise ValueError(f"参数 {key} 超出范围")
            payload[key] = v
        if "second_sill_m" in value and value["second_sill_m"] is not None:
            ss = float(value["second_sill_m"])
            if not (_is_num(ss) and -500.0 <= ss <= 5000.0):
                raise ValueError("参数 second_sill_m 超出范围")
            payload["second_sill_m"] = ss
        for key, default in (("two_way", True), ("second_two_way", True)):
            bv = value.get(key, default)
            if type(bv) is not bool:
                raise ValueError(f"参数 {key} 须为布尔值")
            payload[key] = bv
        sec_t = value.get("second_target_idx", -2)
        if not (_is_int(sec_t) and sec_t >= -2):
            raise ValueError("参数 second_target_idx 非法")
        payload["second_target_idx"] = sec_t
        return [(action, payload)]

    if action == "add_door":
        if (not isinstance(value, dict) or not {"a_idx", "b_idx", "sill_m"} <= set(value) <= {"a_idx", "b_idx", "sill_m", "conductance", "two_way"}
                or not _is_int(value["a_idx"]) or value["a_idx"] < 0
                or not _is_int(value["b_idx"]) or value["b_idx"] < -1
                or not _is_num(value["sill_m"]) or not -500.0 <= float(value["sill_m"]) <= 5000.0):
            raise ValueError(ACTIONS[action])
        cd = float(value.get("conductance", 10.0))
        tw = value.get("two_way", value["b_idx"] >= 0)
        if not (_is_num(cd) and 0.0 <= cd <= 10000.0 and type(tw) is bool):
            raise ValueError(ACTIONS[action])
        return [(action, {"a_idx": value["a_idx"], "b_idx": value["b_idx"], "sill_m": float(value["sill_m"]), "conductance": cd, "two_way": tw})]

    if action == "merge_containers":
        if (not isinstance(value, dict) or set(value) != {"keep_idx", "from_idx"}
                or not _is_int(value["keep_idx"]) or value["keep_idx"] < 0
                or not _is_int(value["from_idx"]) or value["from_idx"] < 0
                or value["keep_idx"] == value["from_idx"]):
            raise ValueError(ACTIONS[action])
        return [(action, {"keep_idx": value["keep_idx"], "from_idx": value["from_idx"]})]

    if action == "retire_container":
        if (not isinstance(value, dict) or not {"container_idx"} <= set(value) <= {"container_idx", "drain_target_idx"}
                or not _is_int(value["container_idx"]) or value["container_idx"] < 0):
            raise ValueError(ACTIONS[action])
        dst = value.get("drain_target_idx", -1)
        if not (_is_int(dst) and dst >= -1):
            raise ValueError(ACTIONS[action])
        return [(action, {"container_idx": value["container_idx"], "drain_target_idx": dst})]

    if action == "bucket_op":
        bop = value.get("op") if isinstance(value, dict) and set(value) == {"op"} else value
        if bop not in ("scoop_20l", "cap", "uncap", "pour_10l", "dump_500l"):
            raise ValueError(ACTIONS[action])
        return [(action, {"op": bop})]

    if action == "inject_container":
        if (not isinstance(value, dict) or set(value) != {"container_idx", "volume_m3"}
                or not _is_int(value["container_idx"]) or value["container_idx"] < 0
                or not _is_num(value["volume_m3"]) or not 0.0 < float(value["volume_m3"]) <= 5.0e6):
            raise ValueError(ACTIONS[action])
        return [(action, {"container_idx": value["container_idx"], "volume_m3": float(value["volume_m3"])})]

    if action == "compare_tracks":
        if value is None:
            hz = "auto"
        elif isinstance(value, str):
            hz = value
        elif isinstance(value, dict) and set(value) <= {"horizon"}:
            hz = value.get("horizon", "auto")
        else:
            raise ValueError(ACTIONS[action])
        if hz not in ("auto", "current", "short", "full_10y"):
            raise ValueError("双轨对账范围仅支持 auto / current / short / full_10y")
        return [(action, {"horizon": hz})]

    raise ValueError("未知操作")


class Worker:
    def __init__(self, folder, key):
        self.folder = Path(folder)
        exe = resolve_exe()
        if not exe.is_file():
            raise ValueError("请先构建 zhouzhu_container_water_lab_worker")
        cmd = [str(exe), "--preset", key]
        if "package_key" in SOURCES[key]:
            pkg_dir, _ = resolve_package_dir(SOURCES[key]["package_key"])
            cmd.extend(["--island-dir", str(pkg_dir)])
        self.proc = subprocess.Popen(
            cmd,
            cwd=self.folder,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            encoding="utf8",
            errors="replace",
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        self._initial_open = None

    def close(self):
        if self.proc.stdin and not self.proc.stdin.closed:
            self.proc.stdin.close()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        if self.proc.stdout:
            self.proc.stdout.close()
        if self.proc.stderr:
            self.proc.stderr.close()

    def _read_line(self):
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read().strip() if self.proc.stderr else ""
            raise RuntimeError(err or f"纯容器水工作进程中断或超时，退出码 {self.proc.wait()}")
        res = json.loads(line)
        if isinstance(res, dict) and res.get("ok") is False:
            raise ValueError(res.get("error") or "工作进程拒绝该操作")
        return res

    def request(self, payload):
        p = self.proc
        timer = threading.Timer(150, p.kill)
        timer.start()
        try:
            if payload.get("op") == "open" and self._initial_open is None:
                self._initial_open = True
                return self._read_line()
            p.stdin.write(json.dumps(payload, ensure_ascii=False, allow_nan=False, separators=(",", ":")) + "\n")
            p.stdin.flush()
            return self._read_line()
        finally:
            timer.cancel()

    def execute(self, op, value, seq, history, imported):
        if op == "import":
            zpath, sha, env_sha = imported
            target = self.folder / f"{seq}.zzcw"
            shutil.copyfile(zpath, target)
            if digest(target) != sha:
                raise ValueError("复制的 ZZCW 快照指纹不符")
            src_env = zpath.with_suffix(".env.json")
            dst_env = self.folder / f"{seq}.env.json"
            if env_sha is not None:
                if not src_env.is_file():
                    raise ValueError("源快照环境元数据缺失")
                shutil.copyfile(src_env, dst_env)
                if digest(dst_env) != env_sha:
                    raise ValueError("复制的快照环境元数据指纹不符")
            result = self.request({"op": "restore", "seq": seq})
        elif op in ("open", "reset"):
            result = self.request({"op": op})
        elif op in ("advance", "step"):
            result = self.request({"op": op, "dt": float(value)})
        elif op == "save":
            result = self.request({"op": "save", "seq": seq})
        elif op == "restore":
            verify_frame(self.folder, value, history)
            result = self.request({"op": "restore", "seq": int(value)})
        elif op == "set_door_sill":
            result = self.request({"op": op, "door_idx": value["door_idx"], "sill_m": value["sill_m"]})
        elif op == "set_door_conductance":
            result = self.request({"op": op, "door_idx": value["door_idx"], "conductance": value["conductance"]})
        elif op == "set_boundary_stub":
            result = self.request({"op": op, "door_idx": value["door_idx"], "mode": value["mode"]})
        elif op == "flux_override":
            result = self.request({"op": op, "preset": value["preset"]})
        elif op == "set_point_source":
            result = self.request({"op": op, "container_idx": value["container_idx"], "rate_m3s": value["rate_m3s"]})
        elif op == "reshape_container":
            result = self.request({"op": op, **value})
        elif op == "split_container":
            result = self.request({"op": op, **value})
        elif op == "add_adjacent_container":
            result = self.request({"op": op, **value})
        elif op == "add_door":
            result = self.request({"op": op, **value})
        elif op == "merge_containers":
            result = self.request({"op": op, **value})
        elif op == "retire_container":
            result = self.request({"op": op, **value})
        elif op == "bucket_op":
            result = self.request({"op": op, "bucket_op": value["op"]})
        elif op == "inject_container":
            result = self.request({"op": op, "container_idx": value["container_idx"], "volume_m3": value["volume_m3"]})
        elif op == "compare_tracks":
            hz = value["horizon"] if isinstance(value, dict) else "auto"
            result = self.request({"op": op, "horizon": hz})
        else:
            raise ValueError(f"未定义工作进程动作 {op}")

        if op in ("save", "import"):
            result["sha256"] = digest(self.folder / f"{seq}.zzcw")
            env_file = self.folder / f"{seq}.env.json"
            if env_file.is_file():
                result["env_sha256"] = digest(env_file)
        return result

    def grid(self):
        return self.request({"op": "scene"})
