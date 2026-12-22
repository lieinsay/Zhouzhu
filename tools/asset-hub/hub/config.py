"""Configuration, file type detection, PBR channel mapping, and starter slots."""

from __future__ import annotations

import re
from pathlib import Path
from typing import Any

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 4180

IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".webp", ".bmp", ".tga", ".svg"}
MODEL_EXTS = {".glb", ".gltf", ".obj"}
SOURCE_MODEL_EXTS = {".blend", ".fbx", ".dae"}
AUDIO_EXTS = {".wav", ".ogg", ".mp3", ".flac", ".m4a"}
ARCHIVE_EXTS = {".zip"}

ASSET_TYPES = ("image", "material", "model", "audio")

LICENSE_OPTIONS = [
    {"id": "cc0", "label": "CC0 免署名", "safe": True, "needsCredit": False},
    {"id": "original", "label": "自制 / 原创", "safe": True, "needsCredit": False},
    {"id": "cc_by", "label": "CC-BY 需署名", "safe": True, "needsCredit": True},
    {"id": "custom_safe", "label": "已购 / 商用授权", "safe": True, "needsCredit": False},
    {"id": "placeholder_only", "label": "仅临时占位（勿发布）", "safe": False, "needsCredit": False},
    {"id": "unknown", "label": "待核对版权", "safe": False, "needsCredit": False},
]

STAGE_OPTIONS = [
    {"id": "placeholder", "label": "临时占位"},
    {"id": "free_kitbash", "label": "免费过渡"},
    {"id": "polished", "label": "正式精修"},
]

# Free commercial-safe asset sources curated for Strategy A (light-realistic kitbashing)
RECOMMENDED_SOURCES = [
    {
        "name": "Poly Haven",
        "url": "https://polyhaven.com/",
        "license": "CC0",
        "types": ["material", "model"],
        "note": "高质量免费 PBR 材质与写实 3D 道具，直接下 ZIP 拖进来就能自动识别材质通道",
    },
    {
        "name": "ambientCG",
        "url": "https://ambientcg.com/",
        "license": "CC0",
        "types": ["material"],
        "note": "海量自然地表/木材/岩石/夯土 PBR 材质包，支持 1K/2K ZIP 一键拖入",
    },
    {
        "name": "Freesound (筛选 CC0)",
        "url": "https://freesound.org/search/?q=water+stream&f=license:%22Creative+Commons+0%22",
        "license": "CC0 / CC-BY",
        "types": ["audio"],
        "note": "最全的自然水声、瀑布、雨声、风声、脚步与工具音效，记得左侧勾选 CC0",
    },
    {
        "name": "Kenney Assets",
        "url": "https://kenney.nl/assets",
        "license": "CC0",
        "types": ["audio", "model", "image"],
        "note": "干净规整的免费 UI 音效、脚步音效、轻量化 3D 道具和图标",
    },
    {
        "name": "Quaternius",
        "url": "https://quaternius.com/",
        "license": "CC0",
        "types": ["model"],
        "note": "风格统一的免费 3D 自然/村庄/动物模型包，支持 GLB 直接拖入预览",
    },
    {
        "name": "OpenGameArt",
        "url": "https://opengameart.org/",
        "license": "CC0 / CC-BY",
        "types": ["audio", "image", "model"],
        "note": "独立游戏常用开源音效与环境音，注意查看每个条目的具体协议",
    },
]

# Ordered keyword matchers for PBR texture channel auto-detection
PBR_CHANNEL_PATTERNS: list[tuple[str, re.Pattern[str]]] = [
    (
        "normal",
        re.compile(
            r"(?:^|[_\-\s.])(normal(?:gl|dx)?|nor(?:_gl|_dx)?|nrm|norm)(?:$|[_\-\s.\d])",
            re.IGNORECASE,
        ),
    ),
    (
        "roughness",
        re.compile(
            r"(?:^|[_\-\s.])(roughness|rough|rgh|gloss(?:iness)?)(?:$|[_\-\s.\d])",
            re.IGNORECASE,
        ),
    ),
    (
        "metallic",
        re.compile(
            r"(?:^|[_\-\s.])(metallic|metalness|metal|met)(?:$|[_\-\s.\d])",
            re.IGNORECASE,
        ),
    ),
    (
        "ao",
        re.compile(
            r"(?:^|[_\-\s.])(ambient[_\-\s]?occlusion|occlusion|ao|occ)(?:$|[_\-\s.\d])",
            re.IGNORECASE,
        ),
    ),
    (
        "height",
        re.compile(
            r"(?:^|[_\-\s.])(displacement|disp|height|bump)(?:$|[_\-\s.\d])",
            re.IGNORECASE,
        ),
    ),
    (
        "albedo",
        re.compile(
            r"(?:^|[_\-\s.])(albedo|base[_\-\s]?color|basecolor|color|col|diffuse|diff|alb)(?:$|[_\-\s.\d])",
            re.IGNORECASE,
        ),
    ),
]


def detect_pbr_channel(filename: str) -> str | None:
    """Return normalized PBR channel name if filename indicates one."""
    stem = Path(filename).stem
    for channel, pattern in PBR_CHANNEL_PATTERNS:
        if pattern.search(stem):
            return channel
    return None


def classify_extension(filename: str) -> str | None:
    ext = Path(filename).suffix.lower()
    if ext in IMAGE_EXTS:
        return "image"
    if ext in MODEL_EXTS:
        return "model"
    if ext in AUDIO_EXTS:
        return "audio"
    if ext in ARCHIVE_EXTS:
        return "archive"
    if ext in SOURCE_MODEL_EXTS:
        return "source_model"
    return None


def default_slot_params(asset_type: str) -> dict[str, Any]:
    if asset_type == "model":
        return {
            "scale": 1.0,
            "rotationY": 0,
            "groundAlign": True,
            "offsetY": 0.0,
        }
    if asset_type == "material":
        return {
            "tileMetres": 1.0,
            "roughnessAdjust": 0.0,
            "tint": "#ffffff",
        }
    if asset_type == "audio":
        return {
            "volumeDb": 0.0,
            "loop": False,
            "pitchJitter": 0.06,
            "spatial": True,
            "maxDistance": 40.0,
        }
    return {
        "previewBg": "checker",
    }


# Starter audio slots tailored for Zhouzhu's water system & everyday gameplay
STARTER_AUDIO_SLOTS: list[dict[str, Any]] = [
    {
        "id": "audio.ambience.stream",
        "name": "溪流潺潺（循环）",
        "type": "audio",
        "group": "自然与水体音效",
        "description": "浅溪与窄河道近景循环水声",
        "defaultParams": {"volumeDb": -6.0, "loop": True, "pitchJitter": 0.0, "spatial": True, "maxDistance": 35.0},
    },
    {
        "id": "audio.ambience.river",
        "name": "宽河奔流（循环）",
        "type": "audio",
        "group": "自然与水体音效",
        "description": "中大流量河段偏低频连续水声",
        "defaultParams": {"volumeDb": -5.0, "loop": True, "pitchJitter": 0.0, "spatial": True, "maxDistance": 70.0},
    },
    {
        "id": "audio.ambience.waterfall_near",
        "name": "瀑布近景轰鸣（循环）",
        "type": "audio",
        "group": "自然与水体音效",
        "description": "崖口跌水与潭底砸水的近距强水声",
        "defaultParams": {"volumeDb": -4.0, "loop": True, "pitchJitter": 0.0, "spatial": True, "maxDistance": 90.0},
    },
    {
        "id": "audio.ambience.waterfall_far",
        "name": "瀑布远景低噪（循环）",
        "type": "audio",
        "group": "自然与水体音效",
        "description": "远距离能听到的柔和低频瀑布声",
        "defaultParams": {"volumeDb": -10.0, "loop": True, "pitchJitter": 0.0, "spatial": True, "maxDistance": 240.0},
    },
    {
        "id": "audio.ambience.lake_lap",
        "name": "湖岸轻浪（循环）",
        "type": "audio",
        "group": "自然与水体音效",
        "description": "静水湖泊或深潭岸边柔和拍岸声",
        "defaultParams": {"volumeDb": -9.0, "loop": True, "pitchJitter": 0.0, "spatial": True, "maxDistance": 45.0},
    },
    {
        "id": "audio.ambience.rain_light",
        "name": "细雨环境音（循环）",
        "type": "audio",
        "group": "天气与风声",
        "description": "小雨落在草地与树冠的柔和背景音",
        "defaultParams": {"volumeDb": -8.0, "loop": True, "pitchJitter": 0.0, "spatial": False, "maxDistance": 0.0},
    },
    {
        "id": "audio.ambience.rain_heavy",
        "name": "大雨环境音（循环）",
        "type": "audio",
        "group": "天气与风声",
        "description": "中大雨势背景音",
        "defaultParams": {"volumeDb": -6.0, "loop": True, "pitchJitter": 0.0, "spatial": False, "maxDistance": 0.0},
    },
    {
        "id": "audio.ambience.wind_sky",
        "name": "浮岛高空风声（循环）",
        "type": "audio",
        "group": "天气与风声",
        "description": "崖边、高地与开阔云海处的连续风噪",
        "defaultParams": {"volumeDb": -9.0, "loop": True, "pitchJitter": 0.0, "spatial": False, "maxDistance": 0.0},
    },
    {
        "id": "audio.ambience.forest_day",
        "name": "日间林间鸟鸣（循环）",
        "type": "audio",
        "group": "天气与风声",
        "description": "林区白天的风叶与远处自然环境底噪",
        "defaultParams": {"volumeDb": -10.0, "loop": True, "pitchJitter": 0.0, "spatial": False, "maxDistance": 0.0},
    },
    {
        "id": "audio.sfx.footstep_grass",
        "name": "脚步·草土（支持多变体）",
        "type": "audio",
        "group": "脚步与涉水音效",
        "description": "草地与泥土行走脚步，建议绑定 3～5 个变体",
        "defaultParams": {"volumeDb": -8.0, "loop": False, "pitchJitter": 0.08, "spatial": True, "maxDistance": 18.0},
    },
    {
        "id": "audio.sfx.footstep_stone",
        "name": "脚步·岩石砂砾（支持多变体）",
        "type": "audio",
        "group": "脚步与涉水音效",
        "description": "石面、崖壁与河滩砂砾脚步",
        "defaultParams": {"volumeDb": -8.0, "loop": False, "pitchJitter": 0.08, "spatial": True, "maxDistance": 18.0},
    },
    {
        "id": "audio.sfx.footstep_wood",
        "name": "脚步·木板船甲板（支持多变体）",
        "type": "audio",
        "group": "脚步与涉水音效",
        "description": "木屋地板、木桥与船只甲板脚步",
        "defaultParams": {"volumeDb": -7.0, "loop": False, "pitchJitter": 0.07, "spatial": True, "maxDistance": 18.0},
    },
    {
        "id": "audio.sfx.footstep_water",
        "name": "脚步·浅水涉渡（支持多变体）",
        "type": "audio",
        "group": "脚步与涉水音效",
        "description": "踩在浅溪、湿岸水洼里的水花脚步",
        "defaultParams": {"volumeDb": -6.0, "loop": False, "pitchJitter": 0.09, "spatial": True, "maxDistance": 22.0},
    },
    {
        "id": "audio.sfx.water_splash",
        "name": "入水飞溅",
        "type": "audio",
        "group": "脚步与涉水音效",
        "description": "跳入深水、重物落水或挖通堤坝瞬间的溅水声",
        "defaultParams": {"volumeDb": -4.0, "loop": False, "pitchJitter": 0.08, "spatial": True, "maxDistance": 35.0},
    },
    {
        "id": "audio.sfx.chop_wood",
        "name": "砍伐木材",
        "type": "audio",
        "group": "劳作与交互音效",
        "description": "斧头劈木、加工木料打击声",
        "defaultParams": {"volumeDb": -5.0, "loop": False, "pitchJitter": 0.08, "spatial": True, "maxDistance": 30.0},
    },
    {
        "id": "audio.sfx.dig_earth",
        "name": "挖掘土石 / 开渠",
        "type": "audio",
        "group": "劳作与交互音效",
        "description": "镐/铲挖土、削坡或修筑水渠声",
        "defaultParams": {"volumeDb": -5.0, "loop": False, "pitchJitter": 0.08, "spatial": True, "maxDistance": 30.0},
    },
    {
        "id": "audio.sfx.place_build",
        "name": "搭建 / 放置设施",
        "type": "audio",
        "group": "劳作与交互音效",
        "description": "放置建筑构件、箱子、工作台等的确认闷响",
        "defaultParams": {"volumeDb": -6.0, "loop": False, "pitchJitter": 0.05, "spatial": True, "maxDistance": 25.0},
    },
    {
        "id": "audio.sfx.ui_click",
        "name": "界面轻点",
        "type": "audio",
        "group": "界面音效",
        "description": "按钮点击、栏位切换（柔和木质或纸质感为佳）",
        "defaultParams": {"volumeDb": -10.0, "loop": False, "pitchJitter": 0.04, "spatial": False, "maxDistance": 0.0},
    },
]
