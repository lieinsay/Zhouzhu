"""从本机 HTTP 入口走资产制作用例，使用确定性的图片和 GLB 代替付费生成。"""
import hashlib
import json
import os
import struct
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
import zlib
from pathlib import Path
from unittest.mock import patch

from server import StudioServer
from studio.asset_generation import collect_codex_images
from studio.local_glb import compile_glb, geometry, indexed_normals


def png(red):
    def chunk(tag, body):
        return struct.pack('>I', len(body)) + tag + body + struct.pack('>I', zlib.crc32(tag + body))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 1, 1, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(bytes([0, red, 90, 30]))) + chunk(b'IEND', b''))


def triangle_glb():
    points = struct.pack('<9f', 0,0,0, 1,0,0, 0,1,0)
    doc = dict(asset=dict(version='2.0'), buffers=[dict(byteLength=len(points))],
               bufferViews=[dict(buffer=0, byteLength=len(points))],
               accessors=[dict(type='VEC3', componentType=5126, count=3, bufferView=0)],
               meshes=[dict(primitives=[dict(attributes=dict(POSITION=0))])],
               nodes=[dict(mesh=0)], scenes=[dict(nodes=[0])], scene=0)
    payload = json.dumps(doc).encode('ascii')
    payload += b' ' * (-len(payload) % 4)
    header = struct.pack('<4sIIII', b'glTF', 2, 28 + len(payload) + len(points), len(payload), 0x4e4f534a)
    return header + payload + struct.pack('<II', len(points), 0x004e4942) + points


class AssetDraftTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.workspace = Path(self.temp.name)
        self.studio = StudioServer(workspace_directory=self.workspace, quiet=True)
        self.addCleanup(self.studio.close)
        self.url = self.studio.start(0)
        self.base = '/api/art-drafts'
        status, self.draft = self.request(self.base, dict(name='码头提灯', brief='保留提手空隙'))
        self.assertEqual(status, 201)
        self.asset = self.base + '/' + self.draft['id']

    def request(self, path, body=None, headers=None):
        data = None if body is None else json.dumps(body).encode()
        request = urllib.request.Request(self.url + path, data,
                                         {'Content-Type': 'application/json', **(headers or {})})
        try:
            response = urllib.request.urlopen(request, timeout=5)
        except urllib.error.HTTPError as error:
            response = error
        with response:
            payload = response.read()
            return response.status, json.loads(payload) if response.headers.get_content_type() == 'application/json' else payload

    def start(self, kind, **options):
        engine = 'gpt-6.2-astra' if kind == 'model' else 'gpt-6.2-sol'
        return self.request(self.asset + '/jobs', dict(kind=kind, model=engine, **options))

    def job_dir(self, job):
        return self.workspace / 'asset-drafts' / self.draft['id'] / 'jobs' / job['id']

    def job_action(self, job, action):
        return self.request(self.asset + '/jobs/' + job['id'] + '/' + action, {})

    def test_human_control_and_versions(self):
        self.assertEqual(self.request('/asset-drafts.html')[0], 200)
        self.assertEqual(self.start('model', concept=None)[0], 409)
        _, state = self.start('concept', count=2, notes='铁提手')
        job = state['jobs'][-1]
        self.assertIn('SKILL.md', job['instructions'])
        out = self.job_dir(job) / 'output'
        (out / 'concept-01.png').write_bytes(png(20))
        (out / 'concept-02.png').write_bytes(png(20))
        self.assertEqual(self.job_action(job, 'collect')[0], 422)
        (out / 'concept-02.png').write_bytes(png(30))
        status, state = self.job_action(job, 'collect')
        self.assertEqual(status, 200)
        first, second = state['concepts']
        self.assertIsNone(state['selected'])
        self.assertEqual(self.request(self.asset + '/files/' + second['id']), (200, png(30)))

        self.assertEqual(self.request(self.asset + '/select', dict(id=second['id']))[0], 200)
        wrong_engine = dict(kind='model', model='gpt-6.2-sol', concept=second['id'])
        self.assertEqual(self.request(self.asset + '/jobs', wrong_engine)[0], 400)
        self.assertEqual(self.start('model', concept=first['id'])[0], 409)
        _, state = self.start('model', concept=second['id'])
        job = state['jobs'][-1]
        folder = self.job_dir(job)
        self.assertEqual((folder / 'concept.png').read_bytes(), png(30))
        request = json.loads((folder / 'request.json').read_text(encoding='utf-8'))
        self.assertEqual(request['conceptSha256'], hashlib.sha256(png(30)).hexdigest())
        self.assertEqual(self.request(self.asset + '/select', dict(id=first['id']))[0], 409)
        (folder / 'output/model.glb').write_bytes(b'invalid')
        self.assertEqual(self.job_action(job, 'collect')[0], 422)
        (folder / 'output/model.glb').write_bytes(triangle_glb())
        _, state = self.job_action(job, 'collect')
        model = state['models'][0]
        self.assertEqual((model['concept'], model['triangles']), (second['id'], 1))
        self.assertEqual(self.request(self.asset + '/files/' + model['id']), (200, triangle_glb()))
        _, state = self.request(self.asset + '/review', dict(id=model['id']))
        self.assertEqual(state['accepted'], model['id'])
        _, state = self.request(self.asset + '/select', dict(id=first['id']))
        self.assertIsNone(state['accepted'])
        self.assertEqual(state['models'][0]['id'], model['id'])
        self.assertEqual(self.request(self.asset + '/review', dict(id=model['id']))[0], 409)
        self.assertFalse((self.workspace / 'draft.json').exists())

    def test_automatic_worker_and_failure_recovery(self):
        ready = threading.Event()
        def worker(folder, request):
            self.assertEqual(request['model'], 'gpt-6.2-sol')
            self.assertTrue(ready.wait(3))
            (folder / 'output/concept-01.png').write_bytes(png(55))
        self.studio.asset_drafts.runner = worker
        status, state = self.start('concept', auto=True)
        self.assertEqual(status, 201)
        job = state['jobs'][-1]
        self.assertEqual(job['status'], 'running')
        try:
            self.assertEqual(self.job_action(job, 'run')[0], 409)
            self.assertEqual(self.start('concept', auto=True)[0], 409)
        finally:
            ready.set()
        current = self.wait_for_job('ready')
        self.assertEqual(len(current['concepts']), 1)

        def broken(_folder, _request):
            raise RuntimeError('测试连接失败')
        self.studio.asset_drafts.runner = broken
        _, state = self.start('concept', auto=True)
        current = self.wait_for_job('failed')
        self.assertEqual(current['jobs'][-1]['error'], '测试连接失败')
        self.assertEqual(self.job_action(state['jobs'][-1], 'cancel')[0], 200)
        self.assertEqual(self.start('concept')[0], 201)

    def wait_for_job(self, status):
        for _ in range(60):
            _, current = self.request(self.asset)
            if current['jobs'][-1]['status'] == status:
                return current
            time.sleep(.05)
        self.fail(f'任务没有到达 {status}')

    def test_origin_and_download_boundaries(self):
        self.assertEqual(self.request(self.base, dict(name='a', brief='b'), {'Origin': 'https://unrelated.invalid'})[0], 403)
        self.assertEqual(self.request(self.asset + '/files/unknown')[0], 404)

    def test_local_model_plan_produces_an_actual_glb(self):
        _, state = self.start('concept')
        job = state['jobs'][-1]
        (self.job_dir(job) / 'output/concept-01.png').write_bytes(png(65))
        _, state = self.job_action(job, 'collect')
        concept = state['concepts'][0]['id']
        self.request(self.asset + '/select', dict(id=concept))
        _, state = self.start('model', concept=concept)
        job = state['jobs'][-1]
        part = dict(name='陶罐', shape='lathe', center=[0,0,0], size=[1,1,1], rotation=[0,0,0],
                    color=[.6,.4,.3], roughness=.8, metallic=0, profile=[[0,0],[.2,0],[.22,.25],[.18,.3],[.15,.27],[0,.04]],
                    vertices=[], triangles=[])
        plan = dict(parts=[part])
        output = self.job_dir(job) / 'output'
        (output / 'model-plan.json').write_text(json.dumps(plan), encoding='utf-8')
        status, state = self.job_action(job, 'collect')
        self.assertEqual(status, 200)
        model = state['models'][0]
        self.assertEqual((model['concept'], model['model']), (concept, 'gpt-6.2-astra'))
        self.assertGreater(model['triangles'], 150)
        self.assertEqual(self.request(self.asset + '/files/' + model['id'])[1], compile_glb(plan))
        for shape in ('box', 'cylinder', 'ellipsoid', 'torus', 'lathe'):
            normals, indices = indexed_normals(*geometry({**part, 'shape': shape}))
            self.assertGreaterEqual(len(indices), 36)
            self.assertTrue(all(abs(sum(x*x for x in normal) - 1) < 1e-6 for normal in normals))

    def test_builtin_image_collection_uses_current_codex_thread(self):
        home = self.workspace / 'codex-home'
        folder = self.workspace / 'job'
        (folder / 'output').mkdir(parents=True)
        thread = '11111111-1111-4111-a111-111111111111'
        target = home / 'generated_images' / thread
        target.mkdir(parents=True)
        (target.parent / 'other-job.png').write_bytes(png(23))
        (target / 'ig_result.png').write_bytes(png(61))
        events = folder / 'codex-events.jsonl'
        events.write_text(json.dumps(dict(type='thread.started', thread_id=thread)) + '\n', encoding='utf-8')
        with patch.dict(os.environ, CODEX_HOME=str(home)):
            self.assertTrue(collect_codex_images(folder, events, 1))
        self.assertEqual((folder / 'output/concept-01.png').read_bytes(), png(61))
