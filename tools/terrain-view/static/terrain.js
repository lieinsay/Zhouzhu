'use strict';
const $ = id => document.getElementById(id);
const fmt = (v, d = 2) => Number.isFinite(v) ? v.toLocaleString('zh-CN', {maximumFractionDigits: d}) : '—';
const signed = (v, d = 3) => (v > 0 ? '+' : '') + fmt(v, d);
const clamp = (n, a, b) => Math.max(a, Math.min(n, b));
const add = (a, b) => a.map((v, i) => v + b[i]), sub = (a, b) => a.map((v, i) => v - b[i]),
      mul = (a, k) => a.map(v => v * k);
const dot = (a, b) => a.reduce((s, v, i) => s + v * b[i], 0);
const initial = new URLSearchParams(location.search), stage = $('stage'), canvas = $('terrain'), ink = $('ink'),
      overlay = ink.getContext('2d');
const chart = $('chart'), pen = chart.getContext('2d'), tan = Math.tan(19 * Math.PI / 180);
let datasets = [], scene = null, selection = {}, mode = 'base', station = null, probe = null, section = null,
    profileDraft = null;
let overview = null, detail = null, sceneEpoch = 0, meshEpoch = 0, profileEpoch = 0, probeEpoch = 0,
    meshController = null;
let profileDiff = false, hoverIndex = -1, rendering = false, loadTimer = 0, gl = null, program = null,
    uniform = {}, attrib = {};
let exactLink = initial.has('camera');
let camera = {target: [0, 0, 0], yaw: .6, pitch: .62, distance: 100, view: '全岛'};
let basis = null, cw = 1, ch = 1, displayRange = [0, 1], contourStep = 10;
const why = ['裸岩控制点', '岛缘', '地形临界点', '等高通路'];
function status(text) {
  $('busy').textContent = text;
  $('busy').hidden = !text;
}
function errorMessage(e) {
  if (e.name !== 'AbortError') status(e.message || String(e));
}
function args(extra = {}) {
  return new URLSearchParams({...selection, ...extra});
}
async function json(path, extra) {
  const res = await fetch(path + '?' + args(extra));
  const obj = await res.json();
  if (!res.ok) throw Error(obj.error || res.statusText);
  return obj;
}
function option(text, value) {
  return new Option(text, String(value));
}
function viewURL(withCamera = false) {
  if (!scene) return;
  const q = args({station: station?.id || 'custom', mode});
  if (station?.id === 'custom') {
    q.set('x', String(station.x));
    q.set('z', String(station.z));
    q.set('span', String(2 * tan * camera.distance));
  }
  if ($('cut').checked) q.set('level', $('level').value);
  if (section && section.custom) q.set('line', section.line.map(p => p.join(',')).join(';'));
  if (withCamera) {
    q.set(
        'camera',
        [...camera.target, camera.yaw, camera.pitch, camera.distance].map(v => Number(v.toFixed(6))).join(','));
    q.set('color', $('color').value);
    q.set('contour', String(Number($('contour').checked)));
    q.set('step', $('interval').value);
    q.set('wire', String(Number($('wire').checked)));
    q.set('marked', String(Number($('marked').checked)));
    q.set('profile', profileDiff ? 'delta' : 'height');
  }
  return '/?' + q;
}
function syncURL() {
  if (scene) history.replaceState(null, '', viewURL(exactLink));
}
$('share').onclick = async () => {
  if (!scene) return;
  exactLink = true;
  syncURL();
  try {
    await navigator.clipboard.writeText(location.href);
    $('share').textContent = '链接已复制';
  } catch {
    $('share').textContent = '请复制地址栏';
  }
  setTimeout(() => $('share').textContent = '复制视图链接', 2000);
};
function setupGL() {
  gl = canvas.getContext('webgl2', {alpha: true, antialias: true, powerPreference: 'high-performance'});
  if (!gl) return false;
  const vs = `#version 300 es
  precision highp float; precision highp int;
  layout(location=0) in vec3 xzh;
  layout(location=1) in vec3 material;
  layout(location=2) in float clearance;
  uniform vec3 eye,rightAxis,upAxis,backAxis;
  uniform vec4 lens;
  uniform int version;
  out vec3 p; out vec3 mat; out float cutDistance;
  void main(){mat=material;float dz=version>0?material.x:0.;cutDistance=clearance+dz;p=vec3(xzh.x,xzh.z+dz,xzh.y);
    vec3 d=p-eye;float depth=-dot(d,backAxis);
    gl_Position=vec4(dot(d,rightAxis)*lens.x,dot(d,upAxis)*lens.y,depth*lens.z+lens.w,depth);}`;
  const fs = `#version 300 es
  precision highp float; precision highp int;
  in vec3 p; in vec3 mat; in float cutDistance;
  uniform int version,palette,wire,pass,showContour,cutEnabled,relativeCut;
  uniform vec4 windowBox;
  uniform vec3 light;
  uniform vec2 heights;
  uniform float originY,interval,deltaMax,level;
  out vec4 color;
  vec3 hyps(float t){
    vec3 low=vec3(.29,.46,.38),mid=vec3(.53,.60,.41),hill=vec3(.71,.65,.45),rock=vec3(.74,.70,.61),summit=vec3(.90,.88,.80);
    t=clamp(t,0.,1.)*4.;
    if(t<1.)return mix(low,mid,t);if(t<2.)return mix(mid,hill,t-1.);if(t<3.)return mix(hill,rock,t-2.);return mix(rock,summit,t-3.);
  }
  void main(){
    bool inside=p.x>=windowBox.x && p.z>=windowBox.y && p.x<=windowBox.z && p.z<=windowBox.w;
    if((pass==1 && inside)||(pass==2 && !inside))discard;
    if(wire==1){color=vec4(.83,.85,.70,.45);return;}
    vec3 n=normalize(cross(dFdx(p),dFdy(p)));if(n.y<0.)n=-n;
    float sun=dot(n,light);
    vec3 surface=hyps((p.y-heights.x)/max(.001,heights.y-heights.x));
    if(palette==1)surface=mix(vec3(.65,.67,.65),vec3(.70,.47,.26),clamp(log(1.+max(0.,p.y-mat.y))/log(6.),0.,1.));
    if(palette==2)surface=mix(vec3(.72,.52,.36),vec3(.35,.65,.53),mat.z);
    if(version==2){float d=clamp(mat.x/deltaMax,-1.,1.);surface=mix(vec3(.82,.82,.72),d<0.?vec3(.17,.48,.58):vec3(.84,.40,.15),abs(d));}
    surface*=.73+.48*max(0.,sun);
    if(showContour==1){float t=(p.y+originY)/interval;float dist=abs(fract(t+.5)-.5);float w=max(fwidth(t),.00001);surface=mix(surface,vec3(.19,.25,.19),.40*(1.-smoothstep(.20*w,1.00*w,dist))*(1.-smoothstep(.3,.85,w)));}
    float cut=relativeCut==1?cutDistance:p.y-level;
    if(cutEnabled==1 && cut<0.){surface=mix(surface,vec3(.24,.68,.70),.56);float edge=smoothstep(0.,max(fwidth(cut)*1.4,.000001),-cut);surface=mix(vec3(.76,.96,.89),surface,edge);}
    if(pass==1)surface=mix(surface,vec3(.27,.34,.30),.38);
    color=vec4(surface,1.);
  }`;
  function shader(type, txt) {
    let s = gl.createShader(type);
    gl.shaderSource(s, txt);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw Error(gl.getShaderInfoLog(s));
    return s;
  }
  program = gl.createProgram();
  gl.attachShader(program, shader(gl.VERTEX_SHADER, vs));
  gl.attachShader(program, shader(gl.FRAGMENT_SHADER, fs));
  gl.linkProgram(program);
  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw Error(gl.getProgramInfoLog(program));
  gl.useProgram(program);
  for (const name
           of ['eye', 'rightAxis', 'upAxis', 'backAxis', 'lens', 'version', 'palette', 'wire', 'pass',
               'showContour', 'cutEnabled', 'relativeCut', 'windowBox', 'light', 'heights', 'originY', 'interval',
               'deltaMax', 'level'])
    uniform[name] = gl.getUniformLocation(program, name);
  gl.enable(gl.DEPTH_TEST);
  gl.enable(gl.BLEND);
  gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
  gl.uniform3fv(uniform.light, [-.54, .71, -.45]);
  return true;
}
function dispose(m) {
  if (!m || !gl) return;
  gl.deleteBuffer(m.vbo);
  gl.deleteBuffer(m.ibo);
  if (m.lines) gl.deleteBuffer(m.lines);
  gl.deleteVertexArray(m.vao);
}
function meshPacket(buffer) {
  let dv = new DataView(buffer);
  if (dv.getUint32(0, false) !== 0x5a545631) throw Error('网格格式不符');
  const len = dv.getUint32(4, true), start = 8 + 4 * Math.ceil(len / 4);
  const meta = JSON.parse(new TextDecoder().decode(new Uint8Array(buffer, 8, len)));
  const stride = meta.stride || 6;
  if (meta.version !== 1 || ![6, 7].includes(stride) || meta.source !== scene.sha256 ||
      start + meta.vertices * stride * 4 + meta.triangles * 12 !== buffer.byteLength)
    throw Error('网格和当前岩土源不同');
  const verts = new Float32Array(buffer, start, meta.vertices * stride),
        ids = new Uint32Array(buffer, start + meta.vertices * stride * 4);
  const m = {meta, verts, ids, stride, lines: null};
  let low = Infinity, high = -Infinity;
  for (let i = 2; i < verts.length; i += stride) {
    low = Math.min(low, verts[i]);
    high = Math.max(high, verts[i]);
  }
  m.range = [low, high];
  if (gl) {
    m.vao = gl.createVertexArray();
    gl.bindVertexArray(m.vao);
    m.vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, m.vbo);
    gl.bufferData(gl.ARRAY_BUFFER, verts, gl.STATIC_DRAW);
    for (let i = 0; i < 2; i++) {
      gl.enableVertexAttribArray(i);
      gl.vertexAttribPointer(i, 3, gl.FLOAT, false, 4 * stride, i * 12);
    }
    if (stride === 7) {
      gl.enableVertexAttribArray(2);
      gl.vertexAttribPointer(2, 1, gl.FLOAT, false, 28, 24);
    }
    m.ibo = gl.createBuffer();
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.ibo);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, ids, gl.STATIC_DRAW);
    gl.bindVertexArray(null);
  }
  return m;
}
function lineBuffer(m) {
  if (m.lines) return;
  let lines;
  if (m.meta.overview) {
    lines = new Uint32Array(m.ids.length * 2);
    let j = 0;
    const n = scene.counts[0];
    for (let i = 0; i < m.ids.length; i += 3) {
      const a = m.ids[i], b = m.ids[i + 1], c = m.ids[i + 2];
      if (a < n && b < n) {
        lines[j++] = a;
        lines[j++] = b;
      }
      if (b < n && c < n) {
        lines[j++] = b;
        lines[j++] = c;
      }
      if (c < n && a < n) {
        lines[j++] = c;
        lines[j++] = a;
      }
    }
    lines = lines.subarray(0, j);
  } else {
    const n = 6, idx = (i, j) => j * (n + 1) - j * (j - 1) / 2 + i;
    const inner = [];
    for (let i = 0; i < n; i++)
      inner.push(idx(i, 0), idx(i + 1, 0), idx(0, i), idx(0, i + 1), idx(n - i, i), idx(n - i - 1, i + 1));
    lines = new Uint32Array(m.meta.parents * inner.length);
    let j = 0;
    for (let f = 0; f < m.meta.parents; f++)
      for (const id of inner) lines[j++] = f * 28 + id;
  }
  m.lineCount = lines.length;
  m.lines = gl.createBuffer();
  gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.lines);
  gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, lines, gl.STATIC_DRAW);
}
function updateBasis() {
  const y = camera.yaw, p = camera.pitch, c = Math.cos(y), s = Math.sin(y), cp = Math.cos(p), sp = Math.sin(p);
  const back = [s * cp, sp, c * cp];
  basis =
      {right: [c, 0, -s], up: [-s * sp, cp, -c * sp], back, eye: add(camera.target, mul(back, camera.distance))};
}
function project(x, y, z) {
  const d = sub([x, y, z], basis.eye), depth = -dot(basis.back, d);
  if (depth <= 0) return null;
  return [
    cw / 2 + dot(d, basis.right) * ch / (2 * tan * depth), ch / 2 - dot(d, basis.up) * ch / (2 * tan * depth)
  ];
}
function nice(distance) {
  const u = 10 ** Math.floor(Math.log10(Math.max(.0001, distance))), s = distance / u;
  return (s >= 5 ? 5 : s >= 2 ? 2 : 1) * u;
}
function requestDraw() {
  if (!rendering) {
    rendering = true;
    requestAnimationFrame(draw);
  }
}
function draw() {
  rendering = false;
  if (!scene) return;
  const rect = canvas.getBoundingClientRect(), ratio = Math.min(2, window.devicePixelRatio || 1);
  cw = Math.max(1, rect.width);
  ch = Math.max(1, rect.height);
  const w = Math.round(cw * ratio), h = Math.round(ch * ratio);
  if (canvas.width !== w || canvas.height !== h) {
    canvas.width = ink.width = w;
    canvas.height = ink.height = h;
  }
  updateBasis();
  const m = detail || overview;
  const grad = m?.range?.every(Number.isFinite) ?
      m.range :
      [scene.bounds[1] - scene.origin[1], scene.bounds[4] - scene.origin[1]];
  displayRange = grad;
  contourStep =
      $('interval').value === 'auto' ? nice(Math.max(.1, (grad[1] - grad[0]) / 11)) : Number($('interval').value);
  const meters = nice(camera.distance * 2 * tan / ch * 87);
  $('scaleBar').style.width = (meters * ch / (2 * tan * camera.distance)) + 'px';
  $('scaleText').textContent = meters >= 1000 ? fmt(meters / 1000) + ' km' : fmt(meters) + ' m';
  $('north').style.transform = 'rotate(' + (-camera.yaw) + 'rad)';
  const color = Number($('color').value), delta = Math.max(.001, m?.meta.max_change || .001);
  const palette = mode === 'delta' ? ['#398498', '#d1d2bd', '#cc723d'] :
      color === 1                  ? ['#aaaba6', '#ab7b43'] :
      color === 2                  ? ['#b9875d', '#5b9c87'] :
                                     ['#537c68', '#8c9b70', '#b6a778', '#d5c9ad', '#e5dfd0'];
  $('ramp').style.background = 'linear-gradient(90deg,' + palette.join(',') + ')';
  $('legendLow').textContent = mode === 'delta' ? signed(-delta * 1000, 1) + ' mm' :
      color === 1                               ? '露岩' :
      color === 2                               ? '受约束' :
                                                  fmt(grad[0] + scene.origin[1], 0) + ' m';
  $('legendHigh').textContent = mode === 'delta' ? signed(delta * 1000, 1) + ' mm' :
      color === 1                                ? '≥ 5 m' :
      color === 2                                ? '完整重建' :
                                                   fmt(grad[1] + scene.origin[1], 0) + ' m';
  if (gl && program) {
    gl.viewport(0, 0, w, h);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.useProgram(program);
    for (const [k, v] of Object.entries(
             {eye: basis.eye, rightAxis: basis.right, upAxis: basis.up, backAxis: basis.back}))
      gl.uniform3fv(uniform[k], v);
    const near = Math.max(.2, camera.distance * .001),
          far = camera.distance +
        2.5 * Math.hypot(scene.bounds[3] - scene.bounds[0], scene.bounds[5] - scene.bounds[2]);
    gl.uniform4f(
        uniform.lens, ch / (cw * tan), 1 / tan, (far + near) / (far - near), -2 * far * near / (far - near));
    let b = detail?.meta.box || [0, 0, 0, 0];
    gl.uniform4f(
        uniform.windowBox, b[0] - scene.origin[0], b[1] - scene.origin[2], b[2] - scene.origin[0],
        b[3] - scene.origin[2]);
    gl.uniform1i(uniform.palette, color);
    gl.uniform1i(uniform.showContour, $('contour').checked ? 1 : 0);
    gl.uniform2fv(uniform.heights, grad);
    gl.uniform1f(uniform.originY, scene.origin[1]);
    gl.uniform1f(uniform.interval, contourStep);
    gl.uniform1f(uniform.deltaMax, delta);
    gl.uniform1f(uniform.level, Number($('level').value) - scene.origin[1]);
    function pass(m, part) {
      if (!m || !m.ids.length) return;
      gl.bindVertexArray(m.vao);
      gl.uniform1i(uniform.pass, part);
      gl.uniform1i(uniform.version, mode === 'base' ? 0 : mode === 'trial' ? 1 : 2);
      gl.uniform1i(
          uniform.cutEnabled,
          $('cut').checked && !m.meta.overview && m.meta.level === Number($('level').value) ? 1 : 0);
      gl.uniform1i(uniform.relativeCut, m.stride === 7 ? 1 : 0);
      gl.uniform1i(uniform.wire, 0);
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.ibo);
      gl.enable(gl.POLYGON_OFFSET_FILL);
      gl.polygonOffset(1, 1);
      gl.drawElements(gl.TRIANGLES, m.ids.length, gl.UNSIGNED_INT, 0);
      gl.disable(gl.POLYGON_OFFSET_FILL);
      if ($('wire').checked && (!detail || !m.meta.overview)) {
        lineBuffer(m);
        gl.uniform1i(uniform.wire, 1);
        gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.lines);
        gl.drawElements(gl.LINES, m.lineCount, gl.UNSIGNED_INT, 0);
      }
      gl.bindVertexArray(null);
    }
    pass(overview, detail ? 1 : 0);
    pass(detail, 2);
  }
  overlay.setTransform(ratio, 0, 0, ratio, 0, 0);
  overlay.clearRect(0, 0, cw, ch);
  const O = scene.origin, trial = mode !== 'base';
  const screen = (x, z, h) => project(x - O[0], h - O[1], z - O[2]);
  if ($('marked').checked && scene.benchmark?.traces) {
    overlay.lineWidth = 2.2;
    for (const e of scene.benchmark.traces) {
      overlay.strokeStyle = e.moved ? '#55dedb' : '#ec9353';
      overlay.beginPath();
      let open = false;
      for (const [x, z, h, t] of e.points) {
        const q = screen(x, z, trial ? t : h);
        if (!q) {
          open = false;
          continue;
        }
        if (open)
          overlay.lineTo(...q);
        else
          overlay.moveTo(...q);
        open = true;
      }
      overlay.stroke();
    }
  }
  function marker(q, text) {
    if (!q || q[0] < 0 || q[1] < 0 || q[0] > cw || q[1] > ch) return;
    overlay.fillStyle = '#243c32';
    overlay.strokeStyle = '#ffe5a5';
    overlay.lineWidth = 1.4;
    overlay.beginPath();
    overlay.arc(q[0], q[1], 4, 0, 2 * Math.PI);
    overlay.fill();
    overlay.stroke();
    if (text) {
      overlay.font = 'bold 12px Consolas,monospace';
      overlay.lineWidth = 3;
      overlay.strokeStyle = '#20372e';
      overlay.strokeText(text, q[0] + 7, q[1] - 6);
      overlay.fillStyle = '#ffe7ab';
      overlay.fillText(text, q[0] + 7, q[1] - 6);
    }
  }
  if (section) {
    overlay.lineWidth = 1.6;
    overlay.strokeStyle = '#f9ce79';
    overlay.setLineDash([5, 3]);
    overlay.beginPath();
    let last = false;
    section.samples.forEach((v, i) => {
      if (!v) {
        last = false;
        return;
      }
      const [x, z] = along(section.line, section.distance[i]);
      const q = screen(x, z, v[trial ? 1 : 0]);
      if (!q) {
        last = false;
        return;
      }
      if (last)
        overlay.lineTo(...q);
      else
        overlay.moveTo(...q);
      last = true;
    });
    overlay.stroke();
    overlay.setLineDash([]);
    let cum = 0;
    section.line.forEach((p, i) => {
      if (i) cum += Math.hypot(p[0] - section.line[i - 1][0], p[1] - section.line[i - 1][1]);
      let j = closest(section.distance, cum);
      if (section.samples[j])
        marker(screen(p[0], p[1], section.samples[j][trial ? 1 : 0]), String.fromCharCode(65 + i));
    });
    if (hoverIndex >= 0 && section.samples[hoverIndex]) {
      let pt = along(section.line, section.distance[hoverIndex]);
      marker(screen(...pt, section.samples[hoverIndex][trial ? 1 : 0]), '');
    }
  }
  if (probe?.inside) marker(screen(probe.x, probe.z, trial ? probe.trial : probe.reference), '');
  if (profileDraft?.length) marker(screen(profileDraft[0].x, profileDraft[0].z, profileDraft[0].h), 'A');
}
function along(line, d) {
  for (let i = 1; i < line.length; i++) {
    const a = line[i - 1], b = line[i], l = Math.hypot(b[0] - a[0], b[1] - a[1]);
    if (d <= l || i === line.length - 1) return [a[0] + (b[0] - a[0]) * d / l, a[1] + (b[1] - a[1]) * d / l];
    d -= l;
  }
}
function closest(values, d) {
  let lo = 0, hi = values.length - 1;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (values[mid] < d)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo > 0 && d - values[lo - 1] < values[lo] - d ? lo - 1 : lo;
}
function comparingBeds() {
  return mode === 'base' && !!scene?.formation;
}
function plottedSamples() {
  return comparingBeds() && section?.formed ? section.formed : section?.samples;
}
function drawChart() {
  const comparing = comparingBeds() && !!section?.formed;
  $('plotBase').textContent = comparing ? '输土前床面' : '源床面';
  $('plotTrial').textContent = comparing ? '输土后床面' : '曲面试验';
  $('plotDiff').textContent = comparing ? '重算后减改前' : '试验减源床面';
  document.querySelectorAll('.height-key').forEach(key => key.hidden = profileDiff);
  $('deltaKey').hidden = !profileDiff;
  const cornerHeights = !comparing && profileDiff && station?.fine_section_m?.length === 5 && section?.line.length === 3 &&
      !section.custom ? station.fine_section_m : null;
  $('fineCornerKey').hidden = !cornerHeights;
  const r = chart.getBoundingClientRect(), dpr = Math.min(2, devicePixelRatio || 1), w = r.width, h = r.height;
  chart.width = Math.max(1, Math.round(w * dpr));
  chart.height = Math.round(h * dpr);
  pen.setTransform(dpr, 0, 0, dpr, 0, 0);
  if (!section) return;
  const series = plottedSamples();
  const left = 61, right = w - 20, top = 12, bottom = h - 27, valid = series.filter(Boolean);
  if (!valid.length) {
    pen.fillStyle = '#677264';
    pen.fillText('所选线段没有穿过已登记的地面', left, top + 30);
    return;
  }
  let lo = Infinity, hi = -Infinity;
  for (const s of valid) {
    if (profileDiff) {
      lo = Math.min(lo, 0, s[3] * 1000);
      hi = Math.max(hi, 0, s[3] * 1000);
    } else {
      lo = Math.min(lo, s[2], s[0], s[1]);
      hi = Math.max(hi, s[0], s[1], s[2]);
    }
  }
  const witness = !comparing && Number.isFinite(station?.measured_departure_m) && !section.custom && section.samples[0] &&
          section.samples.at(-1) ?
      station.measured_departure_m :
      null;
  const witnessY = witness == null ? null :
      profileDiff                  ? witness * 1000 :
                                     (section.samples[0][0] + section.samples.at(-1)[0]) / 2 + witness;
  if (witnessY != null) {
    lo = Math.min(lo, witnessY);
    hi = Math.max(hi, witnessY);
  }
  const cornerOffsets = cornerHeights?.map(h => (h - cornerHeights[2]) * 1000);
  if (cornerOffsets) {
    lo = Math.min(lo, ...cornerOffsets);
    hi = Math.max(hi, ...cornerOffsets);
  }
  let pad = Math.max(profileDiff ? .05 : .005, (hi - lo) * .13);
  lo -= pad;
  hi += pad;
  const length = section.distance.at(-1), sx = d => left + (right - left) * d / length,
        sy = y => bottom - (bottom - top) * (y - lo) / (hi - lo);
  pen.font = '10px Consolas,monospace';
  pen.textBaseline = 'middle';
  for (let i = 0; i < 4; i++) {
    const val = lo + (hi - lo) * i / 3, y = sy(val);
    pen.strokeStyle = '#e3e5db';
    pen.beginPath();
    pen.moveTo(left, y);
    pen.lineTo(right, y);
    pen.stroke();
    pen.textAlign = 'right';
    pen.fillStyle = '#6b766a';
    pen.fillText(fmt(val, hi - lo < 2 ? 2 : hi - lo < 30 ? 1 : 0), left - 7, y);
  }
  if (profileDiff) {
    const y = sy(0);
    pen.strokeStyle = '#748677';
    pen.setLineDash([3, 4]);
    pen.beginPath();
    pen.moveTo(left, y);
    pen.lineTo(right, y);
    pen.stroke();
    pen.setLineDash([]);
    pen.fillStyle = '#526556';
    pen.textAlign = 'left';
    pen.fillText('原地面 0', left + 4, y - 7);
  }
  function trace(column, color, dash, coef = 1) {
    pen.strokeStyle = color;
    pen.lineWidth = column === 1 ? 2 : 1.5;
    pen.setLineDash(dash);
    pen.beginPath();
    let open = false;
    series.forEach((s, i) => {
      if (!s) {
        open = false;
        return;
      }
      const x = sx(section.distance[i]), y = sy(s[column] * coef);
      if (open)
        pen.lineTo(x, y);
      else
        pen.moveTo(x, y);
      open = true;
    });
    pen.stroke();
    pen.setLineDash([]);
  }
  if (profileDiff)
    trace(3, '#b46731', [], 1000);
  else {
    trace(2, '#918b78', [3, 3]);
    trace(0, '#456c5a', []);
    trace(1, '#be703b', [5, 3]);
  }
  function fineMarker(x, y) {
    pen.fillStyle = '#315b75';
    pen.beginPath();
    pen.moveTo(x, y - 4);
    pen.lineTo(x + 4, y);
    pen.lineTo(x, y + 4);
    pen.lineTo(x - 4, y);
    pen.fill();
  }
  if (cornerOffsets) {
    const [a, b] = section.line;
    const pivot = Math.hypot(b[0] - a[0], b[1] - a[1]);
    const at = [0, pivot / 2, pivot, (pivot + length) / 2, length];
    cornerOffsets.forEach((v, i) => fineMarker(sx(at[i]), sy(v)));
  }
  if (witnessY != null) {
    const x = sx(length / 2), y = sy(witnessY);
    fineMarker(x, y);
    pen.textAlign = 'left';
    pen.fillText('复算中点', x + 8, y);
  }
  pen.textAlign = 'left';
  pen.fillText(profileDiff ? 'mm' : 'm', 7, top + 1);
  for (let i = 0; i <= 4; i++) {
    let d = length * i / 4;
    pen.textAlign = i === 0 ? 'left' : i === 4 ? 'right' : 'center';
    pen.fillText(fmt(d, length < 50 ? 1 : 0) + ' m', sx(d), h - 9);
  }
  if (hoverIndex >= 0) {
    let x = sx(section.distance[hoverIndex]);
    pen.strokeStyle = '#82927f';
    pen.beginPath();
    pen.moveTo(x, top);
    pen.lineTo(x, bottom);
    pen.stroke();
  }
}
function setMode(v) {
  mode = v;
  for (const b of document.querySelectorAll('[data-mode]'))
    b.setAttribute('aria-pressed', String(b.dataset.mode === mode));
  $('modeNote').textContent = {base: '地形包里的原始地面', trial: '试验规则算出的地面',
    delta: '相对原地面，蓝绿处降低，橙色处抬高'}[v];
  if (comparingBeds()) $('modeNote').textContent = scene.formation.after ? '正在看坡面输土后生成的床面' : '正在看改动前生成的床面';
  $('color').disabled = v === 'delta';
  document.querySelectorAll('.interpolated').forEach(e => e.hidden = comparingBeds());
  if (probe) showProbe(probe);
  drawChart();
  updateChecks();
  requestDraw();
}
function showProbe(d) {
  probe = d;
  $('outlet').disabled = !d?.inside;
  $('outletReading').textContent = '';
  $('probeWhere').textContent = d ? 'X ' + fmt(d.x, 2) + '  /  Z ' + fmt(d.z, 2) : '单击地面取样';
  for (const [id, key] of [['readBase', 'reference'], ['readTrial', 'trial'], ['readRock', 'rock']])
    $(id).textContent = d?.inside ? fmt(d[key], 3) + ' m' : '—';
  $('readDelta').textContent = d?.inside ? signed(d.delta * 1000, 2) + ' mm' : '—';
  $('readSoil').textContent =
      d?.inside ? fmt(d.reference - d.rock, 3) + ' → ' + fmt(d.trial - d.rock, 3) + ' m' : '—';
  $('readSlope').textContent = d?.inside ? fmt(d.reference_slope, 2) + '° → ' + fmt(d.trial_slope, 2) + '°' : '—';
  if (comparingBeds() && d?.inside) {
    $('readSoil').textContent = fmt(d.reference - d.rock, 3) + ' m';
    $('readSlope').textContent = fmt(d.reference_slope, 2) + '°';
  }
  $('reason').textContent = !d ?
      '' :
      !d.inside ?
      '该坐标在源床面之外' :
      ((d.lithology ? d.lithology + ' · ' : '') +
       (why.filter((_, i) => d.anchors & (1 << i)).join(' · ') || '覆土坡') + '　坡向权重 ' + fmt(d.strength, 2));
  if (comparingBeds() && d?.inside)
    $('reason').textContent = (d.lithology || '岩性未登记') + (d.reference > d.rock ? ' · 有覆土' : ' · 基岩出露');
  requestDraw();
}
async function loadProbe(x, z, focus = false) {
  const epoch = ++probeEpoch, sceneId = sceneEpoch;
  let d = await json('/api/probe', {x, z});
  if (epoch !== probeEpoch || sceneId !== sceneEpoch) return;
  showProbe(d);
  if (focus && d.inside) {
    camera.target[1] = (mode === 'base' ? d.reference : d.trial) - scene.origin[1];
    requestDraw();
  }
}
async function loadSection(line, custom = false) {
  const epoch = ++profileEpoch, sceneId = sceneEpoch;
  const params = {line: line.map(p => p.join(',')).join(';'), count: 301};
  const pair = scene.formation;
  const [data, other] = await Promise.all([json('/api/section', params),
    pair ? json('/api/section', {...params, source: pair.peer}) : null]);
  if (epoch !== profileEpoch || sceneId !== sceneEpoch) return;
  if (other) {
    if (data.distance.length !== other.distance.length || data.distance.some((v,i) => v !== other.distance[i]))
      throw Error('两份床面的剖面位置不一致');
    data.formed = data.samples.map((p, i) => {
      const q = other.samples[i];
      if (!p || !q) return null;
      const before = pair.after ? q[0] : p[0], after = pair.after ? p[0] : q[0];
      return [before, after, p[2], after - before];
    });
  }
  data.custom = custom;
  section = data;
  hoverIndex = -1;
  $('sectionReading').textContent = '';
  $('lineLength').textContent = fmt(data.distance.at(-1), 1) + ' m';
  drawChart();
  requestDraw();
  syncURL();
}
function updateChecks() {
  if (!scene) return;
  const m = detail?.meta;
  $('checkInfo').textContent = m ?
      '窗口内 ' + fmt(m.parents, 0) + ' 个源面，最大高差 ' + fmt(m.max_change * 1000, 2) +
          ' mm。单面覆土体积最大误差 ' + m.max_volume_error.toExponential(1) + ' m³。' :
      '全岛为概览精度。进入站位或放大，查看六等分的源曲面与局部土量。';
  $('cutInfo').textContent = $('cut').checked && m?.level != null ? '固定 ' + fmt(m.level, 3) + ' m · 低地面积 ' +
          fmt(m.reference_slice[0], 1) + ' → ' + fmt(m.trial_slice[0], 1) + ' m²，水位以下容量 ' +
          fmt(m.reference_slice[1], 2) + ' → ' + fmt(m.trial_slice[1], 2) + ' m³。' :
                                                                    '';
  const b = !comparingBeds() && ['corner', 'shore'].includes(station?.id) ? scene.benchmark : null;
  $('edgeCheck').textContent = b ? '反馈处 ' + b.edges + ' 条原等高共边，曲面试验有 ' + b.moved +
          ' 条偏离原溢口高程超过 ' + fmt(b.tolerance * 1000, 2) + ' mm。' +
          (b.right_angles != null ?
               '原 ' + b.right_angles + ' 个直角中，' + b.still_right + ' 个的两边仍在该容差内。' :
               '') :
                                   '';
  if (station?.id === 'rock' && Number.isFinite(station.coarse_turn_deg))
    $('edgeCheck').textContent = '同址露岩横断面：两档复算的转角分别为 ' +
        fmt(Math.abs(station.coarse_turn_deg), 1) + '°、' + fmt(Math.abs(station.fine_turn_deg), 1) + '°。' +
        (station.lith_contact ? '两侧还测到相同的岩性分界。' : '两档都量到坡折，成因尚未细分。');
  if (Number.isFinite(station?.measured_departure_m))
    $('edgeCheck').textContent = '独立细档中点相对两端连线 ' + signed(station.measured_departure_m, 3) +
        ' m，此处曲面试验 ' + signed(station.trial_departure_m, 3) +
        (station.id === 'blind-cover' ? ' m。成形时留出了这个中点，只在验收时打开。' : ' m。此断面参与拟合。');
  if (station?.id === 'steep-cover')
    $('edgeCheck').textContent += ' 此处有超过松散层摩擦角的实测陡面，原岩土起伏也需复核。';
  if (b && $('marked').checked) $('edgeCheck').textContent += ' 地图上橙色共边仍贴原溢口高程，青色共边的偏离超过上述容差。';
  const paired = b?.fine_corners?.filter(c => c.candidate_still_level) || [];
  if (paired.length) {
    const relief = paired.map(c => c.fine_relief_m * 100);
    $('edgeCheck').textContent += ' 仍贴平且有细档对照的 ' + paired.length + ' 处直角，两边测点的高低差为 ' +
        fmt(Math.min(...relief), 1) + '～' + fmt(Math.max(...relief), 1) + ' cm。';
  }
  if (comparingBeds()) {
    $('checkInfo').textContent = scene.formation.note || '剖面在相同世界坐标逐点读取两份生成床面。';
    $('edgeCheck').textContent = '';
    if (Number.isFinite(scene.formation.pools_25m2))
      $('edgeCheck').textContent = '同一画幅内，蓄水面积达到 25 m² 的小型洼地有 ' + scene.formation.pools_25m2 + ' 处。';
    $('cutInfo').textContent = $('cut').checked && m?.level != null ? '当前床面在 ' + fmt(m.level,3) +
      ' m 以下面积 ' + fmt(m.reference_slice[0],1) + ' m²，可容 ' + fmt(m.reference_slice[1],2) + ' m³。' : '';
  }
  $('surveyCheck').hidden = comparingBeds() || !Number.isInteger(scene.observations?.improved);
  $('footStats').textContent = m ? fmt(m.triangles, 0) + ' 个调查三角面　·　米制原比例' :
                                   fmt(scene.counts[1], 0) + ' 个源三角面　·　米制原比例';
}
function patchSpan() {
  return Math.max(40, 2 * tan * camera.distance * Math.max(1, cw / ch) * 1.28);
}
async function refreshPatch(force = false) {
  if (!scene) return;
  const span = patchSpan(), x = camera.target[0] + scene.origin[0], z = camera.target[2] + scene.origin[2];
  if (station?.id === 'island' && camera.view === '全岛' || span > 2300) {
    ++meshEpoch;
    meshController?.abort();
    dispose(detail);
    detail = null;
    status(gl ? '' : '浏览器未启用 WebGL 2，坐标与剖面仍可使用');
    updateChecks();
    requestDraw();
    return;
  }
  if (!force && detail) {
    const box = detail.meta.box, old = box[2] - box[0];
    if (span < old * 1.1 && span > old * .35 && Math.abs(x - (box[0] + box[2]) / 2) < old * .17 &&
        Math.abs(z - (box[1] + box[3]) / 2) < old * .17)
      return;
  }
  const epoch = ++meshEpoch, sceneId = sceneEpoch;
  meshController?.abort();
  meshController = new AbortController();
  status('正在读取调查窗…');
  const q = {mode: 'detail', x: x.toFixed(3), z: z.toFixed(3), span: span.toFixed(3)};
  if ($('cut').checked) q.level = $('level').value;
  try {
    const response = await fetch('/api/mesh?' + args(q), {signal: meshController.signal});
    if (!response.ok) throw Error((await response.json()).error);
    const buffer = await response.arrayBuffer();
    if (epoch !== meshEpoch || sceneId !== sceneEpoch) return;
    const m = meshPacket(buffer);
    dispose(detail);
    detail = m;
    status(!gl ? '当前浏览器未启用 WebGL 2，仍可使用坐标和剖面' : m.meta.parents ? '' : '窗口内没有源床面');
    updateChecks();
    requestDraw();
  } catch (e) {
    if (epoch === meshEpoch && sceneId === sceneEpoch) {
      dispose(detail);
      detail = null;
      updateChecks();
      errorMessage(e);
      requestDraw();
    }
  }
}
function later() {
  clearTimeout(loadTimer);
  loadTimer = setTimeout(() => refreshPatch().catch(errorMessage), 160);
}
function frameIsland(resetAngles = true) {
  if (!overview) return;
  cw = Math.max(1, canvas.clientWidth);
  ch = Math.max(1, canvas.clientHeight);
  if (resetAngles) {
    camera.yaw = .61;
    camera.pitch = .47;
  }
  updateBasis();
  const {right, up, back} = basis, v = overview.verts, stride = overview.stride, aspect = cw / ch;
  let xmin = Infinity, xmax = -Infinity, ymin = Infinity, ymax = -Infinity, zmin = Infinity, zmax = -Infinity;
  for (let i = 0; i < v.length; i += stride) {
    const x = v[i] * right[0] + v[i + 1] * right[2], y = v[i] * up[0] + v[i + 2] * up[1] + v[i + 1] * up[2],
          z = v[i] * back[0] + v[i + 2] * back[1] + v[i + 1] * back[2];
    xmin = Math.min(xmin, x);
    xmax = Math.max(xmax, x);
    ymin = Math.min(ymin, y);
    ymax = Math.max(ymax, y);
    zmin = Math.min(zmin, z);
    zmax = Math.max(zmax, z);
  }
  const X = (xmin + xmax) / 2, Y = (ymin + ymax) / 2, Z = (zmin + zmax) / 2;
  camera.target = add(add(mul(right, X), mul(up, Y)), mul(back, Z));
  let dist = 1;
  for (let i = 0; i < v.length; i += stride) {
    const x = v[i] * right[0] + v[i + 1] * right[2] - X,
          y = v[i] * up[0] + v[i + 2] * up[1] + v[i + 1] * up[2] - Y,
          z = v[i] * back[0] + v[i + 2] * back[1] + v[i + 1] * back[2] - Z;
    dist = Math.max(dist, z + Math.max(Math.abs(x) / (aspect * tan * .87), Math.abs(y) / (tan * .88)));
  }
  camera.distance = dist;
}
const stationGuides = {
  island: ['整座岛的山脊和低谷在哪？', '用俯视找走向，用斜视看起伏。选一个局部观察位置，可以放大到一小段地面。'],
  corner: ['两类水面的交界为什么会拐直角？', '勾选「原始三角网」和「反馈共边」。橙线仍贴着原来的溢水高度，青线已经偏离。看直角的两条边是否还沿着网格。'],
  mantle: ['这段土坡中间该凹下去多少？', '看下方剖面的高差图。蓝色菱形是用更细网格重算的中点，比较橙线中间离它还有多远。'],
  'blind-cover': ['没看过中点时，能推准这个土坡吗？', '这是离覆土样例最近、原地面中点有覆土的留出边。切到剖面高差图，把试验橙线和零线分别与蓝色菱形比较，谁更近谁更准。'],
  'current-shore': ['离原直角最近的湖岸现在在哪里？', '这里按本湖溢口高度和相连盆地定位。点击“水系透视”可看第 85 天 07:30 的地表水。'],
  'steep-cover': ['这段很陡的覆土坡也适合变圆吗？', '用「覆土厚度」设色，再点两侧看坡度。对照高差图里的复算中点，检查陡坡上的弯曲幅度。'],
  rock: ['该有棱角的岩坎保住了吗？', '看地图上 B 点两侧，再看下方剖面的高程图。这里粗细两档都算出了陡折，试验地面也应保留这个折角。'],
  depression: ['这处洼地还能兜住多深的水？', '在预设测点点击「测局部出口」。比较两版地面上，水要涨多高才能越过最低处，流到这个 200 米调查窗的边缘。'],
  slope: ['坡上的折线跟着岩土变化，还是跟着网格？', '勾选「原始三角网」，用「覆土厚度」设色，在折线两侧点地面看岩性、土厚和坡度。'],
  channel: ['河槽在地面上有多深？', '用「选取剖面」从一侧河岸点到另一侧。看剖面中间有没有低于两岸的槽底。'],
  outlet: ['原来的洼地从多高的位置开始排水？', '点洼地底部，再点「测局部出口」，比较两版通向调查窗边缘的最低外排高程。'],
  shore: ['当时截图里的水斑，对应什么地形？', '在原位置勾选「固定水位切地形」，对照反馈截图，看看水斑是否落在低地里。'],
  streak: ['那条笔直的水痕下方真的有沟吗？', '用「选取剖面」横穿水痕，看中间有没有凹槽，再沿水痕换个位置复查。'],
  confluence: ['两条支流在地面上如何汇合？', '从俯视找两条低谷，再斜看汇合处。单击谷底和中间的高地，可以核对它们的高程。'],
  custom: ['想检查自己发现的一处地形？', '输入 X、Z 后点击「定位」。用「选取剖面」在坡或沟的两侧各点一次，就能比较两版地面。']
};
function showStationGuide(id) {
  const [question, how] = stationGuides[id] || ['这处地面是什么形状？', '单击地面看岩土和高程，用剖面对比两版地形。'];
  $('stationQuestion').textContent = question;
  $('stationHow').textContent = id === 'corner' && !scene?.benchmark ?
      '勾选「原始三角网」和「固定水位切地形」。在同一个水位切换两版地面，看看直角的两条边是否还沿着网格。' : how;
  if (id === 'corner' && station?.fine_section_m)
    $('stationHow').textContent += ' 下方剖面切到高差图，可看细档在这两条边上量到的五个高度。';
  $('stationGuide').hidden = false;
  for (const button of $('stationKeys').children)
    button.setAttribute('aria-pressed', String(button.dataset.station === id));
}
function go(s, desired, savedCamera = null) {
  if (!scene || !s) return;
  station = s;
  exactLink = !!savedCamera;
  camera.view = s.id === 'island' ? '全岛' : '站位';
  if (s.id === 'island' && !savedCamera) {
    $('cut').checked = false;
    $('levelNote').hidden = true;
    $('marked').checked = false;
  }
  if (s.id === 'corner' && scene.benchmark) $('marked').checked = desired !== 'base';
  camera.target = [s.x - scene.origin[0], 0, s.z - scene.origin[2]];
  camera.distance = s.id === 'island' ? s.span * 1.11 / (2 * tan * Math.min(1, cw / ch)) :
                                        s.span / (2 * tan * Math.max(1, cw / ch));
  if (s.id === 'island') {
    frameIsland();
  } else {
    camera.pitch = s.id === 'corner' ? .94 : .70;
    camera.yaw = .48;
  }
  if (savedCamera) {
    camera.target = savedCamera.slice(0, 3);
    camera.yaw = savedCamera[3];
    camera.pitch = clamp(savedCamera[4], .12, 1.568);
    camera.distance = Math.max(9, savedCamera[5]);
    camera.view = '自由';
  }
  $('station').value = s.id;
  showStationGuide(s.id);
  $('coordX').value = s.x.toFixed(2);
  $('coordZ').value = s.z.toFixed(2);
  $('viewName').textContent = s.id === 'island' ? '全岛定位' : s.name;
  setMode(desired || (s.id === 'island' || scene.formation ? 'base' : mode === 'base' ? 'trial' : mode));
  if (comparingBeds() && ['corner','rock','mantle','depression'].includes(s.id))
    $('stationHow').textContent = s.id === 'depression' ?
      '点「测局部出口」读当前床面的外排高度。切换到另一份床面，可在同一位置再量一次。' :
      '下方剖面叠放两份游戏格式床面在同一条测线上的真实高程。点地图上方的切换按钮，相机和切面高度都会留在原位。';
  if (comparingBeds() && s.id==='rock' && Number.isFinite(scene.formation.rock_cover_m)) {
    $('stationQuestion').textContent = '原来的岩坎现在还出露吗？';
    $('stationHow').textContent = '这份源包中，B 点覆土 ' + fmt(scene.formation.rock_cover_m,2) +
      ' m，基岩断面转折 ' + fmt(scene.formation.rock_turn_deg,2) + '°。灰虚线是当前这份岩面。';
  }
  status('');
  profileDraft = null;
  section = null;
  $('lineLength').textContent = '';
  $('sectionReading').textContent = '';
  drawChart();
  showProbe(null);
  $('draw').setAttribute('aria-pressed', 'false');
  $('stage').classList.remove('picking');
  loadProbe(s.x, s.z, !savedCamera && s.id !== 'island').catch(errorMessage);
  loadSection(s.line, s.id === 'custom').catch(errorMessage);
  refreshPatch(true).catch(errorMessage);
  requestDraw();
  syncURL();
}
async function loadScene(first = false, transfer = null) {
  const epoch = ++sceneEpoch;
  ++meshEpoch;
  ++profileEpoch;
  ++probeEpoch;
  meshController?.abort();
  clearTimeout(loadTimer);
  dispose(detail);
  dispose(overview);
  detail = overview = scene = section = null;
  $('stationGuide').hidden = true;
  showProbe(null);
  drawChart();
  overlay.clearRect(0, 0, ink.width, ink.height);
  status('正在恢复源岩土和曲面约束…');
  try {
    const data = await json('/api/scene');
    if (epoch !== sceneEpoch) return;
    scene = data;
    $('formationSwap').hidden = !scene.formation;
    $('formationSwap').textContent = scene.formation?.after ? '同机位看改前床面' : '同机位看输土后床面';
    $('spillLevel').hidden = !Number.isFinite(scene.formation?.spill_m);
    $('identity').textContent = 'SEED ' + scene.seed + '   /   群 ' + scene.node + '   /   岛 ' + scene.island;
    $('station').replaceChildren(...scene.stations.map(s => option(s.name, s.id)), option('自选位置', 'custom'));
    $('stationKeys')
        .replaceChildren(...scene.stations.filter(s => ['corner', 'mantle', 'depression', 'rock', 'blind-cover', 'current-shore'].includes(s.id)).map(s => {
          const b = document.createElement('button');
          b.textContent = s.name;
          b.dataset.station = s.id;
          b.onclick = () => go(s, scene.formation && (scene.formation.after || mode === 'base') ? 'base' : 'trial');
          return b;
        }));
    $('level').value = scene.level ?? Number(scene.origin[1].toFixed(3));
    $('cut').checked = first && initial.has('level') && Number.isFinite(Number(initial.get('level')));
    if ($('cut').checked) $('level').value = initial.get('level');
    if (transfer) {
      $('cut').checked = transfer.cut;
      $('level').value = transfer.level;
    }
    $('levelNote').hidden = !$('cut').checked;
    const survey = scene.observations;
    $('surveyCheck').hidden = !Number.isInteger(survey?.improved);
    if (!$('surveyCheck').hidden)
      $('surveyCheck').textContent = fmt(survey.held_out, 0) + ' 条留出边的中点平均误差从 ' +
          fmt(survey.reference_mae_m * 100, 2) + ' cm 变为 ' + fmt(survey.trial_mae_m * 100, 2) +
          ' cm。以 1 mm 为界，' + fmt(survey.improved, 0) + ' 条更准，' + fmt(survey.worsened, 0) + ' 条变差。';
    $('markedRow').hidden = !scene.benchmark;
    $('marked').checked = false;
    $('sourceInfo').textContent = scene.format + ' · ' + fmt(scene.bytes / 1e6, 2) + ' MB · ' +
        fmt(scene.counts[0], 0) + ' 个源点。候选在内存中按 ' + scene.algorithm + ' 重建。' +
        (survey ? '另有 ' + fmt(survey.bytes / 1e6, 2) + ' MB 复算观测。留出 ' + fmt(survey.held_out, 0) +
                 ' 条边，中点相对端点连线的平均绝对误差 ' + fmt(survey.reference_mae_m, 3) + ' → ' +
                 fmt(survey.trial_mae_m, 3) + ' m。' :
                  '此源包采用原测点坡向试验。');
    $('digest').textContent = 'SHA-256 ' + scene.sha256;
    const water = $('waterLink'),
          runs = {'terrain-sample-v6': 'seed42-terrain-v6', 'terrain-sample-v5': 'seed42-terrain-v5', 'terrain-sample-v4': 'seed42-terrain-v4', 'terrain-sample-v3': 'seed42-terrain-v3', 'terrain-sample': 'seed42-terrain'};
    water.hidden = !runs[scene.source] || scene.node !== 6068 || scene.island !== 1;
    if (!water.hidden)
      water.href = (scene.source === 'terrain-sample-v6' ? 'http://127.0.0.1:8655' : scene.source === 'terrain-sample-v5' ? 'http://127.0.0.1:8652' : scene.source === 'terrain-sample-v4' ? 'http://127.0.0.1:8651' : 'http://127.0.0.1:8647') + '/water.html?' + new URLSearchParams({
                     run: runs[scene.source],
                     node: scene.node,
                     island: scene.island,
                     day: 85,
                     seconds: 27000,
                     station: 4
                   });
    const response = await fetch('/api/mesh?' + args({mode: 'overview'}));
    if (!response.ok) throw Error((await response.json()).error);
    const buffer = await response.arrayBuffer();
    if (epoch !== sceneEpoch) return;
    overview = meshPacket(buffer);
    cw = canvas.clientWidth;
    ch = canvas.clientHeight;
    let selected = first ? scene.stations.find(s => s.id === initial.get('station')) : null;
    if (first && initial.get('station') === 'custom' && initial.has('x') && initial.has('z') &&
        [initial.get('x'), initial.get('z')].every(v => Number.isFinite(Number(v))))
      selected =
          customSpot(Number(initial.get('x')), Number(initial.get('z')), Number(initial.get('span')) || 220);
    if (first && !initial.has('station') && scene.formation?.after)
      selected = scene.stations.find(s => s.id === 'corner');
    selected = selected || scene.stations[0];
    if (transfer) selected = scene.stations.find(s => s.id === transfer.station.id &&
      s.x === transfer.station.x && s.z === transfer.station.z) ||
      {...transfer.station, id: 'custom', name: '原位对照'};
    let requested = first ? initial.get('mode') : null;
    if (!['base', 'trial', 'delta'].includes(requested)) requested = transfer || scene.formation?.after || selected.id === 'island' ? 'base' : 'trial';
    const saved = transfer ? [...sub(transfer.world,scene.origin), ...transfer.angles] :
        first && initial.has('camera') ? initial.get('camera').split(',').map(Number) : [];
    if (first && initial.has('color') && ['0', '1', '2'].includes(initial.get('color')))
      $('color').value = initial.get('color');
    if (first && initial.has('wire')) $('wire').checked = initial.get('wire') === '1';
    if (first && initial.has('contour')) $('contour').checked = initial.get('contour') === '1';
    if (first && ['auto', '1', '5', '20', '100'].includes(initial.get('step')))
      $('interval').value = initial.get('step');
    go(selected, requested, saved.length === 6 && saved.every(Number.isFinite) ? saved : null);
    if (first && initial.has('marked')) $('marked').checked = initial.get('marked') === '1' && !!scene.benchmark;
    if (first && initial.get('profile') === 'delta') {
      profileDiff = true;
      $('chartMode').textContent = '看高程';
      $('chartMode').setAttribute('aria-pressed', 'true');
    }
    if (first && initial.has('line'))
      loadSection(initial.get('line').split(';').map(p => p.split(',').map(Number)), true).catch(errorMessage);
    if (transfer?.line) loadSection(transfer.line, true).catch(errorMessage);
    if (transfer?.probe && (transfer.probe.x !== selected.x || transfer.probe.z !== selected.z)) {
      $('coordX').value=transfer.probe.x.toFixed(2);
      $('coordZ').value=transfer.probe.z.toFixed(2);
      loadProbe(transfer.probe.x,transfer.probe.z).catch(errorMessage);
    }
    if (!gl) status('当前浏览器未启用 WebGL 2，仍可使用坐标和剖面');
  } catch (e) {
    if (epoch === sceneEpoch) errorMessage(e);
  }
}
function customSpot(x, z, span) {
  return {
    id: 'custom',
    name: '坐标定位',
    x,
    z,
    span: clamp(span, 25, 1250),
    line: [[x - span * .28, z], [x + span * .28, z]]
  };
}
function changeGroup(want) {
  const data = datasets.find(x => x.id === $('source').value);
  const group = data.groups.find(x => x.node === Number($('group').value));
  $('island').replaceChildren(...group.islands.map(v => {
    const o = option('岛 ' + v.id + (v.ready ? '' : ' · 缺实体'), v.id);
    o.disabled = !v.ready;
    return o;
  }));
  const picked = group.islands.find(v => v.id === Number(want) && v.ready) || group.islands.find(v => v.ready);
  if (!picked) throw Error('该群缺少可读取的床面实体');
  $('island').value = String(picked.id);
}
function changeSource(group, island) {
  const data = datasets.find(x => x.id === $('source').value);
  const ready = g => g.islands.some(i => i.ready);
  $('group').replaceChildren(...data.groups.map(g => {
    const o = option(g.node, g.node);
    o.disabled = !ready(g);
    return o;
  }));
  const selected = data.groups.find(x => x.node === Number(group) && ready(x)) || data.groups.find(ready);
  if (!selected) throw Error('该源目录的床面实体尚未恢复');
  $('group').value = String(selected.node);
  changeGroup(island);
}
function select(first = false) {
  selection = {source: $('source').value, node: $('group').value, island: $('island').value};
  loadScene(first);
}
$('source').onchange = () => {
  try {
    changeSource($('group').value, $('island').value);
    select();
  } catch (e) {
    errorMessage(e);
  }
};
$('group').onchange = () => {
  try {
    changeGroup($('island').value);
    select();
  } catch (e) {
    errorMessage(e);
  }
};
$('island').onchange = () => select();
$('formationSwap').onclick = () => {
  if (!scene?.formation || !station) return;
  const transfer = {station, world: add(camera.target, scene.origin), angles: [camera.yaw, camera.pitch, camera.distance],
    level: $('level').value, cut: $('cut').checked, line: section?.custom ? section.line : null, probe};
  $('source').value = scene.formation.peer;
  changeSource(selection.node, selection.island);
  selection = {...selection, source: $('source').value};
  loadScene(false, transfer);
};
$('station').onchange = () => {
  const s = scene?.stations.find(x => x.id === $('station').value);
  if (s)
    go(s);
  else {
    showStationGuide('custom');
    $('coordX').focus();
  }
};
document.querySelectorAll('[data-mode]').forEach(b => b.onclick = () => {
  if (!scene) return;
  setMode(b.dataset.mode);
  syncURL();
});
$('locate').onsubmit = async e => {
  e.preventDefault();
  if (!scene) return;
  try {
    const x = Number($('coordX').value), z = Number($('coordZ').value);
    const p = await json('/api/probe', {x, z});
    if (!p.inside) {
      showProbe(p);
      status('此处没有岛面，请重新定位');
      return;
    }
    go(customSpot(x, z, 210), mode === 'base' ? 'trial' : mode);
  } catch (err) {
    errorMessage(err);
  }
};
$('fit').onclick = () => go(scene?.stations[0], 'base');
$('top').onclick = () => {
  camera.pitch = 1.565;
  requestDraw();
};
$('oblique').onclick = () => {
  camera.pitch = .52;
  requestDraw();
};
function zoom(f) {
  if (!scene) return;
  camera.view = '自由';
  camera.distance = clamp(
      camera.distance * f, 9,
      2 * Math.max(scene.bounds[3] - scene.bounds[0], scene.bounds[5] - scene.bounds[2]) / tan);
  requestDraw();
  later();
}
$('zoomIn').onclick = () => zoom(.66);
$('zoomOut').onclick = () => zoom(1.5);
for (const id of ['color', 'wire', 'contour', 'interval']) $(id).onchange = requestDraw;
$('marked').onchange = () => {
  updateChecks();
  requestDraw();
};
function updateLevel() {
  if (!scene) return;
  const level = $('level').valueAsNumber;
  if (!Number.isFinite(level)) {
    $('cut').checked = false;
  }
  $('levelNote').hidden = !$('cut').checked;
  if ($('cut').checked && camera.view === '全岛') {
    go(scene.stations.find(s => s.id === 'shore') || customSpot(scene.origin[0], scene.origin[2], 300),
       comparingBeds() ? 'base' : 'trial');
    return;
  }
  refreshPatch(true).catch(errorMessage);
  updateChecks();
  requestDraw();
  syncURL();
}
$('level').onchange = updateLevel;
$('cut').onchange = updateLevel;
$('spillLevel').onclick = () => {
  if (!Number.isFinite(scene?.formation?.spill_m)) return;
  $('cut').checked = true;
  $('level').value = String(scene.formation.spill_m);
  updateLevel();
};
$('outlet').onclick = async () => {
  const p = probe;
  if (!p?.inside) return;
  $('outlet').disabled = true;
  $('outletReading').textContent = '正在沿地面搜索最低通路…';
  try {
    const d = await json('/api/outlet', {x: p.x, z: p.z, span: 200});
    if (probe === p)
      $('outletReading').textContent = comparingBeds() ? '当前床面到 200 米调查窗边界，最低外排高程 ' +
          fmt(d.reference, 3) + ' m，需抬水 ' + fmt(d.reference_depth,3) + ' m。' : '到 200 米调查窗边界的最低外排高程 ' + fmt(d.reference, 3) + ' → ' +
          fmt(d.trial, 3) + ' m，需抬水 ' + fmt(d.reference_depth, 3) + ' → ' + fmt(d.trial_depth, 3) + ' m。';
  } catch (e) {
    if (probe === p) $('outletReading').textContent = e.message;
  } finally {
    if (probe === p) $('outlet').disabled = false;
  }
};
$('draw').onclick = () => {
  profileDraft = profileDraft ? null : [];
  $('draw').setAttribute('aria-pressed', String(!!profileDraft));
  $('stage').classList.toggle('picking', !!profileDraft);
  status(profileDraft ? '在地面选取剖面起点 A' : '');
  requestDraw();
};
$('chartMode').onclick = () => {
  profileDiff = !profileDiff;
  $('chartMode').textContent = profileDiff ? '看高程' : '看高差';
  $('chartMode').setAttribute('aria-pressed', String(profileDiff));
  drawChart();
};
chart.onpointermove = e => {
  if (!section) return;
  const pos = e.clientX - chart.getBoundingClientRect().left;
  const d = clamp((pos - 61) / (chart.clientWidth - 81), 0, 1) * section.distance.at(-1);
  hoverIndex = closest(section.distance, d);
  const v = plottedSamples()[hoverIndex];
  $('sectionReading').textContent =
      v ? fmt(section.distance[hoverIndex], 1) + ' m　Δ ' + signed(v[3] * 1000, 2) + ' mm' : '无地面';
  drawChart();
  requestDraw();
};
chart.onpointerleave = () => {
  hoverIndex = -1;
  $('sectionReading').textContent = '';
  drawChart();
  requestDraw();
};

// Pick the nearest displayed facet with the same camera and elevation mode.
function pick(px, py) {
  if (!basis || !scene) return null;
  const dir =
      add(mul(basis.back, -1),
          add(mul(basis.right, (px - cw * .5) * 2 * tan / ch), mul(basis.up, (ch * .5 - py) * 2 * tan / ch)));
  const [ox, oy, oz] = basis.eye, [dx, dy, dz] = dir;
  let nearest = Infinity, hit = null;
  for (const m of [detail, overview]) {
    if (!m) continue;
    const v = m.verts, idx = m.ids, candidate = mode !== 'base' ? 1 : 0;
    for (let t = 0; t < idx.length; t += 3) {
      const a = idx[t] * m.stride, b = idx[t + 1] * m.stride, c = idx[t + 2] * m.stride, ax = v[a], az = v[a + 1],
            ay = v[a + 2] + candidate * v[a + 3];
      const ux = v[b] - ax, uy = v[b + 2] + candidate * v[b + 3] - ay, uz = v[b + 1] - az, vx = v[c] - ax,
            vy = v[c + 2] + candidate * v[c + 3] - ay, vz = v[c + 1] - az;
      const hx = dy * vz - dz * vy, hy = dz * vx - dx * vz, hz = dx * vy - dy * vx,
            det = ux * hx + uy * hy + uz * hz;
      if (Math.abs(det) < 1e-10) continue;
      const sx = ox - ax, sy = oy - ay, sz = oz - az, u = (sx * hx + sy * hy + sz * hz) / det;
      if (u < 0 || u > 1) continue;
      const qx = sy * uz - sz * uy, qy = sz * ux - sx * uz, qz = sx * uy - sy * ux,
            beta = (dx * qx + dy * qy + dz * qz) / det;
      if (beta < 0 || u + beta > 1) continue;
      const d = (vx * qx + vy * qy + vz * qz) / det;
      if (d <= 0 || d >= nearest) continue;
      const x = ox + d * dx + scene.origin[0], z = oz + d * dz + scene.origin[2];
      if (detail) {
        const B = detail.meta.box, inside = x >= B[0] && x <= B[2] && z >= B[1] && z <= B[3];
        if (m.meta.overview === inside) continue;
      }
      nearest = d;
      hit = {x, z, h: oy + d * dy + scene.origin[1]};
    }
  }
  return hit;
}
const pointers = new Map();
let drag = null, pinched = false;
canvas.oncontextmenu = e => e.preventDefault();
// Windows 中键按下时即可启动网页自动滚动，单独处理 wheel 来不及。
function preventMiddleDefault(e) {
  if (e.button === 1) e.preventDefault();
}
stage.addEventListener('mousedown', preventMiddleDefault);
stage.addEventListener('auxclick', preventMiddleDefault);
stage.onpointerdown = e => {
  if (e.button > 2 || (e.target !== canvas && e.button !== 1)) return;
  if (e.button === 1) {
    e.preventDefault();
    canvas.focus({preventScroll: true});
  }
  canvas.setPointerCapture(e.pointerId);
  pointers.set(e.pointerId, [e.clientX, e.clientY]);
  if (pointers.size >= 2) {
    pinched = true;
    return;
  }
  pinched = false;
  drag = {pan: e.button === 2 || e.button === 1 || e.shiftKey, moved: 0};
  stage.classList.toggle('panning', drag.pan);
};
// 中键从地形图拖进侧栏时，部分浏览器会把后续事件发给侧栏。
window.addEventListener('pointermove', e => {
  if (!pointers.has(e.pointerId) || !scene) return;
  const old = pointers.get(e.pointerId), next = [e.clientX, e.clientY];
  pointers.set(e.pointerId, next);
  if (pointers.size === 2) {
    const other = [...pointers.entries()].find(([id]) => id !== e.pointerId)[1];
    zoom(
        Math.max(1, Math.hypot(old[0] - other[0], old[1] - other[1])) /
        Math.max(1, Math.hypot(next[0] - other[0], next[1] - other[1])));
    return;
  }
  if (!drag || pinched) return;
  let dx = e.clientX - old[0], dy = e.clientY - old[1];
  drag.moved += Math.hypot(dx, dy);
  if (drag.pan && basis) {
    const scale = 2 * tan * camera.distance / ch;
    camera.target[0] += (-dx * basis.right[0] + dy * basis.up[0]) * scale;
    camera.target[2] += (-dx * basis.right[2] + dy * basis.up[2]) * scale;
    camera.view = '自由';
    later();
  } else {
    camera.yaw -= dx * .007;
    camera.pitch = clamp(camera.pitch + dy * .006, .12, 1.568);
  }
  requestDraw();
});
window.addEventListener('pointerup', e => {
  if (!pointers.has(e.pointerId)) return;
  if (!pinched && drag && drag.moved < 4 && !drag.pan && scene) {
    const rect = canvas.getBoundingClientRect(), hit = pick(e.clientX - rect.left, e.clientY - rect.top);
    if (hit) {
      if (profileDraft) {
        profileDraft.push(hit);
        if (profileDraft.length === 2) {
          loadSection(profileDraft.map(p => [p.x, p.z]), true).catch(errorMessage);
          profileDraft = null;
          $('draw').setAttribute('aria-pressed', 'false');
          $('stage').classList.remove('picking');
          status('');
        } else
          status('再选取剖面终点 B');
        requestDraw();
      } else {
        loadProbe(hit.x, hit.z).catch(errorMessage);
        $('coordX').value = hit.x.toFixed(2);
        $('coordZ').value = hit.z.toFixed(2);
      }
    }
  }
  finishPointer(e);
});
function finishPointer(e) {
  if (pointers.delete(e.pointerId) && !pointers.size) clearDrag();
}
function clearDrag() {
  for (const id of pointers.keys()) {
    if (canvas.hasPointerCapture(id)) canvas.releasePointerCapture(id);
  }
  pointers.clear();
  drag = null;
  pinched = false;
  stage.classList.remove('panning');
}
window.addEventListener('pointercancel', finishPointer);
window.addEventListener('blur', clearDrag);
canvas.onlostpointercapture = finishPointer;
canvas.ondblclick = e => {
  if (profileDraft) return;
  const r = canvas.getBoundingClientRect(), p = pick(e.clientX - r.left, e.clientY - r.top);
  if (p) go(customSpot(p.x, p.z, Math.min(400, patchSpan() * .45)), 'trial');
};
stage.addEventListener('wheel', e => {
  e.preventDefault();
  zoom(Math.exp(clamp(e.deltaY, -180, 180) * .0025));
}, {passive: false});
canvas.onkeydown = e => {
  if (e.key === 'Escape' && profileDraft) {
    $('draw').click();
  } else if (e.key === '+' || e.key === '=')
    zoom(.75);
  else if (e.key === '-')
    zoom(1.33);
  else if (e.key === 'ArrowLeft')
    camera.yaw -= .12;
  else if (e.key === 'ArrowRight')
    camera.yaw += .12;
  else if (e.key === 'ArrowUp')
    camera.pitch = clamp(camera.pitch + .1, .12, 1.568);
  else if (e.key === 'ArrowDown')
    camera.pitch = clamp(camera.pitch - .1, .12, 1.568);
  else
    return;
  e.preventDefault();
  requestDraw();
};
new ResizeObserver(() => {
  if (camera.view === '全岛' && scene && overview) frameIsland(false);
  requestDraw();
  drawChart();
  if (detail) later();
}).observe($('stage'));
(async () => {
  try {
    setupGL();
  } catch (error) {
    console.error(error);
    gl = null;
  }
  const data = await (await fetch('/api/catalog')).json();
  $('shoreReview').hidden = !data.shore_review;
  if(data.channel_review){$('shoreReview').hidden=false;$('shoreReview').href='/channel.html';$('shoreReview').textContent='河槽跨日对比';}
  datasets = data.datasets;
  const usable = d => d.groups.some(g => g.islands.some(i => i.ready));
  $('source').replaceChildren(...datasets.map(d => {
    const o = option(d.name, d.id);
    o.disabled = !usable(d);
    return o;
  }));
  const source = initial.get('source') || data.default;
  const selected = datasets.find(d => d.id === source && usable(d)) || datasets.find(usable);
  if (!selected) throw Error('本机缺少可读取的真实床面，请核对 Git LFS 实体');
  $('source').value = selected.id;
  changeSource(initial.get('node') || 6068, initial.get('island') || 1);
  select(true);
})().catch(errorMessage);
