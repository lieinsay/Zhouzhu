// Zero-dependency WebGL PBR Material Previewer (Sphere / Cube / Plane with Normal + Roughness + AO)

function buildSphere(latBands = 40, lonBands = 48) {
  const pos = [], norm = [], tan = [], uv = [], idx = [];
  for (let lat = 0; lat <= latBands; lat++) {
    const theta = (lat * Math.PI) / latBands;
    const sinT = Math.sin(theta), cosT = Math.cos(theta);
    for (let lon = 0; lon <= lonBands; lon++) {
      const phi = (lon * 2 * Math.PI) / lonBands;
      const sinP = Math.sin(phi), cosP = Math.cos(phi);
      const nx = cosP * sinT, ny = cosT, nz = sinP * sinT;
      pos.push(nx, ny, nz);
      norm.push(nx, ny, nz);
      tan.push(-sinP, 0, cosP);
      uv.push(lon / lonBands * 2.0, lat / latBands * 1.0);
    }
  }
  for (let lat = 0; lat < latBands; lat++) {
    for (let lon = 0; lon < lonBands; lon++) {
      const a = lat * (lonBands + 1) + lon;
      const b = a + lonBands + 1;
      idx.push(a, b, a + 1, b, b + 1, a + 1);
    }
  }
  return {
    pos: new Float32Array(pos),
    norm: new Float32Array(norm),
    tan: new Float32Array(tan),
    uv: new Float32Array(uv),
    idx: new Uint16Array(idx),
  };
}

function buildCube() {
  const faces = [
    { n: [0, 0, 1], t: [1, 0, 0], c: [[-1, -1, 1], [1, -1, 1], [1, 1, 1], [-1, 1, 1]] },
    { n: [0, 0, -1], t: [-1, 0, 0], c: [[1, -1, -1], [-1, -1, -1], [-1, 1, -1], [1, 1, -1]] },
    { n: [1, 0, 0], t: [0, 0, -1], c: [[1, -1, 1], [1, -1, -1], [1, 1, -1], [1, 1, 1]] },
    { n: [-1, 0, 0], t: [0, 0, 1], c: [[-1, -1, -1], [-1, -1, 1], [-1, 1, 1], [-1, 1, -1]] },
    { n: [0, 1, 0], t: [1, 0, 0], c: [[-1, 1, 1], [1, 1, 1], [1, 1, -1], [-1, 1, -1]] },
    { n: [0, -1, 0], t: [1, 0, 0], c: [[-1, -1, -1], [1, -1, -1], [1, -1, 1], [-1, -1, 1]] },
  ];
  const pos = [], norm = [], tan = [], uv = [], idx = [];
  const uvs = [[0, 1], [1, 1], [1, 0], [0, 0]];
  let base = 0;
  for (const f of faces) {
    for (let i = 0; i < 4; i++) {
      pos.push(f.c[i][0] * 0.78, f.c[i][1] * 0.78, f.c[i][2] * 0.78);
      norm.push(...f.n);
      tan.push(...f.t);
      uv.push(uvs[i][0], uvs[i][1]);
    }
    idx.push(base, base + 1, base + 2, base, base + 2, base + 3);
    base += 4;
  }
  return {
    pos: new Float32Array(pos),
    norm: new Float32Array(norm),
    tan: new Float32Array(tan),
    uv: new Float32Array(uv),
    idx: new Uint16Array(idx),
  };
}

function buildPlane() {
  return {
    pos: new Float32Array([-1.35, -1.35, 0, 1.35, -1.35, 0, 1.35, 1.35, 0, -1.35, 1.35, 0]),
    norm: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
    tan: new Float32Array([1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0]),
    uv: new Float32Array([0, 2, 2, 2, 2, 0, 0, 0]),
    idx: new Uint16Array([0, 1, 2, 0, 2, 3]),
  };
}

function hexToRgb(hex) {
  const clean = (hex || "#ffffff").replace("#", "");
  if (clean.length !== 6) return [1, 1, 1];
  return [
    parseInt(clean.slice(0, 2), 16) / 255,
    parseInt(clean.slice(2, 4), 16) / 255,
    parseInt(clean.slice(4, 6), 16) / 255,
  ];
}

const PBR_VS = `
attribute vec3 aPos;
attribute vec3 aNorm;
attribute vec3 aTan;
attribute vec2 aUv;
uniform mat4 uMvp;
uniform mat4 uModel;
uniform float uTile;
varying vec3 vWorldPos;
varying vec3 vNorm;
varying vec3 vTan;
varying vec2 vUv;
void main() {
  vec4 wp = uModel * vec4(aPos, 1.0);
  vWorldPos = wp.xyz;
  vNorm = normalize((uModel * vec4(aNorm, 0.0)).xyz);
  vTan = normalize((uModel * vec4(aTan, 0.0)).xyz);
  vUv = aUv * uTile;
  gl_Position = uMvp * vec4(aPos, 1.0);
}
`;

const PBR_FS = `
precision mediump float;
varying vec3 vWorldPos;
varying vec3 vNorm;
varying vec3 vTan;
varying vec2 vUv;

uniform vec3 uEye;
uniform vec3 uTint;
uniform float uRoughAdj;
uniform int uHasAlbedo;
uniform int uHasNormal;
uniform int uHasRough;
uniform int uHasMetal;
uniform int uHasAo;

uniform sampler2D uAlbedo;
uniform sampler2D uNormal;
uniform sampler2D uRough;
uniform sampler2D uMetal;
uniform sampler2D uAo;

void main() {
  vec3 albedo = uHasAlbedo == 1 ? texture2D(uAlbedo, vUv).rgb : vec3(0.75);
  albedo *= uTint;

  vec3 N = normalize(vNorm);
  if (uHasNormal == 1) {
    vec3 T = normalize(vTan - dot(vTan, N) * N);
    vec3 B = cross(N, T);
    vec3 mapN = texture2D(uNormal, vUv).rgb * 2.0 - 1.0;
    N = normalize(T * mapN.x + B * mapN.y + N * mapN.z);
  }

  float rough = uHasRough == 1 ? texture2D(uRough, vUv).r : 0.65;
  rough = clamp(rough + uRoughAdj, 0.06, 0.98);
  float metal = uHasMetal == 1 ? texture2D(uMetal, vUv).r : 0.0;
  float ao = uHasAo == 1 ? texture2D(uAo, vUv).r : 1.0;

  vec3 V = normalize(uEye - vWorldPos);
  vec3 L1 = normalize(vec3(2.2, 2.8, 2.5));
  vec3 L2 = normalize(vec3(-2.0, -0.6, 1.5));

  vec3 H1 = normalize(L1 + V);
  float ndl1 = max(dot(N, L1), 0.0);
  float ndl2 = max(dot(N, L2), 0.0);
  float specExp = mix(128.0, 6.0, rough * rough);
  float specStr = mix(0.65, 0.05, rough);
  float spec1 = pow(max(dot(N, H1), 0.0), specExp) * specStr * (ndl1 > 0.0 ? 1.0 : 0.0);

  vec3 F0 = mix(vec3(0.04), albedo, metal);
  vec3 diffCol = albedo * (1.0 - metal);
  vec3 skyCol = mix(vec3(0.22, 0.25, 0.30), vec3(0.55, 0.63, 0.72), N.y * 0.5 + 0.5);

  vec3 color = diffCol * (skyCol * 0.62 * ao + vec3(1.0, 0.97, 0.92) * ndl1 * 0.85 + vec3(0.65, 0.78, 0.95) * ndl2 * 0.25);
  color += mix(vec3(1.0), F0, metal) * spec1 * 1.15;
  gl_FragColor = vec4(color, 1.0);
}
`;

function createPotTexture(gl, img) {
  // Draw onto 512x512 POT canvas so WebGL1 REPEAT + mipmaps work on any image dimension
  const size = 512;
  const off = document.createElement("canvas");
  off.width = size;
  off.height = size;
  const ctx = off.getContext("2d");
  ctx.drawImage(img, 0, 0, size, size);

  const tex = gl.createTexture();
  gl.bindTexture(gl.TEXTURE_2D, tex);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, off);
  gl.generateMipmap(gl.TEXTURE_2D);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.REPEAT);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.REPEAT);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
  return tex;
}

function loadImg(url) {
  return new Promise((resolve, reject) => {
    const img = new Image();
    img.crossOrigin = "anonymous";
    img.onload = () => resolve(img);
    img.onerror = reject;
    img.src = url;
  });
}

function makePersp(fovy, aspect, near, far) {
  const f = 1 / Math.tan(fovy / 2);
  const nf = 1 / (near - far);
  return new Float32Array([f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, (far + near) * nf, -1, 0, 0, 2 * far * near * nf, 0]);
}

function makeRotXY(rx, ry) {
  const cx = Math.cos(rx), sx = Math.sin(rx);
  const cy = Math.cos(ry), sy = Math.sin(ry);
  return new Float32Array([
    cy, sx * sy, -cx * sy, 0,
    0, cx, sx, 0,
    sy, -sx * cy, cx * cy, 0,
    0, 0, 0, 1,
  ]);
}

function mul4(a, b) {
  const out = new Float32Array(16);
  for (let c = 0; c < 4; c++) {
    for (let r = 0; r < 4; r++) {
      out[c * 4 + r] =
        a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
    }
  }
  return out;
}

export function mountPbrViewer(canvas, channelUrls, options = {}) {
  const gl = canvas.getContext("webgl", { antialias: true });
  if (!gl) return { setShape() {}, updateParams() {}, destroy() {} };

  let disposed = false;
  let shape = options.shape || "sphere";
  let yaw = 0.4;
  let pitch = 0.22;
  let params = {
    tileMetres: Number(options.tileMetres ?? 1.0),
    roughnessAdjust: Number(options.roughnessAdjust ?? 0.0),
    tint: options.tint || "#ffffff",
  };

  const vs = gl.createShader(gl.VERTEX_SHADER);
  gl.shaderSource(vs, PBR_VS);
  gl.compileShader(vs);
  const fs = gl.createShader(gl.FRAGMENT_SHADER);
  gl.shaderSource(fs, PBR_FS);
  gl.compileShader(fs);
  const prog = gl.createProgram();
  gl.attachShader(prog, vs);
  gl.attachShader(prog, fs);
  gl.linkProgram(prog);

  const geos = {};
  for (const [k, g] of [["sphere", buildSphere()], ["cube", buildCube()], ["plane", buildPlane()]]) {
    const posBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, posBuf);
    gl.bufferData(gl.ARRAY_BUFFER, g.pos, gl.STATIC_DRAW);
    const normBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, normBuf);
    gl.bufferData(gl.ARRAY_BUFFER, g.norm, gl.STATIC_DRAW);
    const tanBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, tanBuf);
    gl.bufferData(gl.ARRAY_BUFFER, g.tan, gl.STATIC_DRAW);
    const uvBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, uvBuf);
    gl.bufferData(gl.ARRAY_BUFFER, g.uv, gl.STATIC_DRAW);
    const idxBuf = gl.createBuffer();
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, idxBuf);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, g.idx, gl.STATIC_DRAW);
    geos[k] = { posBuf, normBuf, tanBuf, uvBuf, idxBuf, count: g.idx.length };
  }

  const textures = {};
  const channels = ["albedo", "normal", "roughness", "metallic", "ao"];
  for (const ch of channels) {
    if (!channelUrls[ch]) continue;
    loadImg(channelUrls[ch])
      .then((img) => {
        if (disposed) return;
        textures[ch] = createPotTexture(gl, img);
        render();
      })
      .catch(() => {});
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
    gl.clearColor(0.12, 0.15, 0.19, 1);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.enable(gl.DEPTH_TEST);

    gl.useProgram(prog);
    const g = geos[shape] || geos.sphere;
    const proj = makePersp((40 * Math.PI) / 180, w / h, 0.1, 20);
    const view = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, -3.1, 1]);
    const model = shape === "plane" ? makeRotXY(pitch * 0.4, yaw * 0.4) : makeRotXY(pitch, yaw);
    const mvp = mul4(mul4(proj, view), model);

    gl.uniformMatrix4fv(gl.getUniformLocation(prog, "uMvp"), false, mvp);
    gl.uniformMatrix4fv(gl.getUniformLocation(prog, "uModel"), false, model);
    gl.uniform3f(gl.getUniformLocation(prog, "uEye"), 0, 0, 3.1);
    gl.uniform3fv(gl.getUniformLocation(prog, "uTint"), hexToRgb(params.tint));
    gl.uniform1f(gl.getUniformLocation(prog, "uRoughAdj"), params.roughnessAdjust);
    gl.uniform1f(gl.getUniformLocation(prog, "uTile"), 1.0 / Math.max(0.1, params.tileMetres));

    const bindTex = (unit, key, hasUni, sampUni) => {
      if (textures[key]) {
        gl.activeTexture(gl.TEXTURE0 + unit);
        gl.bindTexture(gl.TEXTURE_2D, textures[key]);
        gl.uniform1i(gl.getUniformLocation(prog, sampUni), unit);
        gl.uniform1i(gl.getUniformLocation(prog, hasUni), 1);
      } else {
        gl.uniform1i(gl.getUniformLocation(prog, hasUni), 0);
      }
    };
    bindTex(0, "albedo", "uHasAlbedo", "uAlbedo");
    bindTex(1, "normal", "uHasNormal", "uNormal");
    bindTex(2, "roughness", "uHasRough", "uRough");
    bindTex(3, "metallic", "uHasMetal", "uMetal");
    bindTex(4, "ao", "uHasAo", "uAo");

    const bindAttr = (name, buf, size) => {
      const loc = gl.getAttribLocation(prog, name);
      if (loc < 0) return;
      gl.bindBuffer(gl.ARRAY_BUFFER, buf);
      gl.enableVertexAttribArray(loc);
      gl.vertexAttribPointer(loc, size, gl.FLOAT, false, 0, 0);
    };
    bindAttr("aPos", g.posBuf, 3);
    bindAttr("aNorm", g.normBuf, 3);
    bindAttr("aTan", g.tanBuf, 3);
    bindAttr("aUv", g.uvBuf, 2);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, g.idxBuf);
    gl.drawElements(gl.TRIANGLES, g.count, gl.UNSIGNED_SHORT, 0);
  }

  let dragging = false;
  let lastX = 0, lastY = 0;
  const onDown = (e) => { dragging = true; lastX = e.clientX; lastY = e.clientY; };
  const onMove = (e) => {
    if (!dragging) return;
    yaw += (e.clientX - lastX) * 0.012;
    pitch = Math.max(-1.3, Math.min(1.3, pitch + (e.clientY - lastY) * 0.012));
    lastX = e.clientX; lastY = e.clientY;
    render();
  };
  const onUp = () => { dragging = false; };
  canvas.addEventListener("pointerdown", onDown);
  window.addEventListener("pointermove", onMove);
  window.addEventListener("pointerup", onUp);

  render();

  return {
    setShape(next) { shape = next; render(); },
    updateParams(next) { params = { ...params, ...next }; render(); },
    destroy() {
      disposed = true;
      canvas.removeEventListener("pointerdown", onDown);
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      for (const tex of Object.values(textures)) gl.deleteTexture(tex);
      for (const g of Object.values(geos)) {
        gl.deleteBuffer(g.posBuf);
        gl.deleteBuffer(g.normBuf);
        gl.deleteBuffer(g.tanBuf);
        gl.deleteBuffer(g.uvBuf);
        gl.deleteBuffer(g.idxBuf);
      }
    },
  };
}
