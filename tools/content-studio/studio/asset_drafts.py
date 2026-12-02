"""本机图片与模型资产库。保留原草稿 ID、主参考图和已归档文件。"""
import hashlib
import json
import re
import struct
import threading
import uuid
from pathlib import Path

from .common import StudioError, atomic_json, read_json, timestamp

ID = re.compile(r'[0-9a-f]{32}')
MIB = 1024 * 1024
FORMATS = {
    '.png': ('concepts', 'image/png', 32 * MIB),
    '.jpg': ('concepts', 'image/jpeg', 32 * MIB),
    '.jpeg': ('concepts', 'image/jpeg', 32 * MIB),
    '.webp': ('concepts', 'image/webp', 32 * MIB),
    '.blend': ('models', 'application/octet-stream', 512 * MIB),
    '.glb': ('models', 'model/gltf-binary', 256 * MIB),
}


def text_field(body, name, maximum, required=False):
    value = body.get(name, '')
    if not isinstance(value, str) or len(value) > maximum or (required and not value.strip()):
        raise StudioError(400, f'{name} 需要有效文本，最多 {maximum} 字。')
    return value.strip()


def only_fields(body, *allowed):
    if not isinstance(body, dict) or set(body) - set(allowed):
        raise StudioError(400, '资产请求字段无效。')


def inside(folder, name):
    path = (folder / name).resolve()
    if not path.is_relative_to(folder.resolve()):
        raise StudioError(422, '文件必须位于当前草稿内。')
    return path


def sha256(path):
    digest = hashlib.sha256()
    with path.open('rb') as source:
        while block := source.read(256 * 1024):
            digest.update(block)
    return digest.hexdigest()


def validate_file(path, suffix, size):
    with path.open('rb') as source:
        header = source.read(24)
        if suffix == '.png' and header[:16] == b'\x89PNG\r\n\x1a\n\0\0\0\rIHDR' and size >= 33:
            width, height = struct.unpack('>II', header[16:24])
            if width and height:
                return dict(width=width, height=height)
        elif suffix in ('.jpg', '.jpeg') and header.startswith(b'\xff\xd8\xff'):
            return {}
        elif suffix == '.webp' and header[:4] == b'RIFF' and header[8:12] == b'WEBP':
            return {}
        elif suffix == '.blend' and header.startswith((b'BLENDER', b'\x28\xb5\x2f\xfd', b'\x1f\x8b')):
            return {}
        elif suffix == '.glb' and len(header) >= 20:
            magic, version, length, chunk_size, kind = struct.unpack('<4sIIII', header[:20])
            if (magic, version, length, kind) == (b'glTF', 2, size, 0x4e4f534a) and 1 <= chunk_size <= min(size - 20, 16 * MIB):
                source.seek(20)
                try:
                    doc = json.loads(source.read(chunk_size))
                    if doc['asset']['version'] == '2.0':
                        return {}
                except (ValueError, KeyError, TypeError, RecursionError):
                    pass
    raise StudioError(422, f'文件内容与 {suffix} 格式不符。')


class AssetDrafts:
    def __init__(self, workspace):
        self.root = Path(workspace).resolve() / 'asset-drafts'
        self.lock = threading.Lock()

    def _folder(self, asset):
        if not ID.fullmatch(asset):
            raise StudioError(404, '找不到资产草稿。')
        return inside(self.root, asset)

    def _load(self, asset, include_trash=False):
        folder = self._folder(asset)
        draft = read_json(inside(folder, 'draft.json'))
        if not draft or (draft.get('trashedAt') and not include_trash):
            raise StudioError(404, '找不到资产草稿，已删除的草稿可在回收站恢复。')
        return folder, draft

    def _save(self, folder, draft):
        draft['updated'] = timestamp()
        atomic_json(inside(folder, 'draft.json'), draft)

    @staticmethod
    def _detail(draft):
        return {key: draft.get(key) for key in ('id', 'name', 'brief', 'selected', 'concepts', 'models', 'updated')}

    def snapshot(self, asset=None):
        with self.lock:
            if asset is not None:
                return self._detail(self._load(asset)[1])
            summary = {'drafts': [], 'trash': []}
            if self.root.is_dir():
                for path in self.root.iterdir():
                    if not ID.fullmatch(path.name) or not (path / 'draft.json').is_file():
                        continue
                    _, draft = self._load(path.name, include_trash=True)
                    group = 'trash' if draft.get('trashedAt') else 'drafts'
                    card = {key: draft.get(key) for key in ('id', 'name', 'selected', 'updated', 'trashedAt')}
                    card['count'] = len(draft.get('concepts', [])) + len(draft.get('models', []))
                    summary[group].append(card)
            for rows in summary.values():
                rows.sort(key=lambda row: row['updated'], reverse=True)
            return summary

    def create(self, body):
        only_fields(body, 'name', 'brief')
        asset = uuid.uuid4().hex
        draft = dict(id=asset, name=text_field(body, 'name', 72, True), brief=text_field(body, 'brief', 3000),
                     selected=None, concepts=[], models=[])
        with self.lock:
            self._save(self._folder(asset), draft)
        return self._detail(draft)

    def select(self, asset, body):
        only_fields(body, 'id')
        with self.lock:
            folder, draft = self._load(asset)
            candidate = body.get('id')
            if not any(row['id'] == candidate for row in draft['concepts']):
                raise StudioError(404, '找不到对应的图片。')
            draft['selected'] = candidate
            self._save(folder, draft)
            return self._detail(draft)

    def set_trashed(self, asset, trashed, body):
        only_fields(body)
        with self.lock:
            folder, draft = self._load(asset, include_trash=True)
            if trashed and not draft.get('trashedAt'):
                draft['trashedAt'] = timestamp()
                self._save(folder, draft)
            elif not trashed and draft.pop('trashedAt', None):
                self._save(folder, draft)
        return self.snapshot()

    def _verified_file(self, folder, record):
        path = inside(folder, f"files/{record['filename']}")
        if not path.is_file() or sha256(path) != record['sha256']:
            raise StudioError(422, '归档文件已变更或缺失。')
        return path

    def file(self, asset, artifact_id):
        with self.lock:
            folder, draft = self._load(asset)
            record = next((row for row in draft['concepts'] + draft['models'] if row['id'] == artifact_id), None)
            if not record:
                raise StudioError(404, '找不到归档文件。')
            path = self._verified_file(folder, record)
            return path, record.get('originalName', record['filename'])

    def import_path(self, asset, path):
        """把本机生成或已有的文件复制进资产库，保留原文件。"""
        path = Path(path)
        with path.open('rb') as source:
            return self.import_file(asset, path.name, path.stat().st_size, source)

    def import_file(self, asset, name, size, source):
        if not isinstance(name, str) or not 1 <= len(name) <= 245 or re.search(r'[/\\:\x00-\x1f\x7f]', name):
            raise StudioError(400, '文件名无效。')
        suffix = Path(name).suffix.lower()
        if suffix not in FORMATS:
            raise StudioError(415, '请选择 PNG、JPG、WebP、BLEND 或 GLB 文件。')
        section, _, limit = FORMATS[suffix]
        if type(size) is not int or size <= 0:
            raise StudioError(400, '文件为空或长度无效。')
        if size > limit:
            raise StudioError(413, f'{suffix} 文件超过 {limit // MIB} MiB。')

        with self.lock:
            folder, _ = self._load(asset)
            directory = inside(folder, 'files')
            directory.mkdir(exist_ok=True)
        file_id = uuid.uuid4().hex
        filename = file_id + suffix
        target = inside(directory, filename)
        temporary = inside(directory, file_id + '.upload')
        digest = hashlib.sha256()
        try:
            with temporary.open('xb') as output:
                remaining = size
                while remaining:
                    block = source.read(min(remaining, 256 * 1024))
                    if not block:
                        raise StudioError(400, '上传未完成。')
                    remaining -= len(block)
                    digest.update(block)
                    output.write(block)
            fields = validate_file(temporary, suffix, size)
            record = dict(id=file_id, filename=filename, originalName=name, bytes=size, sha256=digest.hexdigest(), **fields)
            with self.lock:
                folder, draft = self._load(asset)
                temporary.replace(target)
                try:
                    draft[section].append(record)
                    self._save(folder, draft)
                except Exception:
                    target.unlink(missing_ok=True)
                    raise
                return self._detail(draft)
        finally:
            temporary.unlink(missing_ok=True)
