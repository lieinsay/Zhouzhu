'use strict';

const $ = id => document.getElementById(id);
const fmt = (x, n = 2) => Number(x).toLocaleString('zh-CN', { maximumFractionDigits: n });

let report = null;
let matCatalog = new Map();
let curSite = null;
let scale = 1;
let offset = [0, 0];
let mode = 'pan'; // 'pan' | 'slice' | 'probe'
let dragState = null;
let sliceLineWorld = null; // [x0, z0, x1, z1]
let probePointWorld = null; // [x, z]
let currentSectionData = null;
let decodedMatGrid = null;
let decodedSatGrid = null;
let photos = { old: null, new: null };
let loadSeq = 0;
const imgCache = new Map();

function rleDecode(rle, total) {
  const out = new Uint8Array(total);
  let pos = 0;
  for (let i = 0; i < rle.length; i += 2) {
    const val = rle[i], cnt = rle[i + 1];
    out.fill(val, pos, Math.min(total, pos + cnt));
    pos += cnt;
  }
  return out;
}

function loadImage(name) {
  const sha = report.assets[name] || '';
  const url = `/data/${name}?sha=${sha}`;
  if (!imgCache.has(url)) {
    imgCache.set(url, new Promise((resolve, reject) => {
      const img = new Image();
      img.onload = () => resolve(img);
      img.onerror = () => { imgCache.delete(url); reject(new Error(`图像载入失败: ${name}`)); };
      img.src = url;
    }));
  }
  return imgCache.get(url);
}

// 图像像素坐标 <-> 画布缩放后屏幕像素坐标
function imgToCanvas(pt) {
  return [
    (pt[0] - curSite.width / 2) * scale + curSite.width / 2 + offset[0],
    (pt[1] - curSite.height / 2) * scale + curSite.height / 2 + offset[1]
  ];
}
function canvasToImg(pt) {
  return [
    (pt[0] - offset[0] - curSite.width / 2) / scale + curSite.width / 2,
    (pt[1] - offset[1] - curSite.height / 2) / scale + curSite.height / 2
  ];
}

// 图像像素坐标 <-> 世界米制平面坐标 (x, z)
function imgToWorld(px, py) {
  const m = curSite.mapping;
  if (m.kind === 'ortho') {
    const du = (px - curSite.width / 2) / m.px_per_m;
    const dv = (py - curSite.height / 2) / m.px_per_m;
    return [
      m.center[0] + du * m.ux[0] + dv * m.uy[0],
      m.center[1] + du * m.ux[1] + dv * m.uy[1]
    ];
  }
  // 透视原机位：反投射线与基准高程平面求交
  const rx = m.rect[0] + (px / curSite.width) * (m.rect[2] - m.rect[0]);
  const ry = m.rect[1] + (py / curSite.height) * (m.rect[3] - m.rect[1]);
  const ndcX = (2 * rx / m.image_px[0] - 1) * m.aspect * m.tan_half_fov;
  const ndcY = (1 - 2 * ry / m.image_px[1]) * m.tan_half_fov;
  const dir = [
    m.right[0] * ndcX + m.up[0] * ndcY + m.forward[0],
    m.right[1] * ndcX + m.up[1] * ndcY + m.forward[1],
    m.right[2] * ndcX + m.up[2] * ndcY + m.forward[2]
  ];
  const t = Math.abs(dir[1]) > 1e-5 ? (m.datum_y - m.eye[1]) / dir[1] : 800;
  const dist = Math.max(50, Math.min(4000, t));
  return [m.eye[0] + dir[0] * dist, m.eye[2] + dir[2] * dist];
}

function worldToImg(wx, wz) {
  const m = curSite.mapping;
  if (m.kind === 'ortho') {
    const dx = wx - m.center[0], dz = wz - m.center[1];
    const du = dx * m.ux[0] + dz * m.ux[1];
    const dv = dx * m.uy[0] + dz * m.uy[1];
    return [curSite.width / 2 + du * m.px_per_m, curSite.height / 2 + dv * m.px_per_m];
  }
  const vx = wx - m.eye[0], vy = m.datum_y - m.eye[1], vz = wz - m.eye[2];
  const zc = vx * m.forward[0] + vy * m.forward[1] + vz * m.forward[2];
  if (zc <= 1) return [-999, -999];
  const xc = (vx * m.right[0] + vy * m.right[1] + vz * m.right[2]) / (zc * m.aspect * m.tan_half_fov);
  const yc = (vx * m.up[0] + vy * m.up[1] + vz * m.up[2]) / (zc * m.tan_half_fov);
  const rx = (xc + 1) * 0.5 * m.image_px[0];
  const ry = (1 - yc) * 0.5 * m.image_px[1];
  return [
    (rx - m.rect[0]) / (m.rect[2] - m.rect[0]) * curSite.width,
    (ry - m.rect[1]) / (m.rect[3] - m.rect[1]) * curSite.height
  ];
}

function drawCanvases() {
  if (!curSite) return;
  for (const side of ['old', 'new']) {
    const c = $(side === 'old' ? 'canvasOld' : 'canvasNew');
    const ctx = c.getContext('2d');
    c.width = curSite.width;
    c.height = curSite.height;
    ctx.fillStyle = '#dcd9c4';
    ctx.fillRect(0, 0, c.width, c.height);

    const [lx, ty] = imgToCanvas([0, 0]);
    if (photos[side]) {
      ctx.imageSmoothingEnabled = scale < 2.5;
      ctx.drawImage(photos[side], lx, ty, curSite.width * scale, curSite.height * scale);
    }

    // 在新方案画布上叠加河心线、地下溶洞/暗河走向与当前三维剖面切线
    if (side === 'new' && $('toggleUnder').checked && curSite.overlays) {
      for (const ov of curSite.overlays) {
        ctx.beginPath();
        if (ov.kind === 'karst') {
          ctx.strokeStyle = 'rgba(20, 225, 205, 0.9)';
          ctx.lineWidth = 2.4;
          ctx.setLineDash([6, 4]);
        } else if (ov.kind === 'vein') {
          ctx.strokeStyle = 'rgba(225, 125, 30, 0.85)';
          ctx.lineWidth = 2.0;
          ctx.setLineDash([3, 3]);
        } else if (ov.kind === 'pumice_void') {
          ctx.strokeStyle = 'rgba(165, 105, 189, 0.85)';
          ctx.lineWidth = 2.0;
          ctx.setLineDash([2, 3]);
        } else {
          ctx.strokeStyle = 'rgba(32, 96, 155, 0.55)';
          ctx.lineWidth = 1.3;
          ctx.setLineDash([]);
        }
        ov.pts.forEach((p, idx) => {
          const [sx, sy] = imgToCanvas(p);
          if (idx === 0) ctx.moveTo(sx, sy);
          else ctx.lineTo(sx, sy);
        });
        ctx.stroke();
        ctx.setLineDash([]);
      }
    }

    // 绘制当前三维地质切面线 A -> B
    if (sliceLineWorld) {
      const a = imgToCanvas(worldToImg(sliceLineWorld[0], sliceLineWorld[1]));
      const b = imgToCanvas(worldToImg(sliceLineWorld[2], sliceLineWorld[3]));
      ctx.save();
      ctx.strokeStyle = '#ff5722';
      ctx.lineWidth = 2.4;
      ctx.setLineDash([7, 4]);
      ctx.beginPath();
      ctx.moveTo(a[0], a[1]);
      ctx.lineTo(b[0], b[1]);
      ctx.stroke();
      ctx.setLineDash([]);
      for (const [pt, tag] of [[a, 'A'], [b, 'B']]) {
        ctx.fillStyle = '#ff5722';
        ctx.beginPath();
        ctx.arc(pt[0], pt[1], 5, 0, Math.PI * 2);
        ctx.fill();
        ctx.fillStyle = '#fff';
        ctx.font = 'bold 12px sans-serif';
        ctx.fillText(tag, pt[0] + 7, pt[1] + 4);
      }
      ctx.restore();
    }

    // 绘制钻孔探针落点
    if (probePointWorld && side === 'new') {
      const p = imgToCanvas(worldToImg(probePointWorld[0], probePointWorld[1]));
      ctx.save();
      ctx.strokeStyle = '#ffeb3b';
      ctx.lineWidth = 2.5;
      ctx.beginPath();
      ctx.arc(p[0], p[1], 7, 0, Math.PI * 2);
      ctx.stroke();
      ctx.strokeStyle = '#1b4332';
      ctx.lineWidth = 1.2;
      ctx.stroke();
      ctx.restore();
    }

    // 比例尺
    const desired = curSite.span_m / (6 * scale);
    const mag = 10 ** Math.floor(Math.log10(Math.max(1, desired)));
    const step = ([5, 2, 1].find(v => v * mag <= desired) || 1) * mag;
    const barW = (step / curSite.span_m) * c.width * scale;
    ctx.fillStyle = 'rgba(248,248,236,0.88)';
    ctx.fillRect(12, c.height - 36, Math.max(barW, 56) + 14, 26);
    ctx.fillStyle = '#1f3b30';
    ctx.font = '12px sans-serif';
    ctx.fillText(`${curSite.id === 'original' ? '约 ' : ''}${fmt(step, 0)} m`, 18, c.height - 20);
    ctx.fillRect(18, c.height - 15, barW, 3);
  }
}

function plotSurfaceCross() {
  const sec = curSite?.surface_section;
  const c = $('canvasSurfCross');
  const w = c.clientWidth || 460, h = 155, dpr = window.devicePixelRatio || 1;
  c.width = w * dpr; c.height = h * dpr;
  const ctx = c.getContext('2d');
  ctx.scale(dpr, dpr);
  ctx.clearRect(0, 0, w, h);
  if (!sec) return;

  const day = $('daySelect').value;
  const seriesList = [
    ['旧参考床面', sec.old_ground, '#a27045', [5, 3], 2.2],
    ['方案 A 连续床面', sec.new_ground, '#1c634a', [], 2.0],
    ['方案 A 下伏基岩', sec.new_rock, '#77838a', [2, 2], 1.3],
  ];
  if (sec.days && sec.days[day]) {
    seriesList.push(['旧水面', sec.days[day].old_water, '#81a9cf', [4, 2], 1.4]);
    seriesList.push(['新连续水面', sec.days[day].new_water, '#125d98', [], 2.0]);
  }
  const allVals = seriesList.flatMap(s => s[1] || []).filter(Number.isFinite);
  if (!allVals.length) return;
  const lo = Math.min(...allVals), hi = Math.max(...allVals);
  const X = x => 52 + ((x - sec.x[0]) / (sec.x[sec.x.length - 1] - sec.x[0] || 1)) * (w - 66);
  const Y = y => h - 22 - ((y - lo) / (hi - lo || 1)) * (h - 36);

  ctx.font = '11px sans-serif';
  ctx.strokeStyle = '#dce2d5';
  ctx.fillStyle = '#526358';
  for (const f of [0, 0.5, 1]) {
    const val = lo + (hi - lo) * f, py = Y(val);
    ctx.beginPath(); ctx.moveTo(48, py); ctx.lineTo(w - 10, py); ctx.stroke();
    ctx.fillText(fmt(val, 1), 4, py + 4);
  }
  for (const [, arr, col, dash, lw] of seriesList) {
    if (!arr) continue;
    ctx.strokeStyle = col;
    ctx.lineWidth = lw;
    ctx.setLineDash(dash);
    ctx.beginPath();
    let started = false;
    arr.forEach((v, i) => {
      if (v == null || !Number.isFinite(v)) { started = false; return; }
      if (!started) { ctx.moveTo(X(sec.x[i]), Y(v)); started = true; }
      else ctx.lineTo(X(sec.x[i]), Y(v));
    });
    ctx.stroke();
  }
  ctx.setLineDash([]);
  ctx.fillText(`${fmt(sec.x[0], 0)} m`, 50, h - 5);
  ctx.fillText(`${fmt(sec.x[sec.x.length - 1], 0)} m`, w - 52, h - 5);
}

async function fetchAndDraw3DSection(line) {
  if (!line) return;
  sliceLineWorld = line;
  drawCanvases();
  const day = $('daySelect').value || '85';
  const qs = new URLSearchParams({
    x0: line[0].toFixed(2), z0: line[1].toFixed(2),
    x1: line[2].toFixed(2), z1: line[3].toFixed(2),
    day, nx: '320', ny: '180'
  });
  try {
    const res = await fetch(`/api/section?${qs}`);
    if (!res.ok) throw new Error(await res.text());
    const sec = await res.json();
    currentSectionData = sec;
    decodedMatGrid = rleDecode(sec.mat_rle, sec.nx * sec.ny);
    decodedSatGrid = rleDecode(sec.sat_rle, sec.nx * sec.ny);
    $('secMeta').textContent = `水平跨度 ${fmt(sec.length_m, 0)} m · 高程 [${fmt(sec.y_min, 0)}, ${fmt(sec.y_max, 0)}] m · C++ 三维求值 ${fmt(sec.eval_ms, 2)} ms`;
    render3DSectionCanvas();
  } catch (e) {
    $('secMeta').textContent = `剖面求值提示：${e.message}`;
  }
}

function hexToRgb(hex) {
  const v = parseInt(hex.slice(1), 16);
  return [(v >> 16) & 255, (v >> 8) & 255, v & 255];
}

function render3DSectionCanvas() {
  const sec = currentSectionData;
  if (!sec || !decodedMatGrid) return;
  const c = $('canvasSection');
  const w = c.clientWidth || 760, h = 290, dpr = window.devicePixelRatio || 1;
  c.width = w * dpr; c.height = h * dpr;
  const ctx = c.getContext('2d');
  ctx.scale(dpr, dpr);
  ctx.clearRect(0, 0, w, h);

  const padL = 56, padR = 16, padT = 14, padB = 24;
  const plotW = w - padL - padR, plotH = h - padT - padB;

  // 先生成 nx * ny 离屏像素图一次性贴上，清晰呈现褶皱岩层、松土层、断层矿脉、溶洞大厅与浮石骨架
  const off = document.createElement('canvas');
  off.width = sec.nx; off.height = sec.ny;
  const octx = off.getContext('2d');
  const img = octx.createImageData(sec.nx, sec.ny);
  const palette = new Array(16);
  for (let k = 0; k < 16; k++) {
    const item = matCatalog.get(k);
    palette[k] = item ? hexToRgb(item.color) : [240, 240, 232];
  }
  for (let idx = 0; idx < decodedMatGrid.length; idx++) {
    const m = decodedMatGrid[idx];
    const sat = decodedSatGrid[idx];
    let [r, g, b] = palette[m] || [240, 240, 232];
    // 潜水面以下饱水岩土略带湿润深蓝调
    if (sat && m >= 1 && m <= 9) {
      r = Math.round(r * 0.88);
      g = Math.round(g * 0.92);
      b = Math.min(255, Math.round(b * 1.05 + 10));
    }
    const p = idx * 4;
    img.data[p] = r; img.data[p + 1] = g; img.data[p + 2] = b; img.data[p + 3] = 255;
  }
  octx.putImageData(img, 0, 0);
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(off, padL, padT, plotW, plotH);
  ctx.imageSmoothingEnabled = true;

  const X = i => padL + (i / Math.max(1, sec.nx - 1)) * plotW;
  const Y = y => padT + ((sec.y_max - y) / Math.max(1, sec.y_max - sec.y_min)) * plotH;

  // 叠加当刻地表河湖水体
  ctx.fillStyle = 'rgba(24, 116, 182, 0.85)';
  for (let i = 0; i + 1 < sec.nx; i++) {
    const wy = sec.surface_water_y[i];
    if (wy != null && wy > sec.ground_y[i]) {
      const x0 = X(i), x1 = X(i + 1);
      const yTop = Y(wy), yBot = Y(sec.ground_y[i]);
      ctx.fillRect(x0, yTop, Math.max(1.5, x1 - x0), Math.max(2, yBot - yTop));
    }
  }

  // 绘制连续潜水面（蓝色虚线）、松土-基岩分界面与地表轮廓线
  const drawCurve = (arr, color, lw, dash = []) => {
    ctx.strokeStyle = color; ctx.lineWidth = lw; ctx.setLineDash(dash);
    ctx.beginPath();
    arr.forEach((y, i) => { if (i === 0) ctx.moveTo(X(i), Y(y)); else ctx.lineTo(X(i), Y(y)); });
    ctx.stroke();
    ctx.setLineDash([]);
  };
  drawCurve(sec.water_table_y, '#0d6efd', 1.6, [5, 4]);
  drawCurve(sec.skel_top_y, 'rgba(95,78,62,0.55)', 1.1, [2, 3]);
  drawCurve(sec.ground_y, '#1b3a2e', 1.7);

  // 坐标轴刻度
  ctx.strokeStyle = '#9aa89b';
  ctx.strokeRect(padL, padT, plotW, plotH);
  ctx.fillStyle = '#3d5146';
  ctx.font = '11px sans-serif';
  for (const f of [0, 0.25, 0.5, 0.75, 1]) {
    const yVal = sec.y_max - f * (sec.y_max - sec.y_min);
    const py = padT + f * plotH;
    ctx.fillText(`${fmt(yVal, 0)}m`, 4, py + 4);
  }
  ctx.fillText('A (0 m)', padL, h - 6);
  ctx.fillText(`B (${fmt(sec.length_m, 0)} m)　[蓝虚线 = 连续潜水面]`, padL + plotW - 210, h - 6);
}

async function runTeleportProbe(wx, wz) {
  probePointWorld = [wx, wz];
  drawCanvases();
  const day = $('daySelect').value || '85';
  try {
    const res = await fetch(`/api/probe?x=${wx.toFixed(2)}&z=${wz.toFixed(2)}&day=${day}`);
    if (!res.ok) throw new Error(await res.text());
    const p = await res.json();
    $('probeSummary').innerHTML =
      `坐标 <strong>(${fmt(p.x, 1)}, ${fmt(p.z, 1)})</strong> → 空间块 <code>#${p.chunk[0]},${p.chunk[1]}</code> (256×256 m)<br>` +
      `现场建网耗时：<strong>${fmt(p.chunk_build_ms, 2)} ms</strong>（${p.chunk_vertices} 顶点 / ${p.chunk_triangles} 三角面 / 硬棱崖面 ${p.chunk_hard_faces} 个）<br>` +
      `地表 <strong>${fmt(p.ground_y, 2)} m</strong> · 覆土厚 <strong>${fmt(p.soil_thick_m, 2)} m</strong> · 潜水面埋深 <strong>${fmt(p.water_table_depth_m, 2)} m</strong> · 岛底 <strong>${fmt(p.bottom_y, 1)} m</strong>`;
    const ul = $('probeLayers');
    ul.replaceChildren(...p.layers.map(ly => {
      const li = document.createElement('li');
      const col = matCatalog.get(ly.mat)?.color || '#ccc';
      li.innerHTML =
        `<span><i style="display:inline-block;width:9px;height:9px;background:${col};margin-right:5px;border-radius:2px"></i>` +
        `<strong>${ly.name}</strong> (${fmt(ly.top_y, 1)} → ${fmt(ly.bot_y, 1)} m，厚 ${fmt(ly.thick_m, 1)} m)</span>` +
        `<span style="color:#5c6d62">${ly.mechanics.split('，')[0]}</span>`;
      return li;
    }));
  } catch (e) {
    $('probeSummary').textContent = `探针读取失败：${e.message}`;
  }
}

async function renderSite() {
  if (!report) return;
  const seq = ++loadSeq;
  curSite = report.sites.find(s => s.id === $('siteSelect').value) || report.sites[0];
  const layer = $('layerSelect').value;
  const day = $('daySelect').value;
  $('daySelect').disabled = (layer !== 'water');

  const keyOld = layer === 'water' ? curSite.dates[day]?.old : curSite.images[`old_${layer}`];
  const keyNew = layer === 'water' ? curSite.dates[day]?.new : curSite.images[`new_${layer}`];

  const edgeStep = curSite.edge_steps?.[day];
  let edgeText = '';
  if (layer === 'water' && edgeStep) {
    edgeText = ` | 当前画幅格边直线水台阶：旧 ${fmt(edgeStep.old, 1)} m → 新 ${fmt(edgeStep.new, 2)} m`;
  }
  $('siteNote').textContent = `${curSite.note}${edgeText}`;
  $('newCaption').textContent = `本窗 ${fmt(curSite.new_triangles, 0)} 个贴线三角面（硬棱崖面 ${fmt(curSite.hard_faces, 0)} 个）· 建网 ${fmt(curSite.build_ms, 2)} ms`;

  plotSurfaceCross();
  if (curSite.default_section) {
    fetchAndDraw3DSection(curSite.default_section);
  }

  try {
    const [imOld, imNew] = await Promise.all([loadImage(keyOld), loadImage(keyNew)]);
    if (seq !== loadSeq) return;
    photos = { old: imOld, new: imNew };
    drawCanvases();
  } catch (e) {
    if (seq === loadSeq) $('siteNote').textContent = e.message;
  }
}

function setMode(next) {
  mode = next;
  $('modePan').classList.toggle('active', mode === 'pan');
  $('modeSlice').classList.toggle('active', mode === 'slice');
  $('modeProbe').classList.toggle('active', mode === 'probe');
  for (const id of ['canvasOld', 'canvasNew']) {
    $(id).classList.toggle('crosshair', mode !== 'pan');
  }
}

function bindCanvasEvents() {
  for (const id of ['canvasOld', 'canvasNew']) {
    const c = $(id);
    const getPt = e => {
      const r = c.getBoundingClientRect();
      return [(e.clientX - r.left) / r.width * curSite.width, (e.clientY - r.top) / r.height * curSite.height];
    };

    c.addEventListener('pointerdown', e => {
      if (!curSite) return;
      // 鼠标中键（button === 1）始终执行平移！
      if (e.button === 1 || (e.button === 0 && mode === 'pan' && !e.shiftKey)) {
        e.preventDefault();
        dragState = { kind: 'pan', id: e.pointerId, start: getPt(e), origOffset: offset.slice() };
        c.setPointerCapture(e.pointerId);
        return;
      }
      if (e.button === 0 && (mode === 'slice' || e.shiftKey)) {
        e.preventDefault();
        const imgPt = canvasToImg(getPt(e));
        const w0 = imgToWorld(imgPt[0], imgPt[1]);
        dragState = { kind: 'slice', id: e.pointerId, w0 };
        sliceLineWorld = [w0[0], w0[1], w0[0], w0[1]];
        c.setPointerCapture(e.pointerId);
        drawCanvases();
        return;
      }
      if (e.button === 0 && mode === 'probe') {
        e.preventDefault();
        const imgPt = canvasToImg(getPt(e));
        const w0 = imgToWorld(imgPt[0], imgPt[1]);
        runTeleportProbe(w0[0], w0[1]);
      }
    });

    c.addEventListener('pointermove', e => {
      if (!dragState || dragState.id !== e.pointerId) return;
      const pt = getPt(e);
      if (dragState.kind === 'pan') {
        offset = [dragState.origOffset[0] + pt[0] - dragState.start[0], dragState.origOffset[1] + pt[1] - dragState.start[1]];
        drawCanvases();
      } else if (dragState.kind === 'slice') {
        const imgPt = canvasToImg(pt);
        const w1 = imgToWorld(imgPt[0], imgPt[1]);
        sliceLineWorld = [dragState.w0[0], dragState.w0[1], w1[0], w1[1]];
        drawCanvases();
      }
    });

    const endDrag = e => {
      if (!dragState || (e.pointerId != null && dragState.id !== e.pointerId)) return;
      if (dragState.kind === 'slice' && sliceLineWorld) {
        const len = Math.hypot(sliceLineWorld[2] - sliceLineWorld[0], sliceLineWorld[3] - sliceLineWorld[1]);
        if (len > 15) fetchAndDraw3DSection(sliceLineWorld);
      }
      dragState = null;
    };
    for (const ev of ['pointerup', 'pointercancel', 'lostpointercapture']) c.addEventListener(ev, endDrag);
    c.addEventListener('auxclick', e => e.preventDefault());

    c.addEventListener('wheel', e => {
      if (!curSite) return;
      e.preventDefault();
      const p = getPt(e);
      const next = Math.min(8, Math.max(1, scale * Math.exp(-e.deltaY * 0.0016)));
      offset = next === 1 ? [0, 0] : p.map((x, i) => {
        const mid = i ? curSite.height / 2 : curSite.width / 2;
        return x - mid - (x - mid - offset[i]) * (next / scale);
      });
      scale = next;
      drawCanvases();
    }, { passive: false });
  }

  // 三维地质剖面悬停读数
  const sc = $('canvasSection');
  sc.addEventListener('pointermove', e => {
    const sec = currentSectionData;
    if (!sec || !decodedMatGrid) return;
    const r = sc.getBoundingClientRect();
    const px = e.clientX - r.left, py = e.clientY - r.top;
    const padL = 56, padR = 16, padT = 14, padB = 24;
    const plotW = r.width - padL - padR, plotH = r.height - padT - padB;
    if (px < padL || px > padL + plotW || py < padT || py > padT + plotH) return;
    const ix = Math.min(sec.nx - 1, Math.max(0, Math.floor(((px - padL) / plotW) * sec.nx)));
    const iy = Math.min(sec.ny - 1, Math.max(0, Math.floor(((py - padT) / plotH) * sec.ny)));
    const dist = sec.dist_m[ix];
    const yElev = sec.y_max - (iy / Math.max(1, sec.ny - 1)) * (sec.y_max - sec.y_min);
    const depthBelowGround = sec.ground_y[ix] - yElev;
    const matId = decodedMatGrid[iy * sec.nx + ix];
    const sat = decodedSatGrid[iy * sec.nx + ix];
    const info = matCatalog.get(matId) || { name: '未知', mechanics: '' };
    const depthStr = depthBelowGround >= 0 ? `地下埋深 ${fmt(depthBelowGround, 1)} m` : `地表以上 ${fmt(-depthBelowGround, 1)} m`;
    $('secHover').textContent =
      `剖面位置 ${fmt(dist, 1)} m · 高程 ${fmt(yElev, 1)} m（${depthStr}） | 材料：【${info.name}】` +
      `${sat && matId > 0 ? ' [潜水面以下·见地下水]' : ''} | 挖掘性质：${info.mechanics}`;
  });
}

async function init() {
  bindCanvasEvents();
  $('modePan').onclick = () => setMode('pan');
  $('modeSlice').onclick = () => setMode('slice');
  $('modeProbe').onclick = () => setMode('probe');
  $('btnReset').onclick = () => { scale = 1; offset = [0, 0]; drawCanvases(); };
  $('toggleUnder').onchange = () => drawCanvases();
  $('siteSelect').onchange = () => { scale = 1; offset = [0, 0]; probePointWorld = null; renderSite(); };
  $('layerSelect').onchange = () => renderSite();
  $('daySelect').onchange = () => {
    renderSite();
    if (probePointWorld) runTeleportProbe(probePointWorld[0], probePointWorld[1]);
  };

  try {
    const [matRes, repRes] = await Promise.all([
      fetch('/api/materials', { cache: 'no-cache' }),
      fetch('/data/report.json', { cache: 'no-cache' })
    ]);
    const matJson = await matRes.json();
    report = await repRes.json();

    matJson.materials.forEach(m => matCatalog.set(m.id, m));
    $('geoLegend').replaceChildren(...matJson.materials.filter(m => m.id > 0).map(m => {
      const sp = document.createElement('span');
      sp.innerHTML = `<i style="--c:${m.color}"></i>${m.name}`;
      return sp;
    }));

    // 填充顶部四大核心指标卡片
    const b = report.benchmarks;
    $('mSize').textContent = `${fmt(b.old_package_mb, 2)} MB → ${fmt(b.new_zib_mb, 2)} MB`;
    $('mSizeSub').textContent = `体积缩小 ${fmt(b.size_reduction_x, 1)} 倍（省去 ${fmt(b.size_saved_pct, 1)}%，含全岛地下三维结构）`;
    $('mSpeed').textContent = `均值 ${fmt(b.chunk_mean_ms, 2)} ms（P95 ${fmt(b.chunk_p95_ms, 2)} ms）`;
    $('mSpeedSub').textContent = `整岛索引载入 ${fmt(b.deserialize_ms, 1)} ms · 全岛水位查算 ${fmt(b.water_solve_ms, 2)} ms`;

    const origSite = report.sites.find(s => s.id === 'original') || report.sites[0];
    const origStep85 = origSite.edge_steps?.['85'] || { old: 0, new: 0 };
    $('mEdge').textContent = `${fmt(origStep85.old, 1)} m → ${fmt(origStep85.new, 2)} m`;

    const d94 = report.deep_reach_days['94'];
    $('mDeep').textContent = `连贯 ${fmt(d94.channel_len_m, 1)} m · 最深 ${fmt(d94.peak_depth_m, 2)} m`;
    $('mDeepSub').textContent = `第 72 枯水日仍连贯 ${fmt(report.deep_reach_days['72'].channel_len_m, 1)} m（流量 ${fmt(report.deep_reach_days['72'].outflow_m3s * 1000, 0)} L/s）`;

    // 填充下拉框与跨日表格
    $('siteSelect').replaceChildren(...report.sites.map(s => new Option(s.label, s.id)));
    const dayLabels = { 72: '第 72 天（24日无雨枯水）', 74: '第 74 天（小雨恢复）', 79: '第 79 天（偏干平水）', 85: '第 85 天（开局 63mm 暴雨）', 94: '第 94 天（雨后退水归槽）' };
    $('daySelect').replaceChildren(...report.days.map(d => new Option(dayLabels[d] || `第 ${d} 天`, d)));
    $('daySelect').value = '85';

    const tbody = $('deepTable').querySelector('tbody');
    tbody.replaceChildren(...report.days.map(d => {
      const row = report.deep_reach_days[String(d)];
      const es = origSite.edge_steps?.[String(d)] || { old: 0, new: 0 };
      const tr = document.createElement('tr');
      tr.innerHTML =
        `<td><strong>${dayLabels[d] || '第 ' + d + ' 天'}</strong></td>` +
        `<td>${fmt(row.rain_mm, 1)} mm / ×${fmt(row.runoff_factor, 2)}</td>` +
        `<td>${fmt(row.island_outflow_m3s, 2)} m³/s</td>` +
        `<td><strong>${fmt(row.channel_len_m, 1)} m</strong></td>` +
        `<td>${fmt(row.mid_width_m, 1)} m</td>` +
        `<td><strong>${fmt(row.peak_depth_m, 2)} m</strong></td>` +
        `<td>${fmt(row.inflow_m3s, 3)} → ${fmt(row.outflow_m3s, 3)} m³/s</td>` +
        `<td>${fmt(es.old, 1)} m → <strong>${fmt(es.new, 2)} m</strong></td>`;
      return tr;
    }));

    renderSite();
    runTeleportProbe(23950, -32350);
  } catch (e) {
    $('siteNote').textContent = `初始化失败：${e.message}`;
  }
}

window.addEventListener('resize', () => {
  plotSurfaceCross();
  render3DSectionCanvas();
});

init();
