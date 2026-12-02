"""概念图定稿、三维版本、人工验收及本地 Codex 任务的独立状态。"""
import hashlib
import json
import re
import shutil
import struct
import subprocess
import threading
import uuid
from pathlib import Path

from .asset_generation import MAX_GLB_BYTES, MODELS, MODEL_ENGINE, run_codex, task_instruction
from .common import StudioError, atomic_json, read_json, timestamp
from .local_glb import write_glb

ID = re.compile(r'[0-9a-f]{32}')
STYLE = ('《州渚》精绘日式三维。东亚生活与工业器物，辨识清楚的轮廓，'
         '可信的结构、材料与接合，细致手绘质感，自然清亮的光色。整件单体，干净背景。')


def key():
    return uuid.uuid4().hex


def field(body, name, limit, required=False):
    value = body.get(name, '')
    if not isinstance(value, str) or len(value) > limit or (required and not value.strip()):
        raise StudioError(400, f'{name} 需要有效文本，最多 {limit} 字。')
    return value.strip()


def object_body(body, *allowed):
    if not isinstance(body, dict) or set(body) - set(allowed):
        raise StudioError(400, '任务请求字段无效。')


def inside(folder, name):
    path = (folder / name).resolve()
    if not path.is_relative_to(folder.resolve()):
        raise StudioError(422, '文件必须位于当前草稿内。')
    return path


def sha256(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest() if hasattr(hashlib, 'file_digest') else _hash_stream(source)


def _hash_stream(source):
    digest = hashlib.sha256()
    while block := source.read(256 * 1024):
        digest.update(block)
    return digest.hexdigest()


def read_png(path):
    if not path.is_file() or not 33 <= path.stat().st_size <= 24 * 1024 * 1024:
        raise StudioError(422, f'{path.name} 缺失或超过 24 MiB。')
    with path.open('rb') as source:
        header = source.read(24)
    if header[:16] != b'\x89PNG\r\n\x1a\n\0\0\0\rIHDR':
        raise StudioError(422, f'{path.name} 需要真实 PNG。')
    width, height = struct.unpack('>II', header[16:])
    if not 1 <= width <= 16384 or not 1 <= height <= 16384:
        raise StudioError(422, 'PNG 尺寸无效。')
    return dict(width=width, height=height)


def read_glb(path):
    if not path.is_file() or not 20 <= path.stat().st_size <= MAX_GLB_BYTES:
        raise StudioError(422, '缺少 model.glb 或文件超过 100 MiB。')
    try:
        with path.open('rb') as source:
            magic, version, length, chunk, kind = struct.unpack('<4sIIII', source.read(20))
            if (magic, version, length, kind) != (b'glTF', 2, path.stat().st_size, 0x4e4f534a):
                raise ValueError()
            if not 1 <= chunk <= min(16 * 1024 * 1024, length - 20) or chunk % 4:
                raise ValueError()
            doc = json.loads(source.read(chunk))
            # GLB 的预览与交付均要求缓冲区随文件提供。
            binary_length, binary_kind = struct.unpack('<II', source.read(8))
            if binary_kind != 0x004e4942 or 28 + chunk + binary_length != length:
                raise ValueError()
        buffers = doc['buffers']
        if (doc['asset']['version'] != '2.0' or len(buffers) != 1 or 'uri' in buffers[0]
                or type(buffers[0]['byteLength']) is not int or not 0 < buffers[0]['byteLength'] <= binary_length
                or any('uri' in image and not image['uri'].startswith('data:') for image in doc.get('images', []))):
            raise ValueError()
        triangles = 0
        for mesh in doc['meshes']:
            for primitive in mesh['primitives']:
                if primitive.get('mode', 4) != 4:
                    continue
                positions = doc['accessors'][primitive['attributes']['POSITION']]
                count = doc['accessors'][primitive['indices']]['count'] if 'indices' in primitive else positions['count']
                if positions['type'] != 'VEC3' or type(count) is not int or count < 3 or count % 3:
                    raise ValueError()
                triangles += count // 3
        if not triangles:
            raise ValueError()
    except (AttributeError, ValueError, TypeError, KeyError, IndexError, struct.error, RecursionError) as error:
        raise StudioError(422, 'GLB 必须包含嵌入的真实三角网格及资源。') from error
    return dict(triangles=triangles, bytes=length)


class AssetDrafts:
    def __init__(self, workspace, executable=None, runner=None):
        self.root = Path(workspace).resolve() / 'asset-drafts'
        self.runner = runner if runner is not None else lambda folder, request: run_codex(folder, request, executable)
        self.lock = threading.Lock()
        self.running = set()

    def _folder(self, asset):
        if not ID.fullmatch(asset):
            raise StudioError(404, '找不到资产草稿。')
        return inside(self.root, asset)

    def _load(self, asset):
        folder = self._folder(asset)
        draft = read_json(inside(folder, 'draft.json'))
        if not draft:
            raise StudioError(404, '找不到资产草稿。')
        return folder, draft

    def _save(self, folder, draft):
        draft['updated'] = timestamp()
        atomic_json(inside(folder, 'draft.json'), draft)

    def _job_folder(self, folder, job):
        return inside(folder, f"jobs/{job['id']}")

    def _summary(self, draft):
        return {k: draft[k] for k in ('id', 'name', 'updated', 'selected', 'accepted')}

    def snapshot(self, asset=None):
        with self.lock:
            if asset is not None:
                return self._load(asset)[1]
            drafts = [self._summary(self._load(path.name)[1]) for path in self.root.iterdir()
                      if ID.fullmatch(path.name) and path.is_dir()
                      and (path / 'draft.json').is_file()] if self.root.is_dir() else []
            return dict(drafts=sorted(drafts, key=lambda row: row['updated'], reverse=True))

    def create(self, body):
        object_body(body, 'name', 'brief')
        name = field(body, 'name', 72, True)
        brief = field(body, 'brief', 3000, True)
        asset = key()
        draft = dict(id=asset, name=name, brief=brief, selected=None, accepted=None,
                     concepts=[], models=[], jobs=[])
        with self.lock:
            self._save(self._folder(asset), draft)
        return draft

    @staticmethod
    def _find(rows, row_id):
        return next((row for row in rows if row['id'] == row_id), None)

    def _active_job(self, draft):
        return next((row for row in draft['jobs'] if row['status'] in ('pending', 'running', 'failed')), None)

    def _ensure_idle(self, draft):
        if self._active_job(draft):
            raise StudioError(409, '请先收取或关闭当前任务。')

    def choose(self, asset, body, kind):
        object_body(body, 'id')
        with self.lock:
            folder, draft = self._load(asset)
            self._ensure_idle(draft)
            if kind == 'select':
                candidate = self._find(draft['concepts'], body.get('id'))
                if not candidate:
                    raise StudioError(404, '找不到概念候选。')
                if draft['selected'] != candidate['id']:
                    draft['selected'], draft['accepted'] = candidate['id'], None
            else:
                candidate = self._find(draft['models'], body.get('id'))
                if not candidate or candidate['concept'] != draft['selected']:
                    raise StudioError(409, '验收模型必须来自当前选定的概念图。')
                self._verified_file(folder, candidate)
                draft['accepted'] = candidate['id']
            self._save(folder, draft)
            return draft

    def create_job(self, asset, body):
        object_body(body, 'kind', 'model', 'count', 'notes', 'auto', 'concept')
        kind, model, count = body.get('kind'), body.get('model'), body.get('count', 1)
        notes = field(body, 'notes', 1200)
        if kind not in ('concept', 'model') or model not in MODELS or type(count) is not int or not 1 <= count <= 3:
            raise StudioError(400, '请选择有效步骤、GPT-6.2 模型和 1～3 张候选。')
        if kind == 'model' and model != MODEL_ENGINE:
            raise StudioError(400, '三维草稿使用 GPT-6.2 Astra Max。')
        if type(body.get('auto', False)) is not bool:
            raise StudioError(400, '任务运行方式无效。')
        with self.lock:
            folder, draft = self._load(asset)
            self._ensure_idle(draft)
            selected = None
            if kind == 'model':
                selected = self._find(draft['concepts'], draft['selected'])
                if not selected or selected['id'] != body.get('concept'):
                    raise StudioError(409, '请先选定概念图，并以页面当前定稿发起 3D。')
            job = dict(id=key(), kind=kind, model=model, count=count if kind == 'concept' else 1,
                       status='pending', concept=selected['id'] if selected else None, created=timestamp())
            target = self._job_folder(folder, job)
            concept_source = self._verified_file(folder, selected) if selected else None
            (target / 'output').mkdir(parents=True)
            if concept_source:
                shutil.copyfile(concept_source, target / 'concept.png')
            request = dict(job, folder=target.as_posix(), name=draft['name'], brief=draft['brief'],
                           style=STYLE, notes=notes, conceptSha256=selected['sha256'] if selected else None,
                           provider='astra-local-glb' if selected else 'codex-image-generation')
            atomic_json(target / 'request.json', request)
            job['instructions'] = task_instruction(request, desktop=True)
            draft['jobs'].append(job)
            self._save(folder, draft)
            if body.get('auto'):
                self._start(folder, draft, job)
            return draft

    def _verified_file(self, folder, artifact):
        path = inside(folder, f"files/{artifact['filename']}")
        if not path.is_file() or sha256(path) != artifact['sha256']:
            raise StudioError(422, '草稿文件已变更，请重新收取一个版本。')
        return path

    def file(self, asset, artifact_id):
        with self.lock:
            folder, draft = self._load(asset)
            result = self._find(draft['concepts'] + draft['models'], artifact_id)
            if not result:
                raise StudioError(404, '找不到草稿文件。')
            return self._verified_file(folder, result)

    def _collect(self, folder, draft, job):
        target = self._job_folder(folder, job)
        output = inside(target, 'output')
        is_model = job['kind'] == 'model'
        if is_model:
            if draft['selected'] != job['concept']:
                raise StudioError(409, '本任务使用的概念图已不是当前定稿。')
            selected = self._find(draft['concepts'], job['concept'])
            if not selected or sha256(inside(target, 'concept.png')) != selected['sha256']:
                raise StudioError(422, '任务的定稿图已被改写。')
            model_path = inside(output, 'model.glb')
            plan_path = inside(output, 'model-plan.json')
            if not model_path.exists() and plan_path.is_file():
                if plan_path.stat().st_size > 5 * 1024 * 1024:
                    raise StudioError(422, '建模描述超过 5 MiB。')
                try:
                    write_glb(read_json(plan_path), model_path)
                except (TypeError, KeyError, ValueError, OverflowError) as error:
                    raise StudioError(422, f'无法从建模描述导出 GLB：{error}') from error
        names = ['model.glb'] if is_model else [f'concept-{n:02d}.png' for n in range(1, job['count'] + 1)]
        files = [(inside(output, name), name) for name in names]
        inspect = read_glb if is_model else read_png
        to_add = []
        for source, filename in files:
            details = inspect(source)
            artifact = dict(id=key(), job=job['id'], concept=job['concept'], model=job['model'],
                            sha256=sha256(source), **details)
            artifact['filename'] = artifact['id'] + Path(filename).suffix
            to_add.append((artifact, source))
        if len({artifact['sha256'] for artifact, _ in to_add}) != len(to_add):
            raise StudioError(422, '候选须为独立图像，请替换重复文件后重新收取。')
        destination = inside(folder, 'files')
        destination.mkdir(exist_ok=True)
        staged = []
        try:
            for artifact, source in to_add:
                path = inside(destination, artifact['filename'])
                staged.append(path)
                shutil.copyfile(source, path)
                if sha256(path) != artifact['sha256']:
                    raise StudioError(409, '任务输出在收取时发生变化，请重试。')
            draft['models' if is_model else 'concepts'].extend(artifact for artifact, _ in to_add)
            job['status'] = 'ready'
            job.pop('error', None)
            self._save(folder, draft)
        except Exception:
            for path in staged:
                path.unlink(missing_ok=True)
            raise

    def _start(self, folder, draft, job):
        job['status'] = 'running'
        job.pop('error', None)
        self._save(folder, draft)
        self.running.add(job['id'])
        threading.Thread(target=self._work, args=(draft['id'], job['id']), daemon=True).start()

    def _work(self, asset, job_id):
        try:
            with self.lock:
                folder, draft = self._load(asset)
                job = self._find(draft['jobs'], job_id)
                target = self._job_folder(folder, job)
            self.runner(target, read_json(target / 'request.json'))
            with self.lock:
                folder, draft = self._load(asset)
                self._collect(folder, draft, self._find(draft['jobs'], job_id))
        except Exception as error:
            with self.lock:
                folder, draft = self._load(asset)
                job = self._find(draft['jobs'], job_id)
                job['status'] = 'failed'
                job['error'] = ('Codex 任务超时。可收取已写入的输出，或关闭后重新发起。'
                                if isinstance(error, subprocess.TimeoutExpired) else str(error))
                self._save(folder, draft)
        finally:
            with self.lock:
                self.running.discard(job_id)

    def job_action(self, asset, job_id, action, body):
        object_body(body)
        with self.lock:
            folder, draft = self._load(asset)
            job = self._find(draft['jobs'], job_id)
            if not job or job is not self._active_job(draft):
                raise StudioError(409, '该任务已经关闭或收取。')
            if job_id in self.running:
                raise StudioError(409, 'Codex 正在执行该任务。')
            if action == 'collect':
                self._collect(folder, draft, job)
            elif action == 'cancel':
                job['status'] = 'closed'
                self._save(folder, draft)
            else:
                self._start(folder, draft, job)
            return draft

    def work_status(self, asset):
        with self.lock:
            _, draft = self._load(asset)
            for job in draft['jobs']:
                if job['status'] == 'running' and job['id'] not in self.running:
                    job['status'] = 'failed'
                    job['error'] = '上一次工坊已停止。可以收取已有文件或重新运行。'
            return draft
