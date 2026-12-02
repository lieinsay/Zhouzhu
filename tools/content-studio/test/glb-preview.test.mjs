import test from 'node:test';
import assert from 'node:assert/strict';
import { previewGlb } from '../public/glb-preview.js';
import { prepareMesh } from '../public/model-viewer.js';

function makeGlb() {
  const doc = {
    asset: {version: '2.0'}, buffers: [{byteLength: 44}],
    bufferViews: [{buffer: 0, byteLength: 36}, {buffer: 0, byteOffset: 36, byteLength: 6}],
    accessors: [{bufferView: 0, componentType: 5126, count: 3, type: 'VEC3'},
                {bufferView: 1, componentType: 5123, count: 3, type: 'SCALAR'}],
    meshes: [{primitives: [{attributes: {POSITION: 0}, indices: 1}]}],
    nodes: [{translation: [2, 0, 0], children: [1]}, {mesh: 0, translation: [0, 1, 0], scale: [2, 1, 1]}],
    scenes: [{nodes: [0]}],
  };
  const json = Buffer.from(JSON.stringify(doc));
  const padded = Math.ceil(json.length / 4) * 4;
  const buffer = new ArrayBuffer(28 + padded + 44);
  const view = new DataView(buffer);
  [0x46546c67, 2, buffer.byteLength, padded, 0x4e4f534a].forEach((value, i) => view.setUint32(i * 4, value, true));
  new Uint8Array(buffer, 20, padded).fill(32);
  new Uint8Array(buffer, 20, json.length).set(json);
  view.setUint32(20 + padded, 44, true);
  view.setUint32(24 + padded, 0x004e4942, true);
  const data = 28 + padded;
  [0,0,0, 1,0,0, 0,1,0].forEach((value, i) => view.setFloat32(data + i * 4, value, true));
  [0,1,2].forEach((value, i) => view.setUint16(data + 36 + i * 2, value, true));
  return buffer;
}

test('GLB scene transforms and triangle indices reach the existing shape viewer', () => {
  const mesh = previewGlb(makeGlb());
  assert.deepEqual(mesh.parts[0].positions, [2,1,0, 4,1,0, 2,2,0]);
  assert.equal(prepareMesh(mesh, {}).triangles, 1);
});

test('bad GLB headers and out-of-bounds binary data cannot become previews', () => {
  assert.throws(() => previewGlb(new ArrayBuffer(10)), /GLB/);
  assert.throws(() => previewGlb(makeGlb().slice(0, -3)), /GLB/);
});
