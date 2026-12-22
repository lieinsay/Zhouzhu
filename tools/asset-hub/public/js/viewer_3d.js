// Zero-dependency WebGL 3D Model Viewer (GLB + OBJ) with 1.7m Human Scale Reference

function mat4Identity() {
  return new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]);
}

function mat4Multiply(a, b) {
  const out = new Float32Array(16);
  for (let c = 0; c < 4; c++) {
    for (let r = 0; r < 4; r++) {
      out[c * 4 + r] =
        a[0 * 4 + r] * b[c * 4 + 0] +
        a[1 * 4 + r] * b[c * 4 + 1] +
        a[2 * 4 + r] * b[c * 4 + 2] +
        a[3 * 4 + r] * b[c * 4 + 3];
    }
  }
  return out;
}

function mat4FromTRS(t, q, s) {
  const [tx, ty, tz] = t || [0, 0, 0];
  const [qx, qy, qz, qw] = q || [0, 0, 0, 1];
  const [sx, sy, sz] = s || [1, 1, 1];
  const x2 = qx + qx, y2 = qy + qy, z2 = qz + qz;
  const xx = qx * x2, xy = qx * y2, xz = qx * z2;
  const yy = qy * y2, yz = qy * z2, zz = qz * z2;
  const wx = qw * x2, wy = qw * y2, wz = qw * z2;
  return new Float32Array([
    (1 - (yy + zz)) * sx, (xy + wz) * sx, (xz - wy) * sx, 0,
    (xy - wz) * sy, (1 - (xx + zz)) * sy, (yz + wx) * sy, 0,
    (xz + wy) * sz, (yz - wx) * sz, (1 - (xx + yy)) * sz, 0,
    tx, ty, tz, 1,
  ]);
}

function mat4Perspective(fovyRad, aspect, near, far) {
  const f = 1 / Math.tan(fovyRad / 2);
  const nf = 1 / (near - far);
  return new Float32Array([
    f / aspect, 0, 0, 0,
    0, f, 0, 0,
    0, 0, (far + near) * nf, -1,
    0, 0, 2 * far * near * nf, 0,
  ]);
}

function mat4LookAt(eye, target, up) {
  let zx = eye[0] - target[0], zy = eye[1] - target[1], zz = eye[2] - target[2];
  let zl = Math.hypot(zx, zy, zz) || 1;
  zx /= zl; zy /= zl; zz /= zl;
  let xx = up[1] * zz - up[2] * zy;
  let xy = up[2] * zx - up[0] * zz;
  let xz = up[0] * zy - up[1] * zx;
  let xl = Math.hypot(xx, xy, xz) || 1;
  xx /= xl; xy /= xl; xz /= xl;
  const yx = zy * xz - zz * xy;
  const yy = zz * xx - zx * xz;
  const yz = zx * xy - zy * xx;
  return new Float32Array([
    xx, yx, zx, 0,
    xy, yy, zy, 0,
    xz, yz, zz, 0,
    -(xx * eye[0] + xy * eye[1] + xz * eye[2]),
    -(yx * eye[0] + yy * eye[1] + yz * eye[2]),
    -(zx * eye[0] + zy * eye[1] + zz * eye[2]),
    1,
  ]);
}

function transformPoint(m, x, y, z) {
  return [
    m[0] * x + m[4] * y + m[8] * z + m[12],
    m[1] * x + m[5] * y + m[9] * z + m[13],
    m[2] * x + m[6] * y + m[10] * z + m[14],
  ];
}

function transformNormal(m, x, y, z) {
  const nx = m[0] * x + m[4] * y + m[8] * z;
  const ny = m[1] * x + m[5] * y + m[9] * z;
  const nz = m[2] * x + m[6] * y + m[10] * z;
  const len = Math.hypot(nx, ny, nz) || 1;
  return [nx / len, ny / len, nz / len];
}

// ---- GLB Parser ----

const TYPE_COMPONENTS = { SCALAR: 1, VEC2: 2, VEC3: 3, VEC4: 4, MAT4: 16 };
const COMP_BYTES = { 5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4 };

function readAccessor(gltf, binBuffer, accIndex) {
  const acc = gltf.accessors[accIndex];
  const bv = gltf.bufferViews[acc.bufferView];
  const compCount = TYPE_COMPONENTS[acc.type] || 1;
  const compSize = COMP_BYTES[acc.componentType] || 4;
  const stride = bv.byteStride || compCount * compSize;
  const baseOffset = (bv.byteOffset || 0) + (acc.byteOffset || 0);
  const view = new DataView(binBuffer, baseOffset);
  const out = new Float32Array(acc.count * compCount);
  const norm = Boolean(acc.normalized);

  for (let i = 0; i < acc.count; i++) {
    const rowOff = i * stride;
    for (let c = 0; c < compCount; c++) {
      const off = rowOff + c * compSize;
      let val = 0;
      switch (acc.componentType) {
        case 5126: val = view.getFloat32(off, true); break;
        case 5123: val = view.getUint16(off, true); if (norm) val /= 65535; break;
        case 5125: val = view.getUint32(off, true); break;
        case 5121: val = view.getUint8(off); if (norm) val /= 255; break;
        case 5122: val = view.getInt16(off, true); if (norm) val = Math.max(-1, val / 32767); break;
        case 5120: val = view.getInt8(off); if (norm) val = Math.max(-1, val / 127); break;
      }
      out[i * compCount + c] = val;
    }
  }
  return out;
}

async function decodeImageFromBlob(blob) {
  return new Promise((resolve, reject) => {
    const url = URL.createObjectURL(blob);
    const img = new Image();
    img.onload = () => { URL.revokeObjectURL(url); resolve(img); };
    img.onerror = (err) => { URL.revokeObjectURL(url); reject(err); };
    img.src = url;
  });
}

async function parseGlb(arrayBuffer) {
  const header = new DataView(arrayBuffer, 0, 12);
  const magic = header.getUint32(0, true);
  if (magic !== 0x46546c67) throw new Error("不是有效的 GLB 文件");
  const totalLen = header.getUint32(8, true);

  let offset = 12;
  let gltf = null;
  let binBuffer = null;
  while (offset + 8 <= totalLen) {
    const chunkLen = new DataView(arrayBuffer, offset, 8).getUint32(0, true);
    const chunkType = new DataView(arrayBuffer, offset, 8).getUint32(4, true);
    offset += 8;
    if (chunkType === 0x4e4f534a) {
      const jsonText = new TextDecoder("utf-8").decode(new Uint8Array(arrayBuffer, offset, chunkLen));
      gltf = JSON.parse(jsonText);
    } else if (chunkType === 0x004e4942) {
      binBuffer = arrayBuffer.slice(offset, offset + chunkLen);
    }
    offset += chunkLen;
  }
  if (!gltf || !binBuffer) throw new Error("GLB 缺少场景或几何数据块");

  // Decode embedded textures
  const decodedImages = [];
  if (Array.isArray(gltf.images)) {
    for (const imgDef of gltf.images) {
      let imgEl = null;
      try {
        if (imgDef.bufferView !== undefined) {
          const bv = gltf.bufferViews[imgDef.bufferView];
          const bytes = new Uint8Array(binBuffer, bv.byteOffset || 0, bv.byteLength);
          imgEl = await decodeImageFromBlob(new Blob([bytes], { type: imgDef.mimeType || "image/png" }));
        } else if (imgDef.uri && imgDef.uri.startsWith("data:")) {
          const res = await fetch(imgDef.uri);
          imgEl = await decodeImageFromBlob(await res.blob());
        }
      } catch {
        imgEl = null;
      }
      decodedImages.push(imgEl);
    }
  }

  const meshesOut = [];
  const sceneIdx = gltf.scene ?? 0;
  const rootNodes = gltf.scenes?.[sceneIdx]?.nodes || (gltf.nodes ? gltf.nodes.map((_, i) => i) : []);

  function walkNode(nodeIdx, parentMat) {
    const node = gltf.nodes?.[nodeIdx];
    if (!node) return;
    const local = node.matrix
      ? new Float32Array(node.matrix)
      : mat4FromTRS(node.translation, node.rotation, node.scale);
    const world = mat4Multiply(parentMat, local);

    if (node.mesh !== undefined && gltf.meshes?.[node.mesh]) {
      const mesh = gltf.meshes[node.mesh];
      for (const prim of mesh.primitives || []) {
        if (prim.mode !== undefined && prim.mode !== 4) continue;
        if (prim.attributes?.POSITION === undefined) continue;
        const posRaw = readAccessor(gltf, binBuffer, prim.attributes.POSITION);
        const normRaw = prim.attributes.NORMAL !== undefined
          ? readAccessor(gltf, binBuffer, prim.attributes.NORMAL)
          : null;
        const uvRaw = prim.attributes.TEXCOORD_0 !== undefined
          ? readAccessor(gltf, binBuffer, prim.attributes.TEXCOORD_0)
          : null;
        const colAcc = prim.attributes.COLOR_0 !== undefined ? gltf.accessors[prim.attributes.COLOR_0] : null;
        const colRaw = prim.attributes.COLOR_0 !== undefined
          ? readAccessor(gltf, binBuffer, prim.attributes.COLOR_0)
          : null;
        const colStride = colAcc ? (TYPE_COMPONENTS[colAcc.type] || 3) : 3;

        let indices;
        if (prim.indices !== undefined) {
          const idxRaw = readAccessor(gltf, binBuffer, prim.indices);
          indices = new Uint32Array(idxRaw.length);
          for (let i = 0; i < idxRaw.length; i++) indices[i] = idxRaw[i];
        } else {
          const vcount = posRaw.length / 3;
          indices = new Uint32Array(vcount);
          for (let i = 0; i < vcount; i++) indices[i] = i;
        }

        const triVerts = indices.length;
        const positions = new Float32Array(triVerts * 3);
        const normals = new Float32Array(triVerts * 3);
        const uvs = new Float32Array(triVerts * 2);
        const colors = new Float32Array(triVerts * 3);

        for (let i = 0; i < triVerts; i++) {
          const vi = indices[i];
          const p = transformPoint(world, posRaw[vi * 3], posRaw[vi * 3 + 1], posRaw[vi * 3 + 2]);
          positions[i * 3] = p[0];
          positions[i * 3 + 1] = p[1];
          positions[i * 3 + 2] = p[2];
          if (normRaw) {
            const n = transformNormal(world, normRaw[vi * 3], normRaw[vi * 3 + 1], normRaw[vi * 3 + 2]);
            normals[i * 3] = n[0];
            normals[i * 3 + 1] = n[1];
            normals[i * 3 + 2] = n[2];
          }
          if (uvRaw) {
            uvs[i * 2] = uvRaw[vi * 2];
            uvs[i * 2 + 1] = uvRaw[vi * 2 + 1];
          }
          if (colRaw) {
            colors[i * 3] = colRaw[vi * colStride];
            colors[i * 3 + 1] = colRaw[vi * colStride + 1];
            colors[i * 3 + 2] = colRaw[vi * colStride + 2];
          } else {
            colors[i * 3] = 1;
            colors[i * 3 + 1] = 1;
            colors[i * 3 + 2] = 1;
          }
        }

        if (!normRaw) {
          computeFlatNormals(positions, normals);
        }

        const mat = prim.material !== undefined ? gltf.materials?.[prim.material] : null;
        const pbr = mat?.pbrMetallicRoughness || {};
        const baseColor = pbr.baseColorFactor ? [...pbr.baseColorFactor.slice(0, 3)] : [0.78, 0.80, 0.82];
        let image = null;
        const texIdx = pbr.baseColorTexture?.index;
        if (texIdx !== undefined && gltf.textures?.[texIdx]) {
          const srcIdx = gltf.textures[texIdx].source;
          if (srcIdx !== undefined) image = decodedImages[srcIdx] || null;
        }
        meshesOut.push({ positions, normals, uvs, colors, baseColor, image });
      }
    }

    for (const childIdx of node.children || []) {
      walkNode(childIdx, world);
    }
  }

  for (const r of rootNodes) walkNode(r, mat4Identity());
  return meshesOut;
}

// ---- OBJ Parser ----

function parseObj(text) {
  const verts = [];
  const vnorms = [];
  const vuvs = [];
  const posList = [];
  const normList = [];
  const uvList = [];

  for (const rawLine of text.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line || line.startsWith("#")) continue;
    const parts = line.split(/\s+/);
    const cmd = parts[0];
    if (cmd === "v" && parts.length >= 4) {
      verts.push([parseFloat(parts[1]), parseFloat(parts[2]), parseFloat(parts[3])]);
    } else if (cmd === "vn" && parts.length >= 4) {
      vnorms.push([parseFloat(parts[1]), parseFloat(parts[2]), parseFloat(parts[3])]);
    } else if (cmd === "vt" && parts.length >= 3) {
      vuvs.push([parseFloat(parts[1]), 1 - parseFloat(parts[2])]);
    } else if (cmd === "f" && parts.length >= 4) {
      const poly = parts.slice(1).map((tok) => {
        const segs = tok.split("/");
        const vi = parseInt(segs[0], 10);
        const ti = segs[1] ? parseInt(segs[1], 10) : 0;
        const ni = segs[2] ? parseInt(segs[2], 10) : 0;
        return {
          v: vi < 0 ? verts.length + vi : vi - 1,
          t: ti < 0 ? vuvs.length + ti : ti - 1,
          n: ni < 0 ? vnorms.length + ni : ni - 1,
        };
      });
      for (let i = 1; i + 1 < poly.length; i++) {
        for (const corner of [poly[0], poly[i], poly[i + 1]]) {
          const p = verts[corner.v] || [0, 0, 0];
          const n = vnorms[corner.n] || [0, 0, 0];
          const u = vuvs[corner.t] || [0, 0];
          posList.push(p[0], p[1], p[2]);
          normList.push(n[0], n[1], n[2]);
          uvList.push(u[0], u[1]);
        }
      }
    }
  }

  const positions = new Float32Array(posList);
  const normals = new Float32Array(normList);
  const uvs = new Float32Array(uvList);
  if (vnorms.length === 0) computeFlatNormals(positions, normals);
  return [{ positions, normals, uvs, baseColor: [0.76, 0.79, 0.84], image: null }];
}

function computeFlatNormals(positions, normals) {
  for (let i = 0; i + 8 < positions.length; i += 9) {
    const ax = positions[i], ay = positions[i + 1], az = positions[i + 2];
    const bx = positions[i + 3], by = positions[i + 4], bz = positions[i + 5];
    const cx = positions[i + 6], cy = positions[i + 7], cz = positions[i + 8];
    const ux = bx - ax, uy = by - ay, uz = bz - az;
    const vx = cx - ax, vy = cy - ay, vz = cz - az;
    let nx = uy * vz - uz * vy;
    let ny = uz * vx - ux * vz;
    let nz = ux * vy - uy * vx;
    const len = Math.hypot(nx, ny, nz) || 1;
    nx /= len; ny /= len; nz /= len;
    for (let k = 0; k < 3; k++) {
      normals[i + k * 3] = nx;
      normals[i + k * 3 + 1] = ny;
      normals[i + k * 3 + 2] = nz;
    }
  }
}

// ---- Procedural 1.70m Human Reference Silhouette (boxes) ----

function buildBoxGeometry(cx, cy, cz, sx, sy, sz, outPos, outNorm) {
  const hx = sx / 2, hy = sy / 2, hz = sz / 2;
  const faces = [
    { n: [0, 0, 1], c: [[-hx, -hy, hz], [hx, -hy, hz], [hx, hy, hz], [-hx, hy, hz]] },
    { n: [0, 0, -1], c: [[hx, -hy, -hz], [-hx, -hy, -hz], [-hx, hy, -hz], [hx, hy, -hz]] },
    { n: [1, 0, 0], c: [[hx, -hy, hz], [hx, -hy, -hz], [hx, hy, -hz], [hx, hy, hz]] },
    { n: [-1, 0, 0], c: [[-hx, -hy, -hz], [-hx, -hy, hz], [-hx, hy, hz], [-hx, hy, -hz]] },
    { n: [0, 1, 0], c: [[-hx, hy, hz], [hx, hy, hz], [hx, hy, -hz], [-hx, hy, -hz]] },
    { n: [0, -1, 0], c: [[-hx, -hy, -hz], [hx, -hy, -hz], [hx, -hy, hz], [-hx, -hy, hz]] },
  ];
  for (const f of faces) {
    for (const idx of [0, 1, 2, 0, 2, 3]) {
      const p = f.c[idx];
      outPos.push(cx + p[0], cy + p[1], cz + p[2]);
      outNorm.push(f.n[0], f.n[1], f.n[2]);
    }
  }
}

function buildHumanReference(offsetX) {
  const pos = [];
  const norm = [];
  // Total height = 1.70m standing cleanly on Y = 0
  buildBoxGeometry(offsetX - 0.11, 0.41, 0, 0.14, 0.82, 0.16, pos, norm); // Left leg
  buildBoxGeometry(offsetX + 0.11, 0.41, 0, 0.14, 0.82, 0.16, pos, norm); // Right leg
  buildBoxGeometry(offsetX, 1.12, 0, 0.40, 0.60, 0.22, pos, norm);        // Torso
  buildBoxGeometry(offsetX - 0.27, 1.10, 0, 0.11, 0.56, 0.12, pos, norm); // Left arm
  buildBoxGeometry(offsetX + 0.27, 1.10, 0, 0.11, 0.56, 0.12, pos, norm); // Right arm
  buildBoxGeometry(offsetX, 1.57, 0, 0.20, 0.26, 0.21, pos, norm);        // Head (top = 1.70m)
  return {
    positions: new Float32Array(pos),
    normals: new Float32Array(norm),
    uvs: new Float32Array((pos.length / 3) * 2),
  };
}

function buildGridLines(halfExtent = 5, step = 0.5) {
  const verts = [];
  const colors = [];
  const steps = Math.round(halfExtent / step);
  for (let i = -steps; i <= steps; i++) {
    const v = i * step;
    const isAxis = i === 0;
    const isMajor = i % 2 === 0;
    const cZ = isAxis ? [0.22, 0.55, 0.85] : isMajor ? [0.35, 0.42, 0.50] : [0.23, 0.28, 0.34];
    const cX = isAxis ? [0.85, 0.32, 0.32] : isMajor ? [0.35, 0.42, 0.50] : [0.23, 0.28, 0.34];
    verts.push(v, 0, -halfExtent, v, 0, halfExtent);
    colors.push(...cZ, ...cZ);
    verts.push(-halfExtent, 0, v, halfExtent, 0, v);
    colors.push(...cX, ...cX);
  }
  return { positions: new Float32Array(verts), colors: new Float32Array(colors) };
}

function compileProgram(gl, vsSrc, fsSrc) {
  const vs = gl.createShader(gl.VERTEX_SHADER);
  gl.shaderSource(vs, vsSrc);
  gl.compileShader(vs);
  const fs = gl.createShader(gl.FRAGMENT_SHADER);
  gl.shaderSource(fs, fsSrc);
  gl.compileShader(fs);
  const prog = gl.createProgram();
  gl.attachShader(prog, vs);
  gl.attachShader(prog, fs);
  gl.linkProgram(prog);
  return prog;
}

const MESH_VS = `
attribute vec3 aPos;
attribute vec3 aNorm;
attribute vec2 aUv;
attribute vec3 aCol;
uniform mat4 uMvp;
uniform mat4 uModel;
varying vec3 vNorm;
varying vec2 vUv;
varying vec3 vCol;
void main() {
  vNorm = normalize((uModel * vec4(aNorm, 0.0)).xyz);
  vUv = aUv;
  vCol = aCol;
  gl_Position = uMvp * vec4(aPos, 1.0);
}
`;

const MESH_FS = `
precision mediump float;
varying vec3 vNorm;
varying vec2 vUv;
varying vec3 vCol;
uniform vec3 uColor;
uniform float uAlpha;
uniform int uUseTex;
uniform sampler2D uTex;
void main() {
  vec3 n = normalize(vNorm);
  vec3 keyDir = normalize(vec3(0.6, 0.9, 0.5));
  vec3 fillDir = normalize(vec3(-0.7, 0.3, -0.4));
  float key = max(dot(n, keyDir), 0.0);
  float fill = max(dot(n, fillDir), 0.0) * 0.35;
  float hemi = 0.28 + 0.16 * (n.y * 0.5 + 0.5);
  vec3 base = (uUseTex == 1 ? texture2D(uTex, vUv).rgb * uColor : uColor) * vCol;
  vec3 col = base * (hemi + key * 0.68 + fill);
  gl_FragColor = vec4(col, uAlpha);
}
`;

const LINE_VS = `
attribute vec3 aPos;
attribute vec3 aCol;
uniform mat4 uVp;
varying vec3 vCol;
void main() {
  vCol = aCol;
  gl_Position = uVp * vec4(aPos, 1.0);
}
`;

const LINE_FS = `
precision mediump float;
varying vec3 vCol;
void main() {
  gl_FragColor = vec4(vCol, 1.0);
}
`;

export function mountModelViewer(canvas, url, options = {}) {
  const gl = canvas.getContext("webgl", { antialias: true, alpha: false });
  if (!gl) {
    return {
      updateTransform() {},
      setShowHuman() {},
      setWireframe() {},
      resetCamera() {},
      destroy() {},
    };
  }

  let disposed = false;
  let rafId = 0;
  let yaw = 0.65;
  let pitch = 0.32;
  let distance = 3.6;
  let targetY = 0.85;
  let showHuman = options.showHuman !== false;
  let wireframe = Boolean(options.wireframe);
  let transform = {
    scale: Number(options.scale ?? 1.0),
    rotationY: Number(options.rotationY ?? 0),
    groundAlign: options.groundAlign !== false,
    offsetY: Number(options.offsetY ?? 0),
  };

  const meshProg = compileProgram(gl, MESH_VS, MESH_FS);
  const lineProg = compileProgram(gl, LINE_VS, LINE_FS);

  const gpuMeshes = [];
  let humanGpu = null;
  let bounds = { min: [0, 0, 0], max: [1, 1, 1], size: [1, 1, 1], center: [0, 0.5, 0], triangles: 0 };

  const grid = buildGridLines(6, 0.5);
  const gridPosBuf = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, gridPosBuf);
  gl.bufferData(gl.ARRAY_BUFFER, grid.positions, gl.STATIC_DRAW);
  const gridColBuf = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, gridColBuf);
  gl.bufferData(gl.ARRAY_BUFFER, grid.colors, gl.STATIC_DRAW);
  const gridCount = grid.positions.length / 3;

  function uploadMesh(m) {
    const posBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, posBuf);
    gl.bufferData(gl.ARRAY_BUFFER, m.positions, gl.STATIC_DRAW);

    const normBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, normBuf);
    gl.bufferData(gl.ARRAY_BUFFER, m.normals, gl.STATIC_DRAW);

    const uvBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, uvBuf);
    gl.bufferData(gl.ARRAY_BUFFER, m.uvs, gl.STATIC_DRAW);

    const colArr = m.colors || new Float32Array(m.positions.length).fill(1);
    const colBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, colBuf);
    gl.bufferData(gl.ARRAY_BUFFER, colArr, gl.STATIC_DRAW);

    let tex = null;
    if (m.image) {
      tex = gl.createTexture();
      gl.bindTexture(gl.TEXTURE_2D, tex);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, m.image);
    }
    return { posBuf, normBuf, uvBuf, colBuf, tex, count: m.positions.length / 3, baseColor: m.baseColor || [0.8, 0.8, 0.8] };
  }

  function rebuildHuman() {
    if (humanGpu) {
      gl.deleteBuffer(humanGpu.posBuf);
      gl.deleteBuffer(humanGpu.normBuf);
      gl.deleteBuffer(humanGpu.uvBuf);
      gl.deleteBuffer(humanGpu.colBuf);
    }
    const halfW = Math.max(0.4, (bounds.size[0] * transform.scale) / 2);
    const humanOffset = halfW + 0.65;
    humanGpu = uploadMesh({ ...buildHumanReference(humanOffset), baseColor: [0.22, 0.72, 0.68] });
  }

  function fitCamera() {
    const sx = bounds.size[0] * transform.scale;
    const sy = bounds.size[1] * transform.scale;
    const sz = bounds.size[2] * transform.scale;
    const maxDim = Math.max(sx, sy, sz, showHuman ? 1.7 : 0.6);
    distance = Math.max(1.2, maxDim * 2.15);
    targetY = Math.max(0.25, Math.min(sy * 0.5, showHuman ? Math.max(sy * 0.5, 0.85) : sy * 0.5));
  }

  function render() {
    if (disposed) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const w = Math.max(1, Math.floor(canvas.clientWidth * dpr));
    const h = Math.max(1, Math.floor(canvas.clientHeight * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }

    gl.viewport(0, 0, w, h);
    gl.clearColor(0.11, 0.14, 0.18, 1);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.enable(gl.DEPTH_TEST);
    gl.enable(gl.BLEND);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);

    const eye = [
      Math.cos(pitch) * Math.sin(yaw) * distance,
      targetY + Math.sin(pitch) * distance,
      Math.cos(pitch) * Math.cos(yaw) * distance,
    ];
    const proj = mat4Perspective((42 * Math.PI) / 180, w / h, 0.05, Math.max(200, distance * 20));
    const view = mat4LookAt(eye, [0, targetY, 0], [0, 1, 0]);
    const vp = mat4Multiply(proj, view);

    // Draw metric ground grid
    gl.useProgram(lineProg);
    gl.uniformMatrix4fv(gl.getUniformLocation(lineProg, "uVp"), false, vp);
    const lp = gl.getAttribLocation(lineProg, "aPos");
    const lc = gl.getAttribLocation(lineProg, "aCol");
    gl.bindBuffer(gl.ARRAY_BUFFER, gridPosBuf);
    gl.enableVertexAttribArray(lp);
    gl.vertexAttribPointer(lp, 3, gl.FLOAT, false, 0, 0);
    gl.bindBuffer(gl.ARRAY_BUFFER, gridColBuf);
    gl.enableVertexAttribArray(lc);
    gl.vertexAttribPointer(lc, 3, gl.FLOAT, false, 0, 0);
    gl.drawArrays(gl.LINES, 0, gridCount);

    // Build live model transform
    const rad = (transform.rotationY * Math.PI) / 180;
    const s = Math.max(0.001, transform.scale);
    const cx = bounds.center[0];
    const cz = bounds.center[2];
    const ty = (transform.groundAlign ? -bounds.min[1] * s : 0) + transform.offsetY;
    const recenter = mat4FromTRS([-cx, 0, -cz], [0, 0, 0, 1], [1, 1, 1]);
    const rotScale = mat4FromTRS([0, ty, 0], [0, Math.sin(rad / 2), 0, Math.cos(rad / 2)], [s, s, s]);
    const modelMat = mat4Multiply(rotScale, recenter);

    gl.useProgram(meshProg);
    const aPos = gl.getAttribLocation(meshProg, "aPos");
    const aNorm = gl.getAttribLocation(meshProg, "aNorm");
    const aUv = gl.getAttribLocation(meshProg, "aUv");
    const aCol = gl.getAttribLocation(meshProg, "aCol");
    const uMvp = gl.getUniformLocation(meshProg, "uMvp");
    const uModel = gl.getUniformLocation(meshProg, "uModel");
    const uColor = gl.getUniformLocation(meshProg, "uColor");
    const uAlpha = gl.getUniformLocation(meshProg, "uAlpha");
    const uUseTex = gl.getUniformLocation(meshProg, "uUseTex");

    const drawGpu = (m, mat, alpha, isWire) => {
      const mvp = mat4Multiply(vp, mat);
      gl.uniformMatrix4fv(uMvp, false, mvp);
      gl.uniformMatrix4fv(uModel, false, mat);
      gl.uniform3fv(uColor, m.baseColor);
      gl.uniform1f(uAlpha, alpha);
      if (m.tex && !isWire) {
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, m.tex);
        gl.uniform1i(uUseTex, 1);
      } else {
        gl.uniform1i(uUseTex, 0);
      }
      gl.bindBuffer(gl.ARRAY_BUFFER, m.posBuf);
      gl.enableVertexAttribArray(aPos);
      gl.vertexAttribPointer(aPos, 3, gl.FLOAT, false, 0, 0);
      gl.bindBuffer(gl.ARRAY_BUFFER, m.normBuf);
      gl.enableVertexAttribArray(aNorm);
      gl.vertexAttribPointer(aNorm, 3, gl.FLOAT, false, 0, 0);
      gl.bindBuffer(gl.ARRAY_BUFFER, m.uvBuf);
      gl.enableVertexAttribArray(aUv);
      gl.vertexAttribPointer(aUv, 2, gl.FLOAT, false, 0, 0);
      gl.bindBuffer(gl.ARRAY_BUFFER, m.colBuf);
      gl.enableVertexAttribArray(aCol);
      gl.vertexAttribPointer(aCol, 3, gl.FLOAT, false, 0, 0);
      gl.drawArrays(isWire ? gl.LINES : gl.TRIANGLES, 0, m.count);
    };

    for (const gm of gpuMeshes) {
      drawGpu(gm, modelMat, 1.0, wireframe);
    }

    if (showHuman && humanGpu) {
      drawGpu(humanGpu, mat4Identity(), 0.42, false);
    }
  }

  function scheduleRender() {
    if (disposed || rafId) return;
    rafId = requestAnimationFrame(() => {
      rafId = 0;
      render();
    });
  }

  // Orbit & zoom controls
  let dragging = false;
  let lastX = 0, lastY = 0;
  const onDown = (e) => { dragging = true; lastX = e.clientX; lastY = e.clientY; };
  const onMove = (e) => {
    if (!dragging) return;
    yaw -= (e.clientX - lastX) * 0.01;
    pitch = Math.max(-1.2, Math.min(1.45, pitch + (e.clientY - lastY) * 0.01));
    lastX = e.clientX; lastY = e.clientY;
    scheduleRender();
  };
  const onUp = () => { dragging = false; };
  const onWheel = (e) => {
    e.preventDefault();
    distance = Math.max(0.4, Math.min(120, distance * (e.deltaY > 0 ? 1.12 : 0.89)));
    scheduleRender();
  };
  canvas.addEventListener("pointerdown", onDown);
  window.addEventListener("pointermove", onMove);
  window.addEventListener("pointerup", onUp);
  canvas.addEventListener("wheel", onWheel, { passive: false });

  // Load model file
  (async () => {
    try {
      const res = await fetch(url);
      if (!res.ok) throw new Error(`加载失败 (${res.status})`);
      let parsed = [];
      if (url.toLowerCase().endsWith(".obj")) {
        parsed = parseObj(await res.text());
      } else {
        parsed = await parseGlb(await res.arrayBuffer());
      }
      if (disposed) return;

      let minX = Infinity, minY = Infinity, minZ = Infinity;
      let maxX = -Infinity, maxY = -Infinity, maxZ = -Infinity;
      let tris = 0;
      for (const m of parsed) {
        tris += Math.floor(m.positions.length / 9);
        for (let i = 0; i < m.positions.length; i += 3) {
          const x = m.positions[i], y = m.positions[i + 1], z = m.positions[i + 2];
          if (x < minX) minX = x; if (x > maxX) maxX = x;
          if (y < minY) minY = y; if (y > maxY) maxY = y;
          if (z < minZ) minZ = z; if (z > maxZ) maxZ = z;
        }
        gpuMeshes.push(uploadMesh(m));
      }
      if (Number.isFinite(minX)) {
        bounds = {
          min: [minX, minY, minZ],
          max: [maxX, maxY, maxZ],
          size: [maxX - minX, maxY - minY, maxZ - minZ],
          center: [(minX + maxX) / 2, (minY + maxY) / 2, (minZ + maxZ) / 2],
          triangles: tris,
        };
      }
      rebuildHuman();
      fitCamera();
      scheduleRender();
      if (options.onStats) {
        options.onStats({
          width: bounds.size[0] * transform.scale,
          height: bounds.size[1] * transform.scale,
          depth: bounds.size[2] * transform.scale,
          rawSize: bounds.size,
          triangles: bounds.triangles,
        });
      }
    } catch (err) {
      if (options.onError) options.onError(err.message || "模型预览解析失败");
    }
  })();

  scheduleRender();

  return {
    updateTransform(next) {
      transform = { ...transform, ...next };
      rebuildHuman();
      if (options.onStats) {
        options.onStats({
          width: bounds.size[0] * transform.scale,
          height: bounds.size[1] * transform.scale,
          depth: bounds.size[2] * transform.scale,
          rawSize: bounds.size,
          triangles: bounds.triangles,
        });
      }
      scheduleRender();
    },
    setShowHuman(val) { showHuman = Boolean(val); scheduleRender(); },
    setWireframe(val) { wireframe = Boolean(val); scheduleRender(); },
    resetCamera() { yaw = 0.65; pitch = 0.32; fitCamera(); scheduleRender(); },
    destroy() {
      disposed = true;
      if (rafId) cancelAnimationFrame(rafId);
      canvas.removeEventListener("pointerdown", onDown);
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      canvas.removeEventListener("wheel", onWheel);
      for (const gm of gpuMeshes) {
        gl.deleteBuffer(gm.posBuf);
        gl.deleteBuffer(gm.normBuf);
        gl.deleteBuffer(gm.uvBuf);
        gl.deleteBuffer(gm.colBuf);
        if (gm.tex) gl.deleteTexture(gm.tex);
      }
      if (humanGpu) {
        gl.deleteBuffer(humanGpu.posBuf);
        gl.deleteBuffer(humanGpu.normBuf);
        gl.deleteBuffer(humanGpu.uvBuf);
        gl.deleteBuffer(humanGpu.colBuf);
      }
      gl.deleteBuffer(gridPosBuf);
      gl.deleteBuffer(gridColBuf);
    },
  };
}
