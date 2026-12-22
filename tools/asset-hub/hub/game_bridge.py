"""Bridge between Asset Hub and the Zhouzhu game/ directory (discovery + safe export)."""

from __future__ import annotations

import json
import os
import re
import shutil
import uuid
from pathlib import Path
from typing import Any

from .config import LICENSE_OPTIONS, STARTER_AUDIO_SLOTS, default_slot_params
from .storage import AssetHubStore, sha256_bytes, utc_now

LICENSE_MAP = {item["id"]: item for item in LICENSE_OPTIONS}


def _read_json_if_exists(path: Path) -> dict[str, Any]:
    if not path.exists():
        return {}
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception:
        return {}


def _res_to_game_rel(res_path: str) -> str | None:
    if not res_path or not res_path.startswith("res://"):
        return None
    rel = res_path[len("res://") :].lstrip("/")
    if ".." in Path(rel).parts:
        return None
    return rel


def _friendly_slot_name(slot_id: str, fallback: str = "") -> str:
    if fallback:
        return fallback
    return slot_id.split(".", 1)[-1].replace("_", " ")


def discover_slots(project_root: Path, store: AssetHubStore) -> list[dict[str, Any]]:
    """Combine discovered game slots, starter audio slots, and user custom slots."""
    game_dir = project_root / "game"
    art_dir = game_dir / "art"

    scene_slots = _read_json_if_exists(art_dir / "scene-slots.json")
    model_slots = _read_json_if_exists(art_dir / "model-slots.json")
    art_bindings = _read_json_if_exists(art_dir / "bindings.json").get("bindings", {})
    model_bindings = _read_json_if_exists(art_dir / "model-bindings.json").get("bindings", {})

    slots_by_id: dict[str, dict[str, Any]] = {}

    def attach_existing_art(slot_id: str, source_dict: dict[str, Any]) -> dict[str, Any] | None:
        entry = source_dict.get(slot_id)
        if not isinstance(entry, dict):
            return None
        res_path = entry.get("path", "")
        rel = _res_to_game_rel(res_path)
        exists = bool(rel and (game_dir / rel).exists())
        return {
            "resPath": res_path,
            "gameRelPath": rel,
            "exists": exists,
            "previewUrl": f"/game-media/{rel}" if exists else None,
            "version": entry.get("version", ""),
            "author": entry.get("author", ""),
            "license": entry.get("license", ""),
            "scale": entry.get("scale"),
            "dimensions": entry.get("dimensions"),
            "surface": entry.get("surface"),
        }

    # 1. Starter Audio slots (highest priority for current water/environment phase)
    for item in STARTER_AUDIO_SLOTS:
        slot = json.loads(json.dumps(item))
        slot["source"] = "starter_audio"
        slot["custom"] = False
        slot["gameExisting"] = None
        slots_by_id[slot["id"]] = slot

    # 2. PBR Materials from game/art/scene-slots.json
    for key, info in scene_slots.get("materials", {}).items():
        slot_id = f"material.{key}"
        params = default_slot_params("material")
        if isinstance(info, dict) and info.get("tileMetres"):
            params["tileMetres"] = float(info["tileMetres"])
        uses = ", ".join(info.get("uses", [])) if isinstance(info, dict) else ""
        slots_by_id[slot_id] = {
            "id": slot_id,
            "name": info.get("name", key) if isinstance(info, dict) else key,
            "type": "material",
            "group": "地表与建筑材质",
            "description": f"用途：{uses}" if uses else "游戏共享表面材质",
            "source": "game_scene_slots",
            "custom": False,
            "defaultParams": params,
            "gameExisting": attach_existing_art(slot_id, art_bindings),
        }

    # 3. 3D Models from game/art/model-slots.json
    for slot_id, info in model_slots.get("slots", {}).items():
        prefix = slot_id.split(".", 1)[0]
        group = {
            "actor": "人物 3D 模型",
            "furniture": "家具与室内 3D 模型",
            "prop": "场景道具 3D 模型",
        }.get(prefix, "其他 3D 模型")
        dims = info.get("dimensionsMetres") if isinstance(info, dict) else None
        height = info.get("heightMetres") if isinstance(info, dict) else None
        desc_parts = []
        if dims:
            desc_parts.append(f"参考尺寸 {dims[0]}×{dims[1]}×{dims[2]} m")
        elif height:
            desc_parts.append(f"参考身高 {height} m")
        if isinstance(info, dict) and info.get("definition"):
            desc_parts.append(str(info["definition"]))
        slots_by_id[slot_id] = {
            "id": slot_id,
            "name": _friendly_slot_name(slot_id, info.get("name", "") if isinstance(info, dict) else ""),
            "type": "model",
            "group": group,
            "description": " · ".join(desc_parts),
            "source": "game_model_slots",
            "custom": False,
            "defaultParams": default_slot_params("model"),
            "gameExisting": attach_existing_art(slot_id, model_bindings),
        }

    # 4. Character face 2D textures
    for key, info in scene_slots.get("characters", {}).items():
        slot_id = f"character.{key}"
        slots_by_id[slot_id] = {
            "id": slot_id,
            "name": info.get("name", key) if isinstance(info, dict) else key,
            "type": "image",
            "group": "人物面部贴图",
            "description": "人物面部 2D 贴图槽",
            "source": "game_scene_slots",
            "custom": False,
            "defaultParams": default_slot_params("image"),
            "gameExisting": attach_existing_art(slot_id, art_bindings),
        }

    # 5. Existing 2D icons / previews from game/art/bindings.json
    for slot_id in sorted(art_bindings.keys()):
        if slot_id in slots_by_id:
            continue
        prefix = slot_id.split(".", 1)[0]
        group = {
            "item": "道具 2D 图标",
            "module": "船舱模块 2D 预览",
            "building": "建筑 2D 预览",
            "furniture": "家具 2D 预览",
        }.get(prefix, "其他 2D 图像")
        slots_by_id[slot_id] = {
            "id": slot_id,
            "name": _friendly_slot_name(slot_id),
            "type": "image",
            "group": group,
            "description": f"游戏现有绑定槽位 ({slot_id})",
            "source": "game_bindings",
            "custom": False,
            "defaultParams": default_slot_params("image"),
            "gameExisting": attach_existing_art(slot_id, art_bindings),
        }

    # 6. User custom slots
    snap = store.snapshot()
    for cslot in snap.get("customSlots", []):
        entry = json.loads(json.dumps(cslot))
        entry["source"] = "custom"
        entry["custom"] = True
        entry["gameExisting"] = None
        slots_by_id[entry["id"]] = entry

    # Attach current Asset Hub binding + history onto every slot
    assets_by_id = {a["id"]: a for a in snap.get("assets", []) if not a.get("trashed")}
    bindings = snap.get("bindings", {})
    history = snap.get("history", {})

    result: list[dict[str, Any]] = []
    for slot_id, slot in slots_by_id.items():
        binding = bindings.get(slot_id)
        if binding:
            bound_assets = [assets_by_id[aid] for aid in binding.get("assetIds", []) if aid in assets_by_id]
        else:
            bound_assets = []
        slot["binding"] = binding if bound_assets else None
        slot["boundAssets"] = bound_assets
        slot["history"] = history.get(slot_id, [])

        # Simple, human-readable slot status
        if bound_assets:
            stages = {a.get("stage", "free_kitbash") for a in bound_assets}
            if "placeholder" in stages:
                slot["status"] = "placeholder"
            elif "free_kitbash" in stages:
                slot["status"] = "free_kitbash"
            else:
                slot["status"] = "polished"
        elif slot.get("gameExisting") and slot["gameExisting"].get("exists"):
            slot["status"] = "game_legacy"
        else:
            slot["status"] = "empty"

        result.append(slot)

    return result


def build_sync_plan(project_root: Path, store: AssetHubStore) -> dict[str, Any]:
    """Preview what Sync to Game will export plus copyright health check."""
    slots = discover_slots(project_root, store)
    bound_slots = [s for s in slots if s.get("binding") and s.get("boundAssets")]

    credit_items: list[dict[str, str]] = []
    unsafe_items: list[dict[str, str]] = []
    counts = {"image": 0, "material": 0, "model": 0, "audio": 0}
    legacy_eligible = 0
    seen_credit_keys: set[str] = set()

    for slot in bound_slots:
        counts[slot["type"]] = counts.get(slot["type"], 0) + 1
        if slot.get("source") in ("game_scene_slots", "game_model_slots", "game_bindings"):
            legacy_eligible += 1
        for asset in slot["boundAssets"]:
            lic = LICENSE_MAP.get(asset.get("license", "unknown"), LICENSE_MAP["unknown"])
            if not lic["safe"]:
                unsafe_items.append(
                    {
                        "slotId": slot["id"],
                        "slotName": slot["name"],
                        "assetId": asset["id"],
                        "assetName": asset["name"],
                        "license": lic["label"],
                    }
                )
            if lic["needsCredit"] or (asset.get("author") and asset.get("license") != "original"):
                key = asset["id"]
                if key not in seen_credit_keys:
                    seen_credit_keys.add(key)
                    credit_items.append(
                        {
                            "assetId": asset["id"],
                            "assetName": asset["name"],
                            "author": asset.get("author") or "（未填作者，建议补齐）",
                            "license": lic["label"],
                            "sourceUrl": asset.get("sourceUrl") or "",
                        }
                    )

    return {
        "totalBoundSlots": len(bound_slots),
        "countsByType": counts,
        "legacyEligibleCount": legacy_eligible,
        "creditItems": credit_items,
        "unsafeItems": unsafe_items,
        "manifestPath": "game/assets/manifest.json",
        "creditsPath": "game/assets/CREDITS.md",
    }


def _safe_slot_dir_name(slot_id: str) -> str:
    return re.sub(r"[^a-zA-Z0-9._-]+", "_", slot_id).strip("_")


def sync_to_game(
    project_root: Path,
    store: AssetHubStore,
    *,
    write_legacy_art: bool = False,
) -> dict[str, Any]:
    """Export unified game/assets/manifest.json (+ optional safe update to game/art/*)."""
    slots = discover_slots(project_root, store)
    bound_slots = [s for s in slots if s.get("binding") and s.get("boundAssets")]
    plan = build_sync_plan(project_root, store)

    game_dir = project_root / "game"
    export_root = game_dir / "assets"
    export_root.mkdir(parents=True, exist_ok=True)

    manifest_slots: dict[str, Any] = {}
    copied_files = 0

    for slot in bound_slots:
        slot_id = slot["id"]
        slot_type = slot["type"]
        safe_slot = _safe_slot_dir_name(slot_id)
        type_folder = {"image": "images", "material": "materials", "model": "models", "audio": "audio"}[slot_type]
        slot_out_dir = export_root / type_folder / safe_slot
        slot_out_dir.mkdir(parents=True, exist_ok=True)

        binding = slot["binding"]
        params = binding.get("params", {})

        if slot_type == "audio":
            variants = []
            for idx, asset in enumerate(slot["boundAssets"], start=1):
                src = store.resolve_library_path(asset["file"])
                if not src or not src.exists():
                    continue
                out_name = f"v{idx}_{src.name}"
                dst = slot_out_dir / out_name
                shutil.copy2(src, dst)
                copied_files += 1
                rel_res = f"res://assets/{type_folder}/{safe_slot}/{out_name}"
                variants.append(
                    {
                        "assetId": asset["id"],
                        "name": asset["name"],
                        "path": rel_res,
                        "license": asset.get("license", "cc0"),
                        "author": asset.get("author", ""),
                    }
                )
            manifest_slots[slot_id] = {
                "type": "audio",
                "name": slot["name"],
                "group": slot["group"],
                "variants": variants,
                "params": params,
            }
        elif slot_type == "material":
            asset = slot["boundAssets"][0]
            maps_out: dict[str, str] = {}
            files_map = asset.get("files") or {"albedo": asset["file"]}
            for channel, lib_rel in files_map.items():
                src = store.resolve_library_path(lib_rel)
                if not src or not src.exists():
                    continue
                out_name = f"{channel}{src.suffix.lower()}"
                dst = slot_out_dir / out_name
                shutil.copy2(src, dst)
                copied_files += 1
                maps_out[channel] = f"res://assets/{type_folder}/{safe_slot}/{out_name}"
            manifest_slots[slot_id] = {
                "type": "material",
                "name": slot["name"],
                "group": slot["group"],
                "assetId": asset["id"],
                "maps": maps_out,
                "params": params,
                "license": asset.get("license", "cc0"),
                "author": asset.get("author", ""),
                "stage": asset.get("stage", "free_kitbash"),
            }
        else:
            asset = slot["boundAssets"][0]
            src = store.resolve_library_path(asset["file"])
            if not src or not src.exists():
                continue
            out_name = f"asset{src.suffix.lower()}"
            dst = slot_out_dir / out_name
            shutil.copy2(src, dst)
            copied_files += 1
            manifest_slots[slot_id] = {
                "type": slot_type,
                "name": slot["name"],
                "group": slot["group"],
                "assetId": asset["id"],
                "path": f"res://assets/{type_folder}/{safe_slot}/{out_name}",
                "params": params,
                "license": asset.get("license", "cc0"),
                "author": asset.get("author", ""),
                "stage": asset.get("stage", "free_kitbash"),
            }

    manifest = {
        "schemaVersion": 1,
        "generatedAt": utc_now(),
        "generator": "tools/asset-hub",
        "slots": manifest_slots,
    }
    manifest_file = export_root / "manifest.json"
    tmp_manifest = export_root / f".manifest.tmp.{uuid.uuid4().hex[:6]}"
    tmp_manifest.write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
    os.replace(tmp_manifest, manifest_file)

    # Generate human-readable CREDITS.md
    credits_lines = [
        "# 游戏外部素材署名清单（由舟渚资产台自动生成）",
        "",
        f"最后同步时间：{manifest['generatedAt']}",
        "",
    ]
    if plan["creditItems"]:
        credits_lines.append("| 素材名 | 作者 / 来源方 | 许可协议 | 出处链接 |")
        credits_lines.append("| :--- | :--- | :--- | :--- |")
        for item in plan["creditItems"]:
            url = item["sourceUrl"] or "-"
            credits_lines.append(
                f"| {item['assetName']} | {item['author']} | {item['license']} | {url} |"
            )
    else:
        credits_lines.append("当前已装配素材暂无需要额外署名的外部条款（均为 CC0 或原创）。")
    (export_root / "CREDITS.md").write_text("\n".join(credits_lines) + "\n", encoding="utf-8")

    legacy_updated: list[str] = []
    if write_legacy_art:
        legacy_updated = _sync_legacy_art_bindings(project_root, store, bound_slots)

    summary = {
        "syncedAt": manifest["generatedAt"],
        "exportedSlots": len(manifest_slots),
        "copiedFiles": copied_files,
        "manifestPath": "game/assets/manifest.json",
        "creditsPath": "game/assets/CREDITS.md",
        "legacyUpdated": legacy_updated,
        "unsafeWarnings": len(plan["unsafeItems"]),
    }
    store.record_last_sync(summary)
    return summary


def _sync_legacy_art_bindings(
    project_root: Path, store: AssetHubStore, bound_slots: list[dict[str, Any]]
) -> list[str]:
    """Optionally patch legacy game/art/bindings.json & model-bindings.json safely with backup."""
    art_dir = project_root / "game" / "art"
    backup_dir = store.workspace_dir / "backups"
    backup_dir.mkdir(parents=True, exist_ok=True)
    stamp = utc_now().replace(":", "").replace("-", "")

    bindings_path = art_dir / "bindings.json"
    model_bindings_path = art_dir / "model-bindings.json"
    art_doc = _read_json_if_exists(bindings_path)
    model_doc = _read_json_if_exists(model_bindings_path)

    art_changed = False
    model_changed = False
    updated_ids: list[str] = []

    for slot in bound_slots:
        slot_id = slot["id"]
        slot_type = slot["type"]
        asset = slot["boundAssets"][0]
        params = slot["binding"].get("params", {})

        if slot_type in ("image", "material") and slot.get("source") in ("game_scene_slots", "game_bindings"):
            src_rel = asset.get("files", {}).get("albedo") or asset["file"]
            src = store.resolve_library_path(src_rel)
            if not src or not src.exists():
                continue
            raw = src.read_bytes()
            safe_id = _safe_slot_dir_name(slot_id)
            hub_dir = art_dir / "hub" / safe_id
            hub_dir.mkdir(parents=True, exist_ok=True)
            out_name = f"{asset['id']}{src.suffix.lower()}"
            (hub_dir / out_name).write_bytes(raw)
            entry = dict(art_doc.setdefault("bindings", {}).get(slot_id, {}))
            entry["version"] = f"hub-{asset['id']}"
            entry["path"] = f"res://art/hub/{safe_id}/{out_name}"
            entry["sha256"] = sha256_bytes(raw)
            if slot_type == "material":
                surface = dict(entry.get("surface", {}))
                surface["tileMetres"] = float(params.get("tileMetres", surface.get("tileMetres", 1.0)))
                entry["surface"] = surface
            art_doc["bindings"][slot_id] = entry
            art_changed = True
            updated_ids.append(slot_id)

        elif slot_type == "model" and slot.get("source") == "game_model_slots":
            src = store.resolve_library_path(asset["file"])
            if not src or not src.exists() or src.suffix.lower() != ".glb":
                continue
            raw = src.read_bytes()
            safe_id = _safe_slot_dir_name(slot_id)
            hub_dir = art_dir / "models" / "hub" / safe_id
            hub_dir.mkdir(parents=True, exist_ok=True)
            out_name = f"{asset['id']}.glb"
            (hub_dir / out_name).write_bytes(raw)
            # Strictly preserve gripPose / animations / appearance / dimensions!
            entry = dict(model_doc.setdefault("bindings", {}).get(slot_id, {}))
            entry["version"] = f"hub-{asset['id']}"
            entry["path"] = f"res://art/models/hub/{safe_id}/{out_name}"
            entry["sha256"] = sha256_bytes(raw)
            if "scale" in params:
                entry["scale"] = float(params["scale"])
            if asset.get("author"):
                entry["author"] = asset["author"]
            if asset.get("license"):
                entry["license"] = asset["license"]
            model_doc["bindings"][slot_id] = entry
            model_changed = True
            updated_ids.append(slot_id)

    if art_changed and bindings_path.exists():
        shutil.copy2(bindings_path, backup_dir / f"bindings.{stamp}.json")
        tmp = bindings_path.with_suffix(".tmp")
        tmp.write_text(json.dumps(art_doc, ensure_ascii=False, indent=2), encoding="utf-8")
        os.replace(tmp, bindings_path)

    if model_changed and model_bindings_path.exists():
        shutil.copy2(model_bindings_path, backup_dir / f"model-bindings.{stamp}.json")
        tmp = model_bindings_path.with_suffix(".tmp")
        tmp.write_text(json.dumps(model_doc, ensure_ascii=False, indent=2), encoding="utf-8")
        os.replace(tmp, model_bindings_path)

    return updated_ids
