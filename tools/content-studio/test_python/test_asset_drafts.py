"""用本机 HTTP 校验导入、下载、删除恢复和既有草稿的兼容性。"""
import hashlib
import json
import struct
import tempfile
import unittest
import urllib.error
import urllib.parse
import urllib.request
import zlib
from pathlib import Path

from server import StudioServer
from studio.common import atomic_json


def png():
    def chunk(tag, body):
        return struct.pack('>I', len(body)) + tag + body + struct.pack('>I', zlib.crc32(tag + body))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 1, 1, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(bytes([0, 40, 90, 30]))) + chunk(b'IEND', b''))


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
        status, self.draft, _ = self.request(self.base, dict(name='测试民居'))
        self.assertEqual(status, 201)
        self.asset = self.base + '/' + self.draft['id']
        self.folder = self.workspace / 'asset-drafts' / self.draft['id']

    def request(self, path, body=None, headers=None, method=None):
        content_type = 'application/octet-stream' if isinstance(body, bytes) else 'application/json'
        data = json.dumps(body).encode() if isinstance(body, dict) else body
        request = urllib.request.Request(self.url + path, data,
                                         {'Content-Type': content_type, **(headers or {})}, method=method)
        try:
            response = urllib.request.urlopen(request, timeout=5)
        except urllib.error.HTTPError as error:
            response = error
        with response:
            payload = response.read()
            result = json.loads(payload) if payload and response.headers.get_content_type() == 'application/json' else payload
            return response.status, result, response.headers

    def upload(self, name, data):
        return self.request(self.asset + '/files?' + urllib.parse.urlencode({'name': name}), data)

    def test_originals_download_and_standalone_blend(self):
        self.assertEqual(self.request('/asset-drafts.html')[0], 200)
        blend = b'BLENDER-v450' + b'test data for storage'
        files = [('民居.blend', blend, 'models', 'application/octet-stream'),
                 ('民居.glb', triangle_glb(), 'models', 'model/gltf-binary'),
                 ('参考.png', png(), 'concepts', 'image/png')]
        for name, data, kind, mime in files:
            with self.subTest(name=name):
                status, result, _ = self.upload(name, data)
                self.assertEqual(status, 201)
                record = result[kind][-1]
                self.assertEqual(record['originalName'], name)
                endpoint = self.asset + '/files/' + record['id']
                status, payload, headers = self.request(endpoint + '?download=1')
                self.assertEqual((status, payload, headers.get_content_type()), (200, data, mime))
                self.assertIn(urllib.parse.quote(name), headers['Content-Disposition'])
                self.assertEqual(self.request(endpoint, method='HEAD')[2]['Content-Length'], str(len(data)))
        _, state, _ = self.request(self.asset)
        self.assertIsNone(state['selected'])
        self.assertEqual(len(state['models']), 2)
        self.assertEqual(self.request(self.asset + '/jobs', {'kind': 'model', 'auto': True})[0], 404)

    def test_trash_restore_keeps_files_and_main_reference(self):
        _, state, _ = self.upload('样图.PNG', png())
        identity = state['concepts'][0]['id']
        status, state, _ = self.request(self.asset + '/select', dict(id=identity))
        self.assertEqual((status, state['selected']), (200, identity))
        status, listing, _ = self.request(self.asset + '/trash', {})
        self.assertEqual(status, 200)
        self.assertEqual(listing['drafts'], [])
        self.assertEqual((listing['trash'][0]['id'], listing['trash'][0]['count']), (self.draft['id'], 1))
        self.assertEqual(self.request(self.asset)[0], 404)
        self.assertEqual(self.request(self.asset + '/files/' + identity)[0], 404)
        self.assertEqual(self.upload('暂不导入.png', png())[0], 404)
        self.assertEqual((self.folder / 'files' / state['concepts'][0]['filename']).read_bytes(), png())
        status, listing, _ = self.request(self.asset + '/restore', {})
        self.assertEqual((status, listing['trash']), (200, []))
        self.assertEqual(self.request(self.asset)[1]['selected'], identity)
        self.assertEqual(self.request(self.asset + '/files/' + identity)[1], png())

    def test_legacy_selected_concept_remains_available(self):
        file_id = 'cafefeedcafefeedcafefeedcafefeed'
        folder = self.folder / 'files'
        folder.mkdir()
        (folder / (file_id + '.png')).write_bytes(png())
        old = dict(self.draft, selected=file_id, accepted=None, jobs=[{'kind': 'concept', 'status': 'pending'}],
                   concepts=[dict(id=file_id, filename=file_id + '.png', width=1, height=1,
                                  sha256=hashlib.sha256(png()).hexdigest())])
        atomic_json(self.folder / 'draft.json', old)
        _, state, _ = self.request(self.asset)
        self.assertEqual(state['selected'], file_id)
        self.assertNotIn('jobs', state)
        self.assertEqual(self.request(self.asset + '/files/' + file_id)[1], png())
        self.assertEqual(self.upload('新版本.blend', b'BLENDER-v450example')[0], 201)
        self.assertEqual(self.request(self.asset)[1]['selected'], file_id)
        self.assertEqual(json.loads((self.folder / 'draft.json').read_text(encoding='utf-8'))['jobs'], old['jobs'])

    def test_invalid_uploads_and_cross_origin_leave_archive_empty(self):
        self.assertEqual(self.upload('../旁路.png', png())[0], 400)
        self.assertEqual(self.upload('脚本.svg', b'<svg/>')[0], 415)
        self.assertEqual(self.upload('伪模型.blend', png())[0], 422)
        self.assertEqual(self.request(self.asset + '/trash', {}, {'Origin': 'https://unrelated.invalid'})[0], 403)
        self.assertEqual(self.request(self.asset)[1]['models'], [])
        self.assertEqual(list((self.folder / 'files').glob('*')), [])
