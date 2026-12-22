"""Persistent library and slot binding storage for Zhouzhu Asset Hub."""

from __future__ import annotations

import hashlib
import io
import json
import os
import re
import shutil
import threading
import uuid
import wave
import zipfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

from .config import (
    ASSET_TYPES,
    AUDIO_EXTS,
    IMAGE_EXTS,
    MODEL_EXTS,
    SOURCE_MODEL_EXTS,
    classify_extension,
    default_slot_params,
    detect_pbr_channel,
)

try:
    from PIL import Image  # type: ignore
except ImportError:  # pragma: no cover - optional dependency
    Image = None

TYPE_DIRS = {
    "image": "images",
    "material": "materials",
    "model": "models",
    "audio": "audio",
}


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def sanitize_filename(name: str, fallback: str = "file") -> str:
    base = Path(name).name.strip()
    if not base:
        base = fallback
    stem = Path(base).stem
    suffix = Path(base).suffix.lower()
    clean_stem = re.sub(r"[^\w\-\u4e00-\u9fff]+", "_", stem, flags=re.UNICODE).strip("._-")
    if not clean_stem:
        clean_stem = fallback
    clean_stem = clean_stem[:72]
    clean_suffix = re.sub(r"[^a-z0-9.]", "", suffix)
    return f"{clean_stem}{clean_suffix}"


def make_id(prefix: str, hint: str = "") -> str:
    slug = re.sub(r"[^a-z0-9]+", "_", hint.lower()).strip("_")[:24]
    short = uuid.uuid4().hex[:6]
    if slug:
        return f"{prefix}_{slug}_{short}"
    return f"{prefix}_{short}"


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def probe_file_meta(data: bytes, filename: str, asset_type: str) -> dict[str, Any]:
    ext = Path(filename).suffix.lower()
    meta: dict[str, Any] = {
        "sizeBytes": len(data),
        "format": ext.lstrip("."),
        "sha256": sha256_bytes(data),
    }
    if asset_type in ("image", "material") and Image is not None and ext != ".svg":
        try:
            with Image.open(io.BytesIO(data)) as img:
                meta["width"], meta["height"] = img.size
                meta["mode"] = img.mode
                meta["hasAlpha"] = "A" in img.getbands() or "transparency" in img.info
        except Exception:
            pass
    elif asset_type == "audio" and ext == ".wav":
        try:
            with wave.open(io.BytesIO(data), "rb") as wf:
                frames = wf.getnframes()
                rate = wf.getframerate()
                meta["channels"] = wf.getnchannels()
                meta["sampleRate"] = rate
                if rate > 0:
                    meta["durationSec"] = round(frames / float(rate), 3)
        except Exception:
            pass
    return meta


def common_display_name(filenames: list[str], fallback: str = "未命名素材") -> str:
    if not filenames:
        return fallback
    stems = [Path(f).stem for f in filenames]
    if len(stems) == 1:
        cleaned = re.sub(r"[_\-]+", " ", stems[0]).strip()
        return cleaned or fallback
    # Strip trailing PBR channel words to find shared material base name
    stripped = [
        re.sub(
            r"([_\-\s.])(albedo|basecolor|base_color|color|col|diffuse|diff|normalgl|normaldx|normal|nor|nrm|roughness|rough|rgh|metallic|metal|met|ao|occ|occlusion|displacement|disp|height|bump|1k|2k|4k|8k|jpg|png)+$",
            "",
            s,
            flags=re.IGNORECASE,
        ).strip(" _-.")
        for s in stems
    ]
    non_empty = [s for s in stripped if s]
    if non_empty:
        prefix = os.path.commonprefix(non_empty).strip(" _-.")
        if len(prefix) >= 2:
            return re.sub(r"[_\-]+", " ", prefix)
        return re.sub(r"[_\-]+", " ", non_empty[0])
    return re.sub(r"[_\-]+", " ", stems[0]) or fallback


class AssetHubStore:
    """Thread-safe local JSON + human-readable filesystem asset store."""

    def __init__(self, hub_root: Path, project_root: Path) -> None:
        self.hub_root = Path(hub_root).resolve()
        self.project_root = Path(project_root).resolve()
        self.library_dir = self.hub_root / "library"
        self.workspace_dir = self.hub_root / "workspace"
        self.state_path = self.workspace_dir / "hub.json"
        self._lock = threading.RLock()
        self._ensure_dirs()
        self._state = self._load_state()

    def _ensure_dirs(self) -> None:
        self.workspace_dir.mkdir(parents=True, exist_ok=True)
        for sub in (*TYPE_DIRS.values(), "trash"):
            (self.library_dir / sub).mkdir(parents=True, exist_ok=True)

    def _default_state(self) -> dict[str, Any]:
        return {
            "schemaVersion": 1,
            "updatedAt": utc_now(),
            "assets": [],
            "customSlots": [],
            "bindings": {},
            "history": {},
            "lastSync": None,
        }

    def _load_state(self) -> dict[str, Any]:
        if not self.state_path.exists():
            state = self._default_state()
            self._save_state_unlocked(state)
            return state
        try:
            data = json.loads(self.state_path.read_text(encoding="utf-8"))
        except Exception:
            backup = self.workspace_dir / f"hub.corrupt.{uuid.uuid4().hex[:6]}.json"
            shutil.copy2(self.state_path, backup)
            data = self._default_state()
        defaults = self._default_state()
        for key, val in defaults.items():
            data.setdefault(key, val)
        return data

    def _save_state_unlocked(self, state: dict[str, Any]) -> None:
        state["updatedAt"] = utc_now()
        tmp_path = self.workspace_dir / f".hub.json.tmp.{os.getpid()}.{uuid.uuid4().hex[:6]}"
        payload = json.dumps(state, ensure_ascii=False, indent=2)
        tmp_path.write_text(payload, encoding="utf-8")
        os.replace(tmp_path, self.state_path)

    def snapshot(self) -> dict[str, Any]:
        with self._lock:
            return json.loads(json.dumps(self._state))

    def resolve_library_path(self, rel_path: str) -> Path | None:
        if not rel_path or rel_path.startswith(("/", "\\")):
            return None
        candidate = (self.library_dir / rel_path).resolve()
        try:
            candidate.relative_to(self.library_dir)
        except ValueError:
            return None
        return candidate

    def _write_library_file(self, folder_rel: str, filename: str, data: bytes) -> str:
        safe_name = sanitize_filename(filename)
        target_dir = self.library_dir / folder_rel
        target_dir.mkdir(parents=True, exist_ok=True)
        target = target_dir / safe_name
        if target.exists():
            stem = target.stem
            suffix = target.suffix
            target = target_dir / f"{stem}_{uuid.uuid4().hex[:4]}{suffix}"
        target.write_bytes(data)
        return target.relative_to(self.library_dir).as_posix()

    def list_assets(self, include_trashed: bool = False) -> list[dict[str, Any]]:
        with self._lock:
            items = self._state["assets"]
            if include_trashed:
                return json.loads(json.dumps(items))
            return json.loads(json.dumps([a for a in items if not a.get("trashed")]))

    def get_asset(self, asset_id: str) -> dict[str, Any] | None:
        with self._lock:
            for asset in self._state["assets"]:
                if asset["id"] == asset_id:
                    return json.loads(json.dumps(asset))
            return None

    def _create_single_asset_unlocked(
        self,
        *,
        asset_type: str,
        name: str,
        primary_filename: str,
        primary_bytes: bytes,
        extra_files: dict[str, tuple[str, bytes]] | None = None,
        source_files: list[tuple[str, bytes]] | None = None,
        license_id: str = "cc0",
        author: str = "",
        source_url: str = "",
        stage: str = "free_kitbash",
        tags: list[str] | None = None,
        notes: str = "",
    ) -> dict[str, Any]:
        prefix = {"image": "img", "material": "mat", "model": "mdl", "audio": "aud"}[asset_type]
        asset_id = make_id(prefix, Path(primary_filename).stem)
        folder_rel = f"{TYPE_DIRS[asset_type]}/{asset_id}"

        files_map: dict[str, str] = {}
        if asset_type == "material":
            if extra_files:
                for channel, (fname, raw) in extra_files.items():
                    files_map[channel] = self._write_library_file(folder_rel, fname, raw)
            primary_channel = "albedo" if "albedo" in files_map else next(iter(files_map), "albedo")
            if primary_channel not in files_map:
                files_map[primary_channel] = self._write_library_file(folder_rel, primary_filename, primary_bytes)
            primary_rel = files_map[primary_channel]
        else:
            primary_rel = self._write_library_file(folder_rel, primary_filename, primary_bytes)
            files_map["main"] = primary_rel
            if extra_files:
                for key, (fname, raw) in extra_files.items():
                    files_map[key] = self._write_library_file(folder_rel, fname, raw)

        saved_sources: list[dict[str, str]] = []
        if source_files:
            for sf_name, sf_bytes in source_files:
                rel = self._write_library_file(f"{folder_rel}/source", sf_name, sf_bytes)
                saved_sources.append({"name": Path(sf_name).name, "path": rel})

        meta = probe_file_meta(primary_bytes, primary_filename, asset_type)
        if asset_type == "material":
            meta["channels"] = sorted(files_map.keys())

        now = utc_now()
        clean_tags = sorted({t.strip() for t in (tags or []) if t and t.strip()})
        record: dict[str, Any] = {
            "id": asset_id,
            "name": name.strip() or common_display_name([primary_filename]),
            "type": asset_type,
            "license": license_id or "cc0",
            "author": author.strip(),
            "sourceUrl": source_url.strip(),
            "stage": stage or "free_kitbash",
            "tags": clean_tags,
            "notes": notes.strip(),
            "file": primary_rel,
            "files": files_map,
            "sourceFiles": saved_sources,
            "meta": meta,
            "trashed": False,
            "createdAt": now,
            "updatedAt": now,
        }
        self._state["assets"].insert(0, record)
        return record

    def _extract_zip_members(self, zip_bytes: bytes) -> list[tuple[str, bytes]]:
        extracted: list[tuple[str, bytes]] = []
        with zipfile.ZipFile(io.BytesIO(zip_bytes), "r") as zf:
            total_size = 0
            for info in zf.infolist():
                if info.is_dir():
                    continue
                norm_name = info.filename.replace("\\", "/")
                parts = [p for p in norm_name.split("/") if p]
                if not parts or any(p == ".." for p in parts):
                    continue
                if any(p.startswith(".") or p == "__MACOSX" for p in parts):
                    continue
                if info.file_size > 200 * 1024 * 1024:
                    raise ValueError(f"压缩包内文件过大: {info.filename}")
                total_size += info.file_size
                if total_size > 500 * 1024 * 1024:
                    raise ValueError("压缩包解压总大小超过 500MB 限制")
                extracted.append((parts[-1], zf.read(info)))
        return extracted

    def import_files(
        self,
        uploaded: list[tuple[str, bytes]],
        *,
        mode: str = "auto",
        name: str = "",
        license_id: str = "cc0",
        author: str = "",
        source_url: str = "",
        stage: str = "free_kitbash",
        tags: list[str] | None = None,
        notes: str = "",
    ) -> list[dict[str, Any]]:
        """Smartly import 1..N files (images, PBR packs/ZIPs, 3D models + .blend, audio)."""
        if not uploaded:
            raise ValueError("没有收到任何文件")

        created: list[dict[str, Any]] = []
        with self._lock:
            # First handle any ZIP archives separately so each ZIP becomes clean asset(s)
            non_zip: list[tuple[str, bytes]] = []
            for fname, raw in uploaded:
                if Path(fname).suffix.lower() == ".zip":
                    members = self._extract_zip_members(raw)
                    zip_title = name.strip() or common_display_name([fname])
                    created.extend(
                        self._import_batch_unlocked(
                            members,
                            mode="auto",
                            batch_name=zip_title,
                            from_zip=True,
                            license_id=license_id,
                            author=author,
                            source_url=source_url,
                            stage=stage,
                            tags=tags,
                            notes=notes,
                        )
                    )
                else:
                    non_zip.append((fname, raw))

            if non_zip:
                created.extend(
                    self._import_batch_unlocked(
                        non_zip,
                        mode=mode,
                        batch_name=name.strip(),
                        from_zip=False,
                        license_id=license_id,
                        author=author,
                        source_url=source_url,
                        stage=stage,
                        tags=tags,
                        notes=notes,
                    )
                )

            if not created:
                raise ValueError("未发现受支持的 2D 图片、PBR 贴图、3D 模型或音频文件")

            self._save_state_unlocked(self._state)
            return json.loads(json.dumps(created))

    def _import_batch_unlocked(
        self,
        files: list[tuple[str, bytes]],
        *,
        mode: str,
        batch_name: str,
        from_zip: bool,
        license_id: str,
        author: str,
        source_url: str,
        stage: str,
        tags: list[str] | None,
        notes: str,
    ) -> list[dict[str, Any]]:
        images: list[tuple[str, bytes]] = []
        models: list[tuple[str, bytes]] = []
        source_models: list[tuple[str, bytes]] = []
        audios: list[tuple[str, bytes]] = []

        for fname, raw in files:
            kind = classify_extension(fname)
            if kind == "image":
                images.append((fname, raw))
            elif kind == "model":
                models.append((fname, raw))
            elif kind == "source_model":
                source_models.append((fname, raw))
            elif kind == "audio":
                audios.append((fname, raw))

        created: list[dict[str, Any]] = []

        # 1. Models (pair with any attached .blend/.fbx sources, and sidecar textures if gltf)
        if models:
            for idx, (m_name, m_bytes) in enumerate(models):
                extra: dict[str, tuple[str, bytes]] = {}
                if Path(m_name).suffix.lower() == ".gltf" and images:
                    for img_i, (iname, ibytes) in enumerate(images):
                        extra[f"tex_{img_i}"] = (iname, ibytes)
                attached_sources = source_models if idx == 0 else []
                title = batch_name if (batch_name and len(models) == 1) else common_display_name([m_name])
                created.append(
                    self._create_single_asset_unlocked(
                        asset_type="model",
                        name=title,
                        primary_filename=m_name,
                        primary_bytes=m_bytes,
                        extra_files=extra,
                        source_files=attached_sources,
                        license_id=license_id,
                        author=author,
                        source_url=source_url,
                        stage=stage,
                        tags=tags,
                        notes=notes,
                    )
                )
            # If textures were consumed for .gltf or inside a model zip, don't duplicate them as loose 2D icons
            if from_zip:
                images = []

        # 2. Images -> auto-bundle as PBR Material when mode == "material" or >=2 PBR channels detected
        if images:
            detected: dict[str, tuple[str, bytes]] = {}
            undetected: list[tuple[str, bytes]] = []
            for iname, ibytes in images:
                ch = detect_pbr_channel(iname)
                if ch and ch not in detected:
                    detected[ch] = (iname, ibytes)
                else:
                    undetected.append((iname, ibytes))

            bundle_as_material = (
                mode == "material"
                or (mode == "auto" and len(detected) >= 2)
                or (from_zip and len(detected) >= 1 and len(images) >= 2)
            )
            if bundle_as_material:
                channel_map = dict(detected)
                if "albedo" not in channel_map and undetected:
                    channel_map["albedo"] = undetected.pop(0)
                if not channel_map:
                    first_name, first_bytes = images[0]
                    channel_map["albedo"] = (first_name, first_bytes)
                primary_ch = "albedo" if "albedo" in channel_map else next(iter(channel_map))
                p_name, p_bytes = channel_map[primary_ch]
                mat_title = batch_name or common_display_name([f for f, _ in images], "新建 PBR 材质")
                created.append(
                    self._create_single_asset_unlocked(
                        asset_type="material",
                        name=mat_title,
                        primary_filename=p_name,
                        primary_bytes=p_bytes,
                        extra_files=channel_map,
                        license_id=license_id,
                        author=author,
                        source_url=source_url,
                        stage=stage,
                        tags=tags,
                        notes=notes,
                    )
                )
            else:
                for iname, ibytes in images:
                    title = batch_name if (batch_name and len(images) == 1) else common_display_name([iname])
                    created.append(
                        self._create_single_asset_unlocked(
                            asset_type="image",
                            name=title,
                            primary_filename=iname,
                            primary_bytes=ibytes,
                            license_id=license_id,
                            author=author,
                            source_url=source_url,
                            stage=stage,
                            tags=tags,
                            notes=notes,
                        )
                    )

        # 3. Audio files
        for aname, abytes in audios:
            title = batch_name if (batch_name and len(audios) == 1) else common_display_name([aname])
            created.append(
                self._create_single_asset_unlocked(
                    asset_type="audio",
                    name=title,
                    primary_filename=aname,
                    primary_bytes=abytes,
                    license_id=license_id,
                    author=author,
                    source_url=source_url,
                    stage=stage,
                    tags=tags,
                    notes=notes,
                )
            )

        return created

    def attach_file_to_asset(
        self, asset_id: str, filename: str, raw: bytes, role: str = "auto"
    ) -> dict[str, Any]:
        """Attach a .blend source file or extra PBR channel texture onto an existing asset."""
        with self._lock:
            target = next((a for a in self._state["assets"] if a["id"] == asset_id), None)
            if target is None:
                raise KeyError(f"找不到素材: {asset_id}")

            folder_rel = f"{TYPE_DIRS[target['type']]}/{asset_id}"
            ext = Path(filename).suffix.lower()

            if ext in SOURCE_MODEL_EXTS or role == "source":
                rel = self._write_library_file(f"{folder_rel}/source", filename, raw)
                target.setdefault("sourceFiles", []).append({"name": Path(filename).name, "path": rel})
            elif target["type"] == "material" and ext in IMAGE_EXTS:
                channel = role if role in ("albedo", "normal", "roughness", "metallic", "ao", "height") else (
                    detect_pbr_channel(filename) or "albedo"
                )
                rel = self._write_library_file(folder_rel, filename, raw)
                target.setdefault("files", {})[channel] = rel
                if channel == "albedo" or not target.get("file"):
                    target["file"] = rel
                target.setdefault("meta", {})["channels"] = sorted(target["files"].keys())
            elif target["type"] == "image" and ext in IMAGE_EXTS and role in ("normal", "roughness", "metallic", "ao", "height"):
                # Upgrade a 2D image to a PBR material seamlessly!
                target["type"] = "material"
                old_rel = target["file"]
                new_rel = self._write_library_file(folder_rel, filename, raw)
                target["files"] = {"albedo": old_rel, role: new_rel}
                target.setdefault("meta", {})["channels"] = sorted(target["files"].keys())
            else:
                raise ValueError(f"不支持把 {filename} 附挂到该类型素材（{target['type']}）")

            target["updatedAt"] = utc_now()
            self._save_state_unlocked(self._state)
            return json.loads(json.dumps(target))

    def update_asset(self, asset_id: str, patch: dict[str, Any]) -> dict[str, Any]:
        with self._lock:
            target = next((a for a in self._state["assets"] if a["id"] == asset_id), None)
            if target is None:
                raise KeyError(f"找不到素材: {asset_id}")
            for field in ("name", "license", "author", "sourceUrl", "stage", "notes"):
                if field in patch and patch[field] is not None:
                    target[field] = str(patch[field]).strip()
            if "tags" in patch and isinstance(patch["tags"], list):
                target["tags"] = sorted({str(t).strip() for t in patch["tags"] if str(t).strip()})
            if "metaPatch" in patch and isinstance(patch["metaPatch"], dict):
                target.setdefault("meta", {}).update(patch["metaPatch"])
            target["updatedAt"] = utc_now()
            self._save_state_unlocked(self._state)
            return json.loads(json.dumps(target))

    def trash_asset(self, asset_id: str, trashed: bool = True) -> dict[str, Any]:
        with self._lock:
            target = next((a for a in self._state["assets"] if a["id"] == asset_id), None)
            if target is None:
                raise KeyError(f"找不到素材: {asset_id}")
            target["trashed"] = bool(trashed)
            target["updatedAt"] = utc_now()
            if trashed:
                # Detach from any active bindings cleanly (recording history first)
                for slot_id, binding in list(self._state["bindings"].items()):
                    if asset_id in binding.get("assetIds", []):
                        self._push_history_unlocked(slot_id, binding)
                        remaining = [aid for aid in binding["assetIds"] if aid != asset_id]
                        if remaining:
                            binding["assetIds"] = remaining
                            binding["updatedAt"] = utc_now()
                        else:
                            del self._state["bindings"][slot_id]
            self._save_state_unlocked(self._state)
            return json.loads(json.dumps(target))

    def delete_asset_permanently(self, asset_id: str) -> None:
        with self._lock:
            idx = next((i for i, a in enumerate(self._state["assets"]) if a["id"] == asset_id), None)
            if idx is None:
                raise KeyError(f"找不到素材: {asset_id}")
            asset = self._state["assets"].pop(idx)
            # Clean folder if inside library/<type>/<asset_id>
            folder = (self.library_dir / TYPE_DIRS.get(asset["type"], "images") / asset_id).resolve()
            try:
                folder.relative_to(self.library_dir)
                if folder.exists() and folder.is_dir():
                    shutil.rmtree(folder, ignore_errors=True)
            except ValueError:
                pass
            for slot_id, binding in list(self._state["bindings"].items()):
                if asset_id in binding.get("assetIds", []):
                    remaining = [aid for aid in binding["assetIds"] if aid != asset_id]
                    if remaining:
                        binding["assetIds"] = remaining
                    else:
                        del self._state["bindings"][slot_id]
            self._save_state_unlocked(self._state)

    # ---- Custom slots & slot bindings ----

    def create_custom_slot(
        self,
        *,
        slot_id: str,
        name: str,
        asset_type: str,
        group: str = "自定义槽位",
        description: str = "",
        default_params: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        if asset_type not in ASSET_TYPES:
            raise ValueError(f"不支持的槽位类型: {asset_type}")
        clean_id = re.sub(r"[^a-zA-Z0-9._-]+", "_", slot_id.strip()).strip(".")
        if not clean_id:
            clean_id = make_id(asset_type, name or "slot")
        with self._lock:
            if any(s["id"] == clean_id for s in self._state["customSlots"]):
                raise ValueError(f"槽位 ID 已存在: {clean_id}")
            params = default_slot_params(asset_type)
            if isinstance(default_params, dict):
                params.update(default_params)
            slot = {
                "id": clean_id,
                "name": name.strip() or clean_id,
                "type": asset_type,
                "group": group.strip() or "自定义槽位",
                "description": description.strip(),
                "custom": True,
                "defaultParams": params,
            }
            self._state["customSlots"].append(slot)
            self._save_state_unlocked(self._state)
            return json.loads(json.dumps(slot))

    def delete_custom_slot(self, slot_id: str) -> None:
        with self._lock:
            before = len(self._state["customSlots"])
            self._state["customSlots"] = [s for s in self._state["customSlots"] if s["id"] != slot_id]
            if len(self._state["customSlots"]) == before:
                raise KeyError(f"只能删除自定义槽位，找不到: {slot_id}")
            self._state["bindings"].pop(slot_id, None)
            self._state["history"].pop(slot_id, None)
            self._save_state_unlocked(self._state)

    def _push_history_unlocked(self, slot_id: str, binding: dict[str, Any]) -> None:
        if not binding or not binding.get("assetIds"):
            return
        hist = self._state["history"].setdefault(slot_id, [])
        entry = {
            "id": uuid.uuid4().hex[:8],
            "assetIds": list(binding["assetIds"]),
            "params": json.loads(json.dumps(binding.get("params", {}))),
            "savedAt": binding.get("updatedAt") or utc_now(),
        }
        # Avoid duplicate consecutive entry
        if hist and hist[0]["assetIds"] == entry["assetIds"] and hist[0]["params"] == entry["params"]:
            return
        hist.insert(0, entry)
        del hist[15:]

    def bind_slot(
        self,
        slot_id: str,
        asset_ids: list[str],
        *,
        slot_type: str,
        params: dict[str, Any] | None = None,
        append: bool = False,
        record_history: bool = True,
    ) -> dict[str, Any]:
        with self._lock:
            valid_assets = {a["id"]: a for a in self._state["assets"] if not a.get("trashed")}
            for aid in asset_ids:
                if aid not in valid_assets:
                    raise KeyError(f"找不到素材: {aid}")
                if valid_assets[aid]["type"] != slot_type:
                    # Allow binding a 2D image to a material slot as baseColor-only shortcut?
                    if not (slot_type == "material" and valid_assets[aid]["type"] == "image"):
                        raise ValueError(
                            f"类型不匹配：槽位需要 {slot_type}，但素材 {aid} 是 {valid_assets[aid]['type']}"
                        )

            old_binding = self._state["bindings"].get(slot_id)
            if old_binding and record_history:
                self._push_history_unlocked(slot_id, old_binding)

            if append and slot_type == "audio" and old_binding:
                merged = list(old_binding.get("assetIds", []))
                for aid in asset_ids:
                    if aid not in merged:
                        merged.append(aid)
                final_ids = merged
            else:
                final_ids = list(dict.fromkeys(asset_ids))
                if slot_type != "audio" and len(final_ids) > 1:
                    final_ids = final_ids[:1]

            merged_params = default_slot_params(slot_type)
            if old_binding and isinstance(old_binding.get("params"), dict):
                merged_params.update(old_binding["params"])
            if isinstance(params, dict):
                merged_params.update(params)

            if not final_ids:
                self._state["bindings"].pop(slot_id, None)
                self._save_state_unlocked(self._state)
                return {"slotId": slot_id, "assetIds": [], "params": merged_params}

            new_binding = {
                "slotId": slot_id,
                "assetIds": final_ids,
                "params": merged_params,
                "updatedAt": utc_now(),
            }
            self._state["bindings"][slot_id] = new_binding
            self._save_state_unlocked(self._state)
            return json.loads(json.dumps(new_binding))

    def update_slot_params(self, slot_id: str, slot_type: str, params_patch: dict[str, Any]) -> dict[str, Any]:
        with self._lock:
            existing = self._state["bindings"].get(slot_id)
            if existing is None:
                # Allow storing params even before binding or while using gameExisting? Keep clean binding stub only if bound
                raise KeyError("请先为该坑位绑定一个素材，再保存微调参数")
            merged = default_slot_params(slot_type)
            merged.update(existing.get("params", {}))
            merged.update(params_patch)
            existing["params"] = merged
            existing["updatedAt"] = utc_now()
            self._save_state_unlocked(self._state)
            return json.loads(json.dumps(existing))

    def unbind_slot(self, slot_id: str) -> None:
        with self._lock:
            old = self._state["bindings"].pop(slot_id, None)
            if old:
                self._push_history_unlocked(slot_id, old)
                self._save_state_unlocked(self._state)

    def restore_slot_history(self, slot_id: str, history_id: str, slot_type: str) -> dict[str, Any]:
        with self._lock:
            hist = self._state["history"].get(slot_id, [])
            entry = next((h for h in hist if h["id"] == history_id), None)
            if entry is None:
                raise KeyError("找不到对应的历史记录")
            valid_ids = [
                aid
                for aid in entry["assetIds"]
                if any(a["id"] == aid and not a.get("trashed") for a in self._state["assets"])
            ]
            if not valid_ids:
                raise ValueError("该历史版本引用的素材已被移除到回收站或删除")
            return self.bind_slot(
                slot_id,
                valid_ids,
                slot_type=slot_type,
                params=entry.get("params"),
                append=False,
                record_history=True,
            )

    def record_last_sync(self, summary: dict[str, Any]) -> None:
        with self._lock:
            self._state["lastSync"] = summary
            self._save_state_unlocked(self._state)
