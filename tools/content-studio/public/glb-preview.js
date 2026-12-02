import { transformPoint } from './model-viewer.js';

const BINARY = 0x004e4942;
const JSON_CHUNK = 0x4e4f534a;
const LIMIT = 100000;
const COMPONENT = {
  5120: [1, 'getInt8', 127], 5121: [1, 'getUint8', 255],
  5122: [2, 'getInt16', 32767], 5123: [2, 'getUint16', 65535],
  5125: [4, 'getUint32', 4294967295], 5126: [4, 'getFloat32', 1],
};

function localMatrix(node) {
  if (node.matrix) {
    if (node.matrix.length !== 16 || !node.matrix.every(Number.isFinite)) throw new Error('节点矩阵无效。');
    return node.matrix;
  }
  const [x, y, z, w] = node.rotation || [0, 0, 0, 1];
  const [a, b, c] = node.scale || [1, 1, 1];
  return [
    a * (1 - 2 * (y*y + z*z)), a * 2 * (x*y + z*w), a * 2 * (x*z - y*w), 0,
    b * 2 * (x*y - z*w), b * (1 - 2 * (x*x + z*z)), b * 2 * (y*z + x*w), 0,
    c * 2 * (x*z + y*w), c * 2 * (y*z - x*w), c * (1 - 2 * (x*x + y*y)), 0,
    ...(node.translation || [0, 0, 0]), 1,
  ];
}

function compose(a, b) {
  return b.map((_, index) => {
    const row = index % 4, column = index - row;
    return a[row] * b[column] + a[row+4] * b[column+1] + a[row+8] * b[column+2] + a[row+12] * b[column+3];
  });
}

function accessor(doc, binary, index, type) {
  const spec = doc.accessors?.[index], view = doc.bufferViews?.[spec?.bufferView];
  const component = COMPONENT[spec?.componentType], channels = type === 'VEC3' ? 3 : 1;
  if (spec?.type !== type || !view || view.buffer !== 0 || !component || spec.sparse || view.extensions?.EXT_meshopt_compression) {
    throw new Error('该网格编码需要在 Blender 或 Godot 中查看。');
  }
  if (type === 'SCALAR' && ![5121, 5123, 5125].includes(spec.componentType)) throw new Error('网格索引格式无效。');
  const [bytes, read, divisor] = component;
  const size = bytes * channels, stride = view.byteStride ?? size;
  const start = (view.byteOffset ?? 0) + (spec.byteOffset ?? 0);
  const end = start + (spec.count - 1) * stride + size;
  if (!Number.isSafeInteger(spec.count) || spec.count < 1 || spec.count > LIMIT * 3 ||
      !Number.isSafeInteger(start) || start < 0 || !Number.isSafeInteger(stride) || stride < size ||
      end > (view.byteOffset ?? 0) + view.byteLength || end > binary.byteLength) throw new Error('网格数据大小或偏移无效。');
  return {
    count: spec.count,
    read: (i, channel = 0) => {
      const value = binary[read](start + i * stride + channel * bytes, true);
      return spec.normalized ? Math.max(-1, value / divisor) : value;
    },
  };
}

export function previewGlb(buffer) {
  const data = new DataView(buffer);
  if (data.byteLength < 28 || data.getUint32(0, true) !== 0x46546c67 || data.getUint32(4, true) !== 2 ||
      data.getUint32(8, true) !== data.byteLength || data.getUint32(16, true) !== JSON_CHUNK) throw new Error('GLB 文件无效。');
  const jsonBytes = data.getUint32(12, true), binHeader = 20 + jsonBytes;
  if (binHeader + 8 > data.byteLength || data.getUint32(binHeader + 4, true) !== BINARY ||
      binHeader + 8 + data.getUint32(binHeader, true) !== data.byteLength) throw new Error('GLB 缺少嵌入的网格数据。');
  const doc = JSON.parse(new TextDecoder().decode(new Uint8Array(buffer, 20, jsonBytes)));
  const binary = new DataView(buffer, binHeader + 8), parts = [];
  let triangles = 0;
  const addMesh = (mesh, matrix) => {
    for (const primitive of mesh.primitives) {
      if ((primitive.mode ?? 4) !== 4) continue;
      const xyz = accessor(doc, binary, primitive.attributes.POSITION, 'VEC3');
      const idx = primitive.indices === undefined ? null : accessor(doc, binary, primitive.indices, 'SCALAR');
      const total = idx?.count ?? xyz.count;
      if (total % 3) throw new Error('GLB 三角网格数据不完整。');
      triangles += total / 3;
      if (triangles > LIMIT) throw new Error('模型超过网页形体预览的 10 万面上限，请下载查看原始 GLB。');
      const positions = new Array(xyz.count * 3), indices = new Array(total);
      for (let i = 0; i < xyz.count; i++) {
        const [x, y, z] = transformPoint(matrix, [xyz.read(i), xyz.read(i, 1), xyz.read(i, 2)]);
        positions[i*3] = x; positions[i*3+1] = y; positions[i*3+2] = z;
      }
      for (let i = 0; i < total; i++) indices[i] = idx ? idx.read(i) : i;
      const color = doc.materials?.[primitive.material]?.pbrMetallicRoughness?.baseColorFactor?.slice(0, 3);
      parts.push({ positions, indices, color });
    }
  };
  const visited = new Set();
  const walk = (index, parent, depth) => {
    const node = doc.nodes?.[index];
    if (!node || depth > 128 || visited.has(index)) throw new Error('GLB 场景节点无效。');
    visited.add(index);
    const matrix = compose(parent, localMatrix(node));
    if (node.mesh !== undefined) addMesh(doc.meshes[node.mesh], matrix);
    for (const child of node.children || []) walk(child, matrix, depth + 1);
  };
  const roots = doc.scenes?.[doc.scene ?? 0]?.nodes;
  if (!roots?.length) throw new Error('GLB 没有可预览的场景。');
  for (const root of roots) walk(root, localMatrix({}), 0);
  return { schemaVersion: 1, parts };
}
