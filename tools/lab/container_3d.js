// 纯容器液态水独立调试台 · 3D 水体沙盘引擎（零外部依赖，纯水文容器/边界口径，严禁任何聚落/房屋/庄稼图形）
(function () {
  "use strict";

  function clamp(v, lo, hi) {
    return v < lo ? lo : (v > hi ? hi : v);
  }

  function lerp(a, b, t) {
    return a + (b - a) * t;
  }

  function fmtVolShort(v) {
    const av = Math.abs(v);
    if (av >= 1e8) return (v / 1e8).toFixed(2) + " 亿m³";
    if (av >= 1e4) return (v / 1e4).toFixed(1) + " 万m³";
    if (av >= 10) return Math.round(v).toLocaleString("en-US") + " m³";
    if (av >= 0.5) return v.toFixed(2) + " m³";
    if (av >= 1e-4) return (v * 1000).toFixed(1) + " L";
    return "0 m³";
  }

  const CAM_PRESETS = {
    "basin-net": [
      { id: "overview", label: "全景视角", yaw: -0.58, pitch: 0.46, zoom: 1.0, tx: 0, ty: 1.5, tz: 0.4 },
      { id: "boundary", label: "主挡水边界", yaw: -0.36, pitch: 0.42, zoom: 1.55, tx: -0.2, ty: 2.8, tz: 2.5 },
      { id: "lowland", label: "低洼盆地", yaw: -0.72, pitch: 0.44, zoom: 1.52, tx: 4.8, ty: 1.8, tz: 5.4 },
      { id: "cliff", label: "悬崖跌落口", yaw: -0.28, pitch: 0.30, zoom: 1.42, tx: -0.2, ty: -1.2, tz: 7.4 },
      { id: "top", label: "正俯视", yaw: 0.0, pitch: 1.18, zoom: 0.96, tx: 0, ty: 1.5, tz: 0.5 }
    ],
    "stacked-islands": [
      { id: "overview", label: "双岛全景", yaw: -0.56, pitch: 0.38, zoom: 0.96, tx: 0, ty: 0.8, tz: 0 },
      { id: "up_boundary", label: "上岛主边界", yaw: -0.42, pitch: 0.44, zoom: 1.48, tx: -2.8, ty: 5.8, tz: -1.5 },
      { id: "waterfall", label: "500m 跨岛瀑布", yaw: -0.35, pitch: 0.26, zoom: 1.32, tx: -0.2, ty: 1.2, tz: 0.6 },
      { id: "low_basin", label: "下岛低洼盆地", yaw: -0.68, pitch: 0.45, zoom: 1.48, tx: 4.2, ty: -3.2, tz: 3.4 },
      { id: "top", label: "正俯视", yaw: 0.0, pitch: 1.15, zoom: 0.94, tx: 0, ty: 0.8, tz: 0 }
    ],
    "pump-loop": [
      { id: "overview", label: "全景视角", yaw: -0.52, pitch: 0.38, zoom: 1.08, tx: 0, ty: 1.6, tz: 0 },
      { id: "wheel", label: "高塔与水车", yaw: -0.32, pitch: 0.32, zoom: 1.48, tx: -1.6, ty: 2.6, tz: 0 },
      { id: "pool", label: "低位承接池", yaw: -0.68, pitch: 0.44, zoom: 1.42, tx: 2.8, ty: 0.6, tz: 0.4 },
      { id: "top", label: "正俯视", yaw: 0.0, pitch: 1.16, zoom: 1.0, tx: 0, ty: 1.4, tz: 0 }
    ]
  };

  class Container3DView {
    constructor(canvas, onSelect) {
      this.canvas = canvas;
      this.ctx = canvas.getContext("2d");
      this.onSelect = onSelect;
      this.scene = null;
      this.selection = { type: "container", idx: 7 };
      this.hover = null;
      this.showLabels = true;
      this.activeCamId = "overview";

      this.cam = { yaw: -0.58, pitch: 0.46, zoom: 1.0, tx: 0, ty: 1.5, tz: 0.4, panX: 0, panY: 0 };
      this.camGoal = Object.assign({}, this.cam);
      this.drag = null;
      this.pickZones = [];
      this.wheelAngle = 0;
      this.wavePhase = 0;
      this.lastTick = performance.now();
      this.visible = true;

      this._bindEvents();
      this._loop = this._loop.bind(this);
      requestAnimationFrame(this._loop);
    }

    setVisible(vis) {
      this.visible = vis;
      if (vis) this.render();
    }

    setScene(scene) {
      const prevPreset = this.scene && this.scene.preset ? this.scene.preset.id : null;
      this.scene = scene;
      const curPreset = scene && scene.preset ? scene.preset.id : null;
      if (curPreset && curPreset !== prevPreset) {
        this.applyCameraPreset("overview", true);
      }
      this.render();
    }

    setSelection(sel) {
      this.selection = sel;
      this.render();
    }

    toggleLabels() {
      this.showLabels = !this.showLabels;
      this.render();
      return this.showLabels;
    }

    getCameraPresets() {
      const pid = this.scene && this.scene.preset ? this.scene.preset.id : "basin-net-stub";
      if (pid === "stacked-islands") return CAM_PRESETS["stacked-islands"];
      if (pid === "pump-loop") return CAM_PRESETS["pump-loop"];
      return CAM_PRESETS["basin-net"];
    }

    applyCameraPreset(camId, instant) {
      const list = this.getCameraPresets();
      const found = list.find((c) => c.id === camId) || list[0];
      if (!found) return;
      this.activeCamId = found.id;
      this.camGoal = {
        yaw: found.yaw,
        pitch: found.pitch,
        zoom: found.zoom,
        tx: found.tx,
        ty: found.ty,
        tz: found.tz,
        panX: 0,
        panY: 0
      };
      if (instant) {
        this.cam = Object.assign({}, this.camGoal);
      }
    }

    focusSelected() {
      if (!this.scene || !this.selection) return;
      const pid = this.scene.preset.id;
      if (pid === "basin-net-stub" || pid === "basin-net-rigid") {
        if (this.selection.type === "container" && this.selection.idx === 14) {
          this.applyCameraPreset("lowland", false);
        } else if (this.selection.type === "door" && (this.selection.idx === 7 || this.selection.idx === 13)) {
          this.applyCameraPreset("boundary", false);
        } else if (this.selection.type === "door" && this.selection.idx === 16) {
          this.applyCameraPreset("cliff", false);
        } else {
          this.applyCameraPreset("overview", false);
        }
      } else if (pid === "stacked-islands") {
        if (this.selection.type === "container" && this.selection.idx === 6) {
          this.applyCameraPreset("low_basin", false);
        } else if (this.selection.type === "door" && this.selection.idx === 4) {
          this.applyCameraPreset("waterfall", false);
        } else if ((this.selection.type === "container" && this.selection.idx <= 2) ||
                   (this.selection.type === "door" && this.selection.idx === 1)) {
          this.applyCameraPreset("up_boundary", false);
        } else {
          this.applyCameraPreset("overview", false);
        }
      } else {
        this.applyCameraPreset("overview", false);
      }
    }

    _bindEvents() {
      const c = this.canvas;
      c.addEventListener("contextmenu", (e) => e.preventDefault());

      c.addEventListener("mousedown", (e) => {
        this.drag = {
          btn: e.button,
          shift: e.shiftKey,
          sx: e.clientX,
          sy: e.clientY,
          lx: e.clientX,
          ly: e.clientY,
          moved: false
        };
      });

      window.addEventListener("mousemove", (e) => {
        if (!this.visible) return;
        const rect = c.getBoundingClientRect();
        const mx = e.clientX - rect.left;
        const my = e.clientY - rect.top;

        if (this.drag) {
          const dx = e.clientX - this.drag.lx;
          const dy = e.clientY - this.drag.ly;
          if (Math.hypot(e.clientX - this.drag.sx, e.clientY - this.drag.sy) > 4) {
            this.drag.moved = true;
          }
          this.drag.lx = e.clientX;
          this.drag.ly = e.clientY;
          if (this.drag.btn === 2 || this.drag.shift) {
            this.camGoal.panX += dx;
            this.camGoal.panY += dy;
            this.cam.panX = this.camGoal.panX;
            this.cam.panY = this.camGoal.panY;
          } else if (this.drag.btn === 0) {
            this.camGoal.yaw += dx * 0.0068;
            this.camGoal.pitch = clamp(this.camGoal.pitch + dy * 0.0055, 0.14, 1.32);
            this.cam.yaw = this.camGoal.yaw;
            this.cam.pitch = this.camGoal.pitch;
            this.activeCamId = "";
          }
          return;
        }

        const hit = this._hitTest(mx, my);
        const changed = JSON.stringify(hit) !== JSON.stringify(this.hover);
        this.hover = hit;
        c.classList.toggle("cursor-pointer", Boolean(hit));
        if (changed) this.render();
      });

      window.addEventListener("mouseup", (e) => {
        if (!this.drag) return;
        const wasMoved = this.drag.moved;
        const btn = this.drag.btn;
        this.drag = null;
        if (!wasMoved && btn === 0 && this.visible) {
          const rect = c.getBoundingClientRect();
          const hit = this._hitTest(e.clientX - rect.left, e.clientY - rect.top);
          if (hit && this.onSelect) {
            this.onSelect(hit);
          }
        }
      });

      c.addEventListener("wheel", (e) => {
        e.preventDefault();
        const factor = e.deltaY < 0 ? 1.09 : 0.915;
        this.camGoal.zoom = clamp(this.camGoal.zoom * factor, 0.55, 2.5);
      }, { passive: false });
    }

    _hitTest(mx, my) {
      // 优先检测顶层浮标矩形，再按从近到远检测 3D 多边形
      for (let i = this.pickZones.length - 1; i >= 0; i--) {
        const z = this.pickZones[i];
        if (z.kind === "rect") {
          if (mx >= z.x && mx <= z.x + z.w && my >= z.y && my <= z.y + z.h) {
            return z.target;
          }
        } else if (z.kind === "poly") {
          if (this._pointInPoly(mx, my, z.pts)) {
            return z.target;
          }
        }
      }
      return null;
    }

    _pointInPoly(x, y, pts) {
      let inside = false;
      for (let i = 0, j = pts.length - 1; i < pts.length; j = i++) {
        const xi = pts[i].x, yi = pts[i].y;
        const xj = pts[j].x, yj = pts[j].y;
        const intersect = ((yi > y) !== (yj > y)) &&
          (x < ((xj - xi) * (y - yi)) / (yj - yi + 1e-12) + xi);
        if (intersect) inside = !inside;
      }
      return inside;
    }

    _loop(now) {
      const dt = Math.min(0.08, (now - this.lastTick) / 1000);
      this.lastTick = now;

      let moving = false;
      for (const k of ["yaw", "pitch", "zoom", "tx", "ty", "tz", "panX", "panY"]) {
        const d = this.camGoal[k] - this.cam[k];
        if (Math.abs(d) > 1e-4) {
          this.cam[k] += d * Math.min(1, dt * 11);
          moving = true;
        } else {
          this.cam[k] = this.camGoal[k];
        }
      }

      this.wavePhase += dt * 1.9;

      // 动态旋转水车或雨丝动画时保持轻量帧刷新
      let animating = moving;
      if (this.scene) {
        if (this.scene.weather && this.scene.weather.rain_mm_hr >= 1.5) animating = true;
        if (this.scene.preset.id === "pump-loop" && this.scene.doors[0] && this.scene.doors[0].flow_m3s > 1e-4) {
          this.wheelAngle += dt * (1.2 + Math.min(6.0, this.scene.doors[0].flow_m3s * 4.5));
          animating = true;
        }
        // 有活跃悬崖瀑布时驱动水纹流动
        for (const d of this.scene.doors) {
          if ((d.feeds_waterfall && (d.waterfall_inflight_m3 > 0.02 || d.flow_m3s > 0.02)) ||
              (this.scene.preset.id === "stacked-islands" && d.idx === 4 && d.flow_m3s > 0.05)) {
            animating = true;
            break;
          }
        }
      }

      if (this.visible && animating) {
        this.render();
      }
      requestAnimationFrame(this._loop);
    }

    _isSelected(target) {
      return Boolean(target && this.selection &&
        this.selection.type === target.type && this.selection.idx === target.idx);
    }

    _isHovered(target) {
      return Boolean(target && this.hover &&
        this.hover.type === target.type && this.hover.idx === target.idx);
    }

    render() {
      if (!this.visible) return;
      const canvas = this.canvas;
      const W = canvas.clientWidth;
      const H = canvas.clientHeight;
      if (W <= 0 || H <= 0) return;

      const dpr = Math.min(window.devicePixelRatio || 1, 2);
      if (canvas.width !== Math.round(W * dpr) || canvas.height !== Math.round(H * dpr)) {
        canvas.width = Math.round(W * dpr);
        canvas.height = Math.round(H * dpr);
      }

      const ctx = this.ctx;
      ctx.save();
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      this.pickZones = [];

      this._drawSkyAndWeather(ctx, W, H);

      if (!this.scene) {
        ctx.restore();
        return;
      }

      const cam = this.cam;
      const cy = Math.cos(cam.yaw), sy = Math.sin(cam.yaw);
      const cp = Math.cos(cam.pitch), sp = Math.sin(cam.pitch);
      const fovDist = 48.0;
      const baseScale = Math.min(W, H) * 0.0315 * cam.zoom;
      const ox = W * 0.495 + cam.panX;
      const oy = H * 0.50 + cam.panY;

      const proj = (x, y, z) => {
        const dx = x - cam.tx;
        const dy = y - cam.ty;
        const dz = z - cam.tz;
        const x1 = dx * cy - dz * sy;
        const z1 = dx * sy + dz * cy;
        const y2 = dy * cp - z1 * sp;
        const z2 = dy * sp + z1 * cp;
        const persp = fovDist / Math.max(6.0, fovDist - z2);
        return {
          x: ox + x1 * baseScale * persp,
          y: oy - y2 * baseScale * persp,
          x1, y2, z2, persp
        };
      };

      const faceVisible = (nx, ny, nz, mx, my, mz) => {
        const dx = mx - cam.tx, dy = my - cam.ty, dz = mz - cam.tz;
        const mx1 = dx * cy - dz * sy;
        const mz1 = dx * sy + dz * cy;
        const my2 = dy * cp - mz1 * sp;
        const mz2 = dy * sp + mz1 * cp;

        const nx1 = nx * cy - nz * sy;
        const nz1 = nx * sy + nz * cy;
        const ny2 = ny * cp - nz1 * sp;
        const nz2 = ny * sp + nz1 * cp;

        return (nx1 * (-mx1) + ny2 * (-my2) + nz2 * (fovDist - mz2)) > 0;
      };

      // 云海底影
      const sh = proj(0, -10.5, 0.5);
      ctx.save();
      ctx.translate(sh.x, sh.y + 18);
      ctx.scale(1, 0.35);
      const shR = 235 * cam.zoom;
      const shg = ctx.createRadialGradient(0, 0, 18, 0, 0, shR);
      shg.addColorStop(0, "rgba(64, 112, 138, 0.19)");
      shg.addColorStop(1, "rgba(64, 112, 138, 0)");
      ctx.fillStyle = shg;
      ctx.beginPath();
      ctx.arc(0, 0, shR, 0, Math.PI * 2);
      ctx.fill();
      ctx.restore();

      const polys = [];
      const arrows = [];
      const tags = [];

      const addPoly = (pts3, fill, stroke, lw, layerBias, pickTarget) => {
        const p = pts3.map((pt) => proj(pt[0], pt[1], pt[2]));
        let sx1 = 0, sy2 = 0, sz2 = 0;
        for (const q of p) {
          sx1 += q.x1; sy2 += q.y2; sz2 += q.z2;
        }
        const inv = 1 / p.length;
        sx1 *= inv; sy2 *= inv; sz2 *= inv;
        const dzCam = fovDist - sz2;
        const dist = Math.sqrt(sx1 * sx1 + sy2 * sy2 + dzCam * dzCam);
        polys.push({
          p, fill, stroke, lw: lw || 0.85,
          sortKey: -dist + (layerBias || 0),
          pickTarget: pickTarget || null
        });
      };

      const addBox = (x0, z0, x1, z1, y0, y1, colors, layerBias, pickTarget) => {
        if (y1 <= y0 + 0.008) return;
        const sel = this._isSelected(pickTarget);
        const hov = this._isHovered(pickTarget);
        const topStroke = sel ? "#e08a14" : (hov ? "#0ea5c0" : (colors.stroke || "rgba(255,255,255,.24)"));
        const sideStroke = sel ? "rgba(224,138,20,.65)" : (colors.sideStroke || "rgba(28,55,70,.16)");
        const topLw = sel ? 2.1 : (hov ? 1.5 : 0.95);
        const cxm = 0.5 * (x0 + x1);
        const cym = 0.5 * (y0 + y1);
        const czm = 0.5 * (z0 + z1);
        const bias = layerBias || 0;

        if (faceVisible(0, 1, 0, cxm, y1, czm)) {
          addPoly([[x0, y1, z0], [x1, y1, z0], [x1, y1, z1], [x0, y1, z1]],
            colors.top, topStroke, topLw, bias + 0.03, pickTarget);
        }
        if (faceVisible(0, -1, 0, cxm, y0, czm) && colors.bottom) {
          addPoly([[x0, y0, z1], [x1, y0, z1], [x1, y0, z0], [x0, y0, z0]],
            colors.bottom, sideStroke, 0.65, bias - 0.03, pickTarget);
        }
        if (faceVisible(0, 0, 1, cxm, cym, z1)) {
          addPoly([[x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1]],
            colors.front || colors.right, sideStroke, 0.75, bias, pickTarget);
        }
        if (faceVisible(0, 0, -1, cxm, cym, z0)) {
          addPoly([[x1, y0, z0], [x0, y0, z0], [x0, y1, z0], [x1, y1, z0]],
            colors.back || colors.right, sideStroke, 0.75, bias, pickTarget);
        }
        if (faceVisible(1, 0, 0, x1, cym, czm)) {
          addPoly([[x1, y0, z1], [x1, y0, z0], [x1, y1, z0], [x1, y1, z1]],
            colors.left, sideStroke, 0.75, bias, pickTarget);
        }
        if (faceVisible(-1, 0, 0, x0, cym, czm)) {
          addPoly([[x0, y0, z0], [x0, y0, z1], [x0, y1, z1], [x0, y1, z0]],
            colors.leftAlt || colors.left, sideStroke, 0.75, bias, pickTarget);
        }
      };

      const pid = this.scene.preset.id;
      if (pid === "stacked-islands") {
        this._buildStackedIslands(addBox, addPoly, arrows, tags);
      } else if (pid === "pump-loop") {
        this._buildPumpLoop(addBox, addPoly, arrows, tags);
      } else {
        this._buildBasinNet(addBox, addPoly, arrows, tags);
      }

      polys.sort((a, b) => a.sortKey - b.sortKey);
      for (const poly of polys) {
        ctx.beginPath();
        ctx.moveTo(poly.p[0].x, poly.p[0].y);
        for (let i = 1; i < poly.p.length; i++) ctx.lineTo(poly.p[i].x, poly.p[i].y);
        ctx.closePath();
        ctx.fillStyle = poly.fill;
        ctx.fill();
        if (poly.stroke) {
          ctx.strokeStyle = poly.stroke;
          ctx.lineWidth = poly.lw;
          ctx.stroke();
        }
        if (poly.pickTarget) {
          this.pickZones.push({
            kind: "poly",
            pts: poly.p.map((q) => ({ x: q.x, y: q.y })),
            target: poly.pickTarget
          });
        }
      }

      // 瀑布底部水雾光晕
      this._drawWaterfallMists(ctx, proj);

      // 流向箭头
      for (const ar of arrows) {
        this._drawFlowArrow(ctx, proj, ar);
      }

      // 防重叠引线浮标
      if (this.showLabels) {
        this._drawLabels(ctx, proj, tags, W, H);
      }

      ctx.restore();
    }

    _drawSkyAndWeather(ctx, W, H) {
      const w = this.scene ? this.scene.weather : null;
      const rain = w ? w.rain_mm_hr : 0;
      const evap = w ? w.evap_mm_day : 3;
      const mode = w ? w.mode : "natural";

      const isStorm = mode === "storm_24h" || rain >= 14.0;
      const isDrought = !isStorm && (mode === "drought_30d" || (rain < 0.08 && evap >= 7.5));

      const bg = ctx.createLinearGradient(0, 0, 0, H);
      if (isStorm) {
        bg.addColorStop(0, "#9abccf");
        bg.addColorStop(0.45, "#c2dae7");
        bg.addColorStop(0.80, "#dcebf2");
        bg.addColorStop(1, "#bdd3e0");
      } else if (isDrought) {
        bg.addColorStop(0, "#c8dfea");
        bg.addColorStop(0.42, "#e8eff0");
        bg.addColorStop(0.78, "#f5f4ec");
        bg.addColorStop(1, "#e2e7e5");
      } else {
        bg.addColorStop(0, "#b8dced");
        bg.addColorStop(0.42, "#d8ecf5");
        bg.addColorStop(0.78, "#eaf5f9");
        bg.addColorStop(1, "#cfe5ef");
      }
      ctx.fillStyle = bg;
      ctx.fillRect(0, 0, W, H);

      const sun = ctx.createRadialGradient(W * 0.24, H * 0.16, 18, W * 0.24, H * 0.16, W * 0.45);
      if (isStorm) {
        sun.addColorStop(0, "rgba(225, 240, 248, 0.36)");
        sun.addColorStop(1, "rgba(210, 230, 240, 0)");
      } else if (isDrought) {
        sun.addColorStop(0, "rgba(255, 246, 218, 0.85)");
        sun.addColorStop(0.55, "rgba(252, 242, 220, 0.32)");
        sun.addColorStop(1, "rgba(252, 242, 220, 0)");
      } else {
        sun.addColorStop(0, "rgba(255, 253, 245, 0.74)");
        sun.addColorStop(0.55, "rgba(232, 247, 255, 0.26)");
        sun.addColorStop(1, "rgba(232, 247, 255, 0)");
      }
      ctx.fillStyle = sun;
      ctx.fillRect(0, 0, W, H);

      const cloudTint = isStorm ? "234, 243, 248" : "255, 255, 255";
      const drawCloud = (cx, cy, rx, ry, alpha) => {
        const g = ctx.createRadialGradient(cx, cy, rx * 0.08, cx, cy, rx);
        g.addColorStop(0, `rgba(${cloudTint}, ${alpha})`);
        g.addColorStop(0.6, `rgba(240, 249, 253, ${alpha * 0.55})`);
        g.addColorStop(1, "rgba(240, 249, 253, 0)");
        ctx.save();
        ctx.translate(cx, cy);
        ctx.scale(1, ry / rx);
        ctx.fillStyle = g;
        ctx.beginPath();
        ctx.arc(0, 0, rx, 0, Math.PI * 2);
        ctx.fill();
        ctx.restore();
      };

      drawCloud(W * 0.17, H * 0.28, 215, 56, isStorm ? 0.68 : 0.54);
      drawCloud(W * 0.80, H * 0.27, 240, 60, isStorm ? 0.70 : 0.56);
      drawCloud(W * 0.22, H * 0.74, 280, 68, 0.74);
      drawCloud(W * 0.76, H * 0.72, 290, 72, 0.74);
      drawCloud(W * 0.50, H * 0.81, 385, 84, 0.84);

      if (rain >= 0.8) {
        const count = Math.min(110, Math.round(24 + rain * 1.25));
        const phase = (this.wavePhase * 190) % H;
        ctx.save();
        ctx.strokeStyle = isStorm ? "rgba(64, 130, 162, 0.25)" : "rgba(82, 148, 178, 0.16)";
        ctx.lineWidth = isStorm ? 1.25 : 1.0;
        let seed = 4242;
        const rnd = () => (seed = Math.imul(seed, 16807) >>> 0, seed / 4294967296);
        for (let i = 0; i < count; i++) {
          const baseX = rnd() * (W + 120);
          const baseY = rnd() * H;
          const ry = (baseY + phase * (0.7 + rnd() * 0.5)) % (H * 0.88);
          const rx = baseX - ry * 0.22;
          const len = 16 + rnd() * (isStorm ? 26 : 18);
          ctx.beginPath();
          ctx.moveTo(rx, ry);
          ctx.lineTo(rx - len * 0.25, ry + len);
          ctx.stroke();
        }
        ctx.restore();
      }
    }

    _drawRockUnderside(addPoly, rim, tip, layerBias) {
      const rockShades = ["#8c8578", "#79746a", "#9c9486", "#6c6962", "#847e73", "#948c7e"];
      const rockDeep = ["#6f6a61", "#615e57", "#7c766b", "#595751", "#68645c", "#746e64"];
      const midY = (rim[0][1] + tip[1]) * 0.48;
      for (let i = 0; i < rim.length; i++) {
        const a = rim[i];
        const b = rim[(i + 1) % rim.length];
        const mid = [
          lerp((a[0] + b[0]) * 0.5, tip[0], 0.42),
          midY,
          lerp((a[2] + b[2]) * 0.5, tip[2], 0.42)
        ];
        addPoly([a, b, mid], rockShades[i % rockShades.length], "rgba(255,255,255,.14)", 0.7, layerBias);
        addPoly([a, mid, tip], rockDeep[i % rockDeep.length], "rgba(45,55,65,.12)", 0.6, layerBias - 0.1);
        addPoly([mid, b, tip], rockDeep[(i + 2) % rockDeep.length], "rgba(45,55,65,.12)", 0.6, layerBias - 0.1);
      }
    }

    _waterPalette(alarm, highlight) {
      if (alarm) {
        return {
          top: "rgba(229, 104, 88, 0.80)",
          front: "rgba(196, 80, 65, 0.85)",
          left: "rgba(176, 68, 54, 0.88)",
          stroke: "rgba(255, 232, 226, 0.92)"
        };
      }
      if (highlight) {
        return {
          top: "rgba(44, 198, 224, 0.90)",
          front: "rgba(20, 145, 174, 0.88)",
          left: "rgba(14, 118, 148, 0.90)",
          stroke: "rgba(235, 253, 255, 0.92)"
        };
      }
      return {
        top: "rgba(29, 182, 210, 0.86)",
        front: "rgba(18, 134, 163, 0.86)",
        left: "rgba(13, 110, 140, 0.90)",
        stroke: "rgba(220, 252, 255, 0.84)"
      };
    }

    _buildBasinNet(addBox, addPoly, arrows, tags) {
      const C = this.scene.containers;
      const D = this.scene.doors;

      // 1. 悬空岩底浮空岛
      this._drawRockUnderside(addPoly, [
        [-11.5, -1.0, -7.5], [10.5, -1.0, -7.5], [11.4, -1.0, 2.0],
        [8.2, -1.0, 8.2], [-2.5, -1.0, 9.1], [-10.6, -1.0, 5.5]
      ], [-0.4, -8.9, 0.5], -3.0);

      // 2. 纯自然阶梯水文台地（零房屋、零农田庄稼！）
      const tBase = { top: "#9ea18d", front: "#8d897c", left: "#7b786d" };
      addBox(-11.2, -7.2, 10.6, 8.2, -1.3, 0.45, tBase, -2.0);
      addBox(-10.8, -6.8, -3.6, -1.2, 0.45, 6.2, { top: "#78a683", front: "#758c7c", left: "#647a6c" }, -1.5);
      addBox(-10.2, -6.3, -4.8, -2.2, 6.2, 7.55, { top: "#87b58c", front: "#7e9985", left: "#6c8674" }, -1.2);
      addBox(-3.6, -6.8, 10.0, -1.2, 0.45, 4.55, { top: "#86b58f", front: "#849283", left: "#718073" }, -1.5);
      addBox(-10.5, -1.2, -4.5, 4.4, 0.45, 2.65, { top: "#8eb593", front: "#7f9482", left: "#6f8473" }, -1.4);
      addBox(-4.5, -1.2, 4.2, 3.2, 0.45, 2.95, { top: "#91b096", front: "#859387", left: "#748278" }, -1.4);
      addBox(4.2, -1.2, 10.2, 2.6, 0.45, 2.25, { top: "#9eb09f", front: "#8e998f", left: "#7d887e" }, -1.4);
      addBox(-5.2, 3.2, 9.0, 7.9, 0.45, 1.32, { top: "#95b593", front: "#8c9687", left: "#7a8576" }, -1.4);

      const basinSpecs = [
        { idx: 0, x0: -9.5, z0: -5.6, x1: -5.4, z1: -2.8, y0: 7.55, maxH: 1.05, headSpan: [60, 70] },
        { idx: 1, x0: -3.0, z0: -6.1, x1: 1.8, z1: -2.0, y0: 4.55, maxH: 1.35, headSpan: [44, 55] },
        { idx: 2, x0: 1.8, z0: -4.6, x1: 4.4, z1: -3.5, y0: 4.55, maxH: 1.05, headSpan: [47.5, 55] },
        { idx: 3, x0: 4.4, z0: -6.0, x1: 9.2, z1: -2.0, y0: 4.55, maxH: 1.45, headSpan: [45, 55] },
        { idx: 4, x0: -2.2, z0: -2.0, x1: -0.8, z1: -1.0, y0: 4.05, maxH: 0.72, headSpan: [40, 48] },
        { idx: 5, x0: -2.2, z0: -1.0, x1: -0.8, z1: -0.1, y0: 3.50, maxH: 0.72, headSpan: [34, 42] },
        { idx: 6, x0: -2.2, z0: -0.1, x1: -0.8, z1: 0.6, y0: 3.05, maxH: 0.68, headSpan: [28, 36] },
        { idx: 7, x0: -3.8, z0: -0.35, x1: 3.4, z1: 2.75, y0: 2.95, maxH: 1.35, headSpan: [18, 29] },
        { idx: 9, x0: -8.6, z0: 0.15, x1: -3.8, z1: 0.90, y0: 2.65, maxH: 0.52, headSpan: [21, 25] },
        { idx: 10, x0: -9.5, z0: 1.25, x1: -5.5, z1: 3.85, y0: 2.65, maxH: 0.68, headSpan: [19, 21.5] },
        { idx: 11, x0: 4.5, z0: -0.25, x1: 9.8, z1: 1.35, y0: 2.25, maxH: 0.85, headSpan: [15, 23] },
        { idx: 12, x0: -2.6, z0: 3.30, x1: 1.6, z1: 7.85, y0: 1.32, maxH: 1.15, headSpan: [10, 18] }
      ];

      const dryBedMat = { top: "#b5c2c6", front: "#99a7ac", left: "#88979c", stroke: "rgba(255,255,255,.45)" };

      for (const b of basinSpecs) {
        const c = C[b.idx];
        if (!c) continue;
        const target = { type: "container", idx: b.idx };
        // 先画浅凹盆底底座（可点击拾取干涸休眠容器）
        addBox(b.x0, b.z0, b.x1, b.z1, b.y0 - 0.08, b.y0 + 0.10, dryBedMat, 0.1, target);
        if (c.volume_m3 > 1e-3) {
          const frac = clamp((c.head_m - b.headSpan[0]) / (b.headSpan[1] - b.headSpan[0]), 0.12, 1.0);
          const wy = b.y0 + 0.10 + frac * b.maxH;
          addBox(b.x0, b.z0, b.x1, b.z1, b.y0 + 0.08, wy,
            this._waterPalette(c.threshold_active, b.idx === 3 || b.idx === 7), 0.6, target);
        }
      }

      // 下渗土层暗层指示块（支流下渗土层 #8 与低洼下渗土层 #13，置于侧面剖面可见可点选）
      if (C[8]) {
        const f8 = clamp(C[8].volume_m3 / 120000, 0.0, 1.0);
        addBox(-10.45, 0.6, -9.65, 3.6, 1.1, 1.9,
          f8 > 0.01 ? { top: "#5f939c", front: "#4c7d86", left: "#3e6972" } : dryBedMat,
          0.3, { type: "container", idx: 8 });
      }

      // 3. 主挡水边界（#7）：两侧岸肩 + 中央可变门槛（随真实 sill_m 动态升降）
      const mainDoor = D[7];
      if (mainDoor) {
        const dTarget = { type: "door", idx: 7 };
        const wallMat = { top: "#9da8ac", front: "#889397", left: "#758084", stroke: "rgba(255,255,255,.45)" };
        addBox(-3.9, 2.75, -0.95, 3.25, 2.9, 4.38, wallMat, 0.85, dTarget);
        addBox(1.05, 2.75, 3.5, 3.25, 2.9, 4.38, wallMat, 0.85, dTarget);

        // sill_m 从 19.0m 到 26.0m 映射到高度 3.18 ~ 4.25
        const sillFrac = clamp((mainDoor.sill_m - 19.0) / 7.0, 0.0, 1.15);
        const crestY = 3.18 + sillFrac * 1.07;
        const stubBroken = mainDoor.breached || mainDoor.eroding;
        const crestMat = stubBroken
          ? { top: "rgba(229,110,85,.93)", front: "rgba(202,86,62,.94)", left: "rgba(178,68,46,.94)", stroke: "#ffe5dd" }
          : (mainDoor.stub_mode === "rigid"
            ? { top: "#7e8e96", front: "#6b7b83", left: "#596870", stroke: "#e4f2f7" }
            : { top: "#b89f82", front: "#9e866b", left: "#887158", stroke: "#fff3e2" });
        addBox(-0.95, 2.75, 1.05, 3.32, 2.9, crestY, crestMat, 0.9, dTarget);

        // 过流泄水舌
        if (mainDoor.flow_m3s > 0.5) {
          const jetW = clamp(0.25 + mainDoor.flow_m3s / 380, 0.25, 0.92);
          addPoly([
            [-jetW, crestY + 0.06, 2.85], [jetW, crestY + 0.06, 2.85],
            [jetW * 1.1, 2.05, 3.65], [-jetW * 1.1, 2.05, 3.65]
          ], stubBroken ? "rgba(235,125,105,.78)" : "rgba(65,206,230,.78)", "rgba(255,255,255,.75)", 1.0, 1.05, dTarget);
        }
      }

      // 4. 纯水文低洼干盆地（#14）：浅凹土坎 + 等高线环 + 越线水体（绝无任何房屋！）
      const lowC = C[14];
      if (lowC) {
        const lowTarget = { type: "container", idx: 14 };
        const rimStroke = lowC.threshold_active ? "#d9483b" : "rgba(255,255,255,.35)";
        addBox(2.0, 3.7, 8.5, 7.7, 1.32, 1.66,
          { top: "#8da08e", front: "#7c8d7f", left: "#6d7d70", stroke: rimStroke }, 0.35, lowTarget);
        addBox(2.35, 4.05, 8.15, 7.35, 1.34, 1.44, dryBedMat, 0.4, lowTarget);
        if (lowC.volume_m3 > 0.5) {
          const lf = clamp((lowC.head_m - 11.2) / 3.8, 0.14, 1.0);
          const lwy = 1.44 + lf * 0.85;
          addBox(2.35, 4.05, 8.15, 7.35, 1.42, lwy,
            this._waterPalette(lowC.threshold_active, false), 0.7, lowTarget);
          addPoly([[3.2, lwy + 0.02, 4.7], [7.3, lwy + 0.02, 4.7], [7.3, lwy + 0.02, 6.7], [3.2, lwy + 0.02, 6.7]],
            "rgba(255,245,235,.14)", "rgba(255,238,220,.55)", 0.9, 0.76, lowTarget);
        } else {
          // 休眠等高线纹理
          addPoly([[3.2, 1.46, 4.7], [7.3, 1.46, 4.7], [7.3, 1.46, 6.7], [3.2, 1.46, 6.7]],
            "rgba(120,145,155,.08)", "rgba(110,135,145,.36)", 0.8, 0.45, lowTarget);
        }
      }

      // 5. 独立封闭移动容器 (#15) 与干坡浅凹台 (#17) / 下坡漫流面 (#18)
      addBox(-9.6, 4.7, -5.6, 7.4, 0.45, 1.50,
        { top: "#b3bca8", front: "#9ea695", left: "#8b9282", stroke: "rgba(255,255,255,.35)" }, -0.5);

      if (C[17]) {
        const spT = { type: "container", idx: 17 };
        addBox(-7.7, 5.0, -5.9, 6.1, 1.50, 1.60, dryBedMat, 0.4, spT);
        if (C[17].volume_m3 > 1e-4) {
          const h17 = 1.60 + clamp(C[17].volume_m3 / 0.5, 0.08, 0.36);
          addBox(-7.65, 5.05, -5.95, 6.05, 1.58, h17, this._waterPalette(false, true), 0.65, spT);
        }
      }
      if (C[18]) {
        const dhT = { type: "container", idx: 18 };
        addBox(-7.7, 6.2, -5.9, 7.3, 1.38, 1.48, dryBedMat, 0.4, dhT);
        if (C[18].volume_m3 > 1e-4) {
          const h18 = 1.48 + clamp(C[18].volume_m3 / 1.0, 0.08, 0.32);
          addBox(-7.65, 6.25, -5.95, 7.25, 1.46, h18, this._waterPalette(false, false), 0.65, dhT);
        }
      }
      if (C[15]) {
        const bk = C[15];
        const bkT = { type: "container", idx: 15 };
        const capped = bk.evap_factor <= 1e-6;
        addBox(-9.1, 5.3, -8.1, 6.3, 1.50, 2.32,
          { top: capped ? "#718d9e" : "#518099", front: "#587c94", left: "#476980", stroke: "#e4f7ff" }, 0.8, bkT);
        if (!capped && bk.volume_m3 > 1e-5) {
          addBox(-9.02, 5.38, -8.18, 6.22, 2.24, 2.34, this._waterPalette(false, true), 0.86, bkT);
        }
        if (capped) {
          addBox(-9.16, 5.24, -8.04, 6.36, 2.32, 2.43,
            { top: "#cbd9e0", front: "#9fb2bc", left: "#889ca6", stroke: "#ffffff" }, 0.9, bkT);
        }
      }

      // 6. 离岛悬崖水帘瀑布（主河道悬崖出口 #16 与分流槽悬崖出口 #14）
      this._addCliffWaterfall(addPoly, D[16], 16, -0.35, 2.05, 7.90, -7.8, 8.55);
      this._addCliffWaterfall(addPoly, D[14], 14, 9.85, 2.40, 0.55, -6.5, 0.85, true);

      // 7. 实时流向立体箭头
      if (D[0] && D[0].flow_m3s > 0.05) {
        arrows.push({ p1: [-6.6, 8.1, -4.1], p2: [-2.6, 5.8, -4.1], col: "#0a7c96", w: 2.7 });
      }
      // 姐妹湖双向通道：支持正向与反向倒流动态箭头！
      const qTwin = D[1] ? D[1].flow_m3s : 0;
      if (Math.abs(qTwin) > 0.05) {
        if (qTwin < 0) {
          arrows.push({ p1: [5.0, 5.95, -4.05], p2: [1.3, 5.65, -4.05], col: "#086e87", w: 3.2 });
        } else {
          arrows.push({ p1: [1.3, 5.65, -4.05], p2: [5.0, 5.95, -4.05], col: "#0a7c96", w: 2.8 });
        }
      }
      if (D[3] && D[3].flow_m3s > 0.05) {
        arrows.push({ p1: [-1.5, 4.9, -2.0], p2: [-1.5, 4.1, -0.2], col: "#0a7c96", w: 2.9 });
      }
      if (mainDoor && mainDoor.flow_m3s > 0.1) {
        const broken = mainDoor.breached || mainDoor.eroding;
        arrows.push({
          p1: [0.05, 3.9, 2.25], p2: [0.05, 2.35, 4.35],
          col: broken ? "#d9483b" : "#0a7c96", w: clamp(2.4 + mainDoor.flow_m3s / 180, 2.4, 4.6)
        });
      }
      if (D[13] && D[13].flow_m3s > 0.1) {
        arrows.push({ p1: [3.1, 3.6, 0.6], p2: [5.3, 2.9, 0.6], col: "#0c8599", w: 3.3 });
      }
      if (D[15] && Math.abs(D[15].flow_m3s) > 0.05) {
        if (D[15].flow_m3s > 0) {
          arrows.push({ p1: [1.1, 2.25, 5.6], p2: [3.0, 2.15, 5.6], col: "#d9483b", w: 3.7 });
        } else {
          arrows.push({ p1: [3.0, 2.15, 5.6], p2: [1.1, 2.25, 5.6], col: "#0c8599", w: 2.8 });
        }
      }

      // 8. 浮标标签
      tags.push({
        pt: [-7.5, 8.1, -4.2], dx: -76, dy: -34, target: { type: "container", idx: 0 },
        title: C[0].name, sub: `${C[0].head_m.toFixed(1)} m · ${fmtVolShort(C[0].volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 0 }, false, C[0].dormant)
      });
      tags.push({
        pt: [-0.6, 5.6, -4.1], dx: -8, dy: -56, target: { type: "container", idx: 1 },
        title: C[1].name, sub: `${C[1].head_m.toFixed(1)} m · ${fmtVolShort(C[1].volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 1 }, false, C[1].dormant)
      });
      tags.push({
        pt: [6.8, 5.8, -4.1], dx: 86, dy: -44, target: { type: "container", idx: 3 },
        title: qTwin < -0.05 ? "姐妹湖（倒流中 ⇄）" : "姐妹湖（分区降雨）",
        sub: `${C[3].head_m.toFixed(1)} m · ${fmtVolShort(C[3].volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 3 }, false, C[3].dormant)
      });
      tags.push({
        pt: [-0.6, 4.1, 0.9], dx: -138, dy: -22, target: { type: "container", idx: 7 },
        title: C[7].name, sub: `${C[7].head_m.toFixed(1)} m · ${Math.round(C[7].fill_ratio * 100)}%`,
        theme: this._tagTheme({ type: "container", idx: 7 }, false, C[7].dormant)
      });
      if (mainDoor) {
        const broken = mainDoor.breached || mainDoor.eroding;
        const stubTxt = mainDoor.stub_mode === "rigid" ? "刚性边界" : (broken ? "⚠ 主边界失稳（测试桩）" : "主挡水边界（测试桩）");
        tags.push({
          pt: [0.05, 3.6, 3.0], dx: -142, dy: 28, target: { type: "door", idx: 7 },
          title: stubTxt, sub: `门槛 ${mainDoor.sill_m.toFixed(1)}m · ${mainDoor.flow_m3s.toFixed(1)} m³/s`,
          theme: this._tagTheme({ type: "door", idx: 7 }, broken, false)
        });
      }
      tags.push({
        pt: [7.3, 2.5, 0.5], dx: 112, dy: -16, target: { type: "container", idx: 11 },
        title: C[11].dormant ? "侧向分流槽（休眠）" : "侧向分流槽（过流）",
        sub: `开度 ${D[13].conductance.toFixed(0)} · ${fmtVolShort(C[11].volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 11 }, false, C[11].dormant)
      });
      tags.push({
        pt: [-7.5, 3.1, 2.5], dx: -112, dy: 22, target: { type: "container", idx: 10 },
        title: C[10].name, sub: `${C[10].head_m.toFixed(1)} m · 下渗土层`,
        theme: this._tagTheme({ type: "container", idx: 10 }, false, C[10].dormant)
      });
      tags.push({
        pt: [5.3, 2.1, 5.7], dx: 120, dy: 34, target: { type: "container", idx: 14 },
        title: lowC.threshold_active ? "★ 低洼干盆地（越线）" : "低洼干盆地（休眠）",
        sub: `${lowC.head_m.toFixed(2)} m · ${fmtVolShort(lowC.volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 14 }, lowC.threshold_active, lowC.dormant)
      });
      tags.push({
        pt: [-0.3, -2.0, 8.2], dx: 96, dy: 12, target: { type: "door", idx: 16 },
        title: "悬崖跌落口",
        sub: `空中在途 ${D[16].waterfall_inflight_m3.toFixed(2)} m³`,
        theme: this._tagTheme({ type: "door", idx: 16 }, false, D[16].conductance <= 0 && D[16].waterfall_inflight_m3 <= 0.01)
      });
      tags.push({
        pt: [-8.4, 2.3, 5.9], dx: -92, dy: 48, target: { type: "container", idx: 15 },
        title: "封闭容器 & 干坡",
        sub: `${C[15].evap_factor <= 1e-6 ? "盖盖" : "敞口"} ${(C[15].volume_m3 * 1000).toFixed(1)}L / ${C[17].dormant ? "干坡休眠" : "湿润"}`,
        theme: this._tagTheme({ type: "container", idx: 15 }, false, C[15].volume_m3 <= 1e-6 && C[17].dormant)
      });
    }

    _buildStackedIslands(addBox, addPoly, arrows, tags) {
      const C = this.scene.containers;
      const D = this.scene.doors;
      const dryBedMat = { top: "#b5c2c6", front: "#99a7ac", left: "#88979c", stroke: "rgba(255,255,255,.45)" };

      // 上层浮空岛（左上方高空 y = 4.2 ~ 9.2）
      this._drawRockUnderside(addPoly, [
        [-9.6, 3.8, -5.8], [-0.4, 3.8, -5.8], [0.5, 3.8, 0.8],
        [-1.8, 3.8, 3.6], [-8.8, 3.8, 2.8]
      ], [-4.8, -0.4, -1.2], -2.2);

      addBox(-9.3, -5.4, 0.2, 3.2, 3.8, 4.7, { top: "#8fb392", front: "#7b917e", left: "#6b806e" }, -1.2);
      addBox(-9.0, -5.1, -4.8, -1.2, 4.7, 7.2, { top: "#7ea986", front: "#6e8874", left: "#5e7764" }, -1.0);

      // 上岛容器 #0 高地汇水盆、#1 主蓄水盆、#2 出流河段
      const upSpecs = [
        { idx: 0, x0: -8.6, z0: -4.6, x1: -5.2, z1: -1.7, y0: 7.2, maxH: 1.0, span: [560, 570] },
        { idx: 1, x0: -4.4, z0: -4.2, x1: -0.3, z1: -0.4, y0: 4.7, maxH: 1.35, span: [518, 529] },
        { idx: 2, x0: -3.2, z0: 0.2, x1: -0.2, z1: 3.05, y0: 4.7, maxH: 0.85, span: [510, 518] }
      ];
      for (const b of upSpecs) {
        const c = C[b.idx];
        const t = { type: "container", idx: b.idx };
        addBox(b.x0, b.z0, b.x1, b.z1, b.y0 - 0.05, b.y0 + 0.08, dryBedMat, 0.1, t);
        if (c && c.volume_m3 > 1) {
          const f = clamp((c.head_m - b.span[0]) / (b.span[1] - b.span[0]), 0.14, 1.0);
          addBox(b.x0, b.z0, b.x1, b.z1, b.y0 + 0.06, b.y0 + 0.08 + f * b.maxH,
            this._waterPalette(false, b.idx === 1), 0.6, t);
        }
      }

      // 上岛主挡水边界 (#1)
      const upDoor = D[1];
      if (upDoor) {
        const dt = { type: "door", idx: 1 };
        const wallMat = { top: "#9da8ac", front: "#889397", left: "#758084" };
        addBox(-4.4, -0.4, -2.5, 0.15, 4.7, 6.1, wallMat, 0.85, dt);
        addBox(-1.1, -0.4, -0.2, 0.15, 4.7, 6.1, wallMat, 0.85, dt);
        const sf = clamp((upDoor.sill_m - 519.0) / 7.0, 0.0, 1.15);
        const cy = 4.95 + sf * 1.05;
        const br = upDoor.breached || upDoor.eroding;
        addBox(-2.5, -0.4, -1.1, 0.2, 4.7, cy,
          br ? { top: "#e46e55", front: "#c6543d", left: "#ac432e" }
             : { top: "#87979f", front: "#71828a", left: "#5e6e76" }, 0.9, dt);
      }

      // 下层浮空岛（右下方低空 y = -5.2 ~ -1.8）
      this._drawRockUnderside(addPoly, [
        [-2.2, -5.4, -1.2], [9.6, -5.4, -1.2], [10.2, -5.4, 6.8],
        [3.5, -5.4, 8.2], [-2.5, -5.4, 6.2]
      ], [3.8, -10.8, 3.2], -3.2);

      addBox(-2.0, -1.0, 9.5, 7.2, -5.4, -4.1, { top: "#90b291", front: "#7d907d", left: "#6c7e6d" }, -1.8);

      // 下岛容器 #3 瀑布承接湖、#4 下岛主河道、#6 下岛低洼干盆地
      const dnSpecs = [
        { idx: 3, x0: -1.4, z0: -0.3, x1: 2.8, z1: 2.9, y0: -4.1, maxH: 1.25, span: [20, 30] },
        { idx: 4, x0: -0.8, z0: 3.3, x1: 3.2, z1: 7.05, y0: -4.1, maxH: 1.05, span: [10, 19] }
      ];
      for (const b of dnSpecs) {
        const c = C[b.idx];
        const t = { type: "container", idx: b.idx };
        addBox(b.x0, b.z0, b.x1, b.z1, b.y0 - 0.05, b.y0 + 0.08, dryBedMat, 0.1, t);
        if (c && c.volume_m3 > 1) {
          const f = clamp((c.head_m - b.span[0]) / (b.span[1] - b.span[0]), 0.15, 1.0);
          addBox(b.x0, b.z0, b.x1, b.z1, b.y0 + 0.06, b.y0 + 0.08 + f * b.maxH,
            this._waterPalette(false, b.idx === 3), 0.6, t);
        }
      }

      // 下岛低洼干盆地 (#6，纯凹盆，零房屋)
      const low6 = C[6];
      if (low6) {
        const lt = { type: "container", idx: 6 };
        addBox(3.7, 3.2, 8.9, 6.9, -4.1, -3.72,
          { top: "#8da08e", front: "#7c8d7f", left: "#6d7d70", stroke: low6.threshold_active ? "#d9483b" : "rgba(255,255,255,.35)" },
          0.35, lt);
        addBox(4.0, 3.5, 8.6, 6.6, -4.08, -3.96, dryBedMat, 0.4, lt);
        if (low6.volume_m3 > 0.5) {
          const lf = clamp((low6.head_m - 11.5) / 4.0, 0.15, 1.0);
          addBox(4.0, 3.5, 8.6, 6.6, -3.98, -3.96 + lf * 0.88,
            this._waterPalette(low6.threshold_active, false), 0.7, lt);
        }
      }

      // 跨岛 500m 垂直大瀑布（门 #4：从上岛出流河口 (-1.5, 4.9, 3.05) 倾泻至下岛承接湖 (0.5, -3.2, 1.2)）
      const interWf = D[4];
      if (interWf && interWf.flow_m3s > 0.05) {
        const wfTarget = { type: "door", idx: 4 };
        const hw = clamp(0.35 + interWf.flow_m3s / 240, 0.35, 1.35);
        addPoly([
          [-1.2 - hw, 4.95, 2.9], [-1.2 + hw, 4.95, 2.9],
          [0.4 + hw * 1.15, -3.2, 1.3], [0.4 - hw * 1.15, -3.2, 1.3]
        ], "rgba(62, 206, 232, 0.74)", "rgba(255,255,255,0.85)", 1.3, 1.2, wfTarget);
        addPoly([
          [-1.2 - hw * 0.52, 4.92, 2.95], [-1.2 + hw * 0.52, 4.92, 2.95],
          [0.4 + hw * 0.58, -3.2, 1.35], [0.4 - hw * 0.58, -3.2, 1.35]
        ], "rgba(244, 253, 255, 0.76)", null, 0, 1.26, wfTarget);
      }

      // 下岛离岛悬崖瀑布 (#7)
      this._addCliffWaterfall(addPoly, D[7], 7, 1.2, -3.3, 7.1, -10.6, 7.6);

      if (upDoor && upDoor.flow_m3s > 0.1) {
        arrows.push({
          p1: [-1.8, 5.7, -0.8], p2: [-1.8, 5.4, 1.2],
          col: (upDoor.breached || upDoor.eroding) ? "#d9483b" : "#0a7c96", w: 3.4
        });
      }
      if (D[6] && D[6].flow_m3s > 0.1) {
        arrows.push({ p1: [2.8, -3.1, 5.0], p2: [4.5, -3.2, 5.0], col: "#d9483b", w: 3.6 });
      }

      tags.push({
        pt: [-6.9, 8.0, -3.1], dx: -86, dy: -32, target: { type: "container", idx: 0 },
        title: C[0].name, sub: `${C[0].head_m.toFixed(1)} m · ${fmtVolShort(C[0].volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 0 }, false, false)
      });
      tags.push({
        pt: [-2.3, 5.9, -2.3], dx: 82, dy: -46, target: { type: "container", idx: 1 },
        title: C[1].name, sub: `${C[1].head_m.toFixed(1)} m · ${fmtVolShort(C[1].volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 1 }, false, false)
      });
      if (upDoor) {
        const br = upDoor.breached || upDoor.eroding;
        tags.push({
          pt: [-1.8, 5.5, 0.0], dx: -140, dy: 16, target: { type: "door", idx: 1 },
          title: br ? "⚠ 上岛主边界失稳(桩)" : "上岛主挡水边界",
          sub: `门槛 ${upDoor.sill_m.toFixed(1)}m · ${upDoor.flow_m3s.toFixed(1)} m³/s`,
          theme: this._tagTheme({ type: "door", idx: 1 }, br, false)
        });
      }
      tags.push({
        pt: [-0.4, 0.9, 2.1], dx: -135, dy: 0, target: { type: "door", idx: 4 },
        title: "跨岛 500m 瀑布（同因果组）",
        sub: `实时倾泻 ${D[4].flow_m3s.toFixed(1)} m³/s`,
        theme: this._tagTheme({ type: "door", idx: 4 }, false, D[4].flow_m3s <= 0.02)
      });
      tags.push({
        pt: [0.7, -3.0, 1.3], dx: 118, dy: -32, target: { type: "container", idx: 3 },
        title: C[3].name, sub: `${C[3].head_m.toFixed(1)} m · ${fmtVolShort(C[3].volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 3 }, false, false)
      });
      tags.push({
        pt: [6.3, -3.4, 5.0], dx: 118, dy: 28, target: { type: "container", idx: 6 },
        title: low6.threshold_active ? "★ 下岛低洼干盆地（越线）" : "下岛低洼干盆地（休眠）",
        sub: `${low6.head_m.toFixed(2)} m · ${fmtVolShort(low6.volume_m3)}`,
        theme: this._tagTheme({ type: "container", idx: 6 }, low6.threshold_active, low6.dormant)
      });
    }

    _buildPumpLoop(addBox, addPoly, arrows, tags) {
      const C = this.scene.containers;
      const D = this.scene.doors;
      const P = this.scene.pumps;
      const ledger = this.scene.ledger;

      // 基座岛盘
      this._drawRockUnderside(addPoly, [
        [-9.2, -1.2, -5.5], [9.2, -1.2, -5.5], [9.6, -1.2, 5.5], [-9.2, -1.2, 5.5]
      ], [0.0, -7.8, 0.0], -2.5);
      addBox(-9.0, -5.2, 9.0, 5.2, -1.2, 0.0, { top: "#97ab97", front: "#818f81", left: "#6f7d70" }, -1.5);

      // 高位石塔底座 + 高位蓄水塔盆 (#0)
      const stoneMat = { top: "#9fa8ab", front: "#879195", left: "#737d81" };
      addBox(-7.4, -3.0, -2.6, 3.0, 0.0, 4.8, stoneMat, -0.5);
      const t0 = { type: "container", idx: 0 };
      addBox(-7.1, -2.7, -2.9, 2.7, 4.8, 6.8,
        { top: "#b5c2c6", front: "#8d9ba0", left: "#7a898e", stroke: "rgba(255,255,255,.5)" }, 0.1, t0);
      if (C[0] && C[0].volume_m3 > 0.05) {
        const f0 = clamp((C[0].head_m - 20.0) / 5.5, 0.06, 1.0);
        addBox(-6.95, -2.55, -3.05, 2.55, 4.86, 4.86 + f0 * 1.85,
          this._waterPalette(false, true), 0.65, t0);
      }

      // 低位承接水池 (#1)
      const t1 = { type: "container", idx: 1 };
      addBox(0.8, -3.4, 7.6, 3.4, 0.0, 1.9,
        { top: "#b5c2c6", front: "#8d9ba0", left: "#7a898e", stroke: "rgba(255,255,255,.5)" }, 0.1, t1);
      if (C[1] && C[1].volume_m3 > 0.05) {
        const f1 = clamp((C[1].head_m - 0.0) / 5.5, 0.08, 1.0);
        addBox(0.98, -3.22, 7.42, 3.22, 0.08, 0.08 + f1 * 1.72,
          this._waterPalette(false, false), 0.65, t1);
      }

      // 落水驱动槽 (#0)
      const chuteDoor = D[0];
      const dt0 = { type: "door", idx: 0 };
      const qDrive = chuteDoor ? chuteDoor.flow_m3s : 0;
      addPoly([[-2.9, 5.1, -0.7], [0.6, 2.6, -0.7], [0.6, 2.6, 0.7], [-2.9, 5.1, 0.7]],
        qDrive > 1e-3 ? "rgba(44, 198, 224, 0.88)" : "#9aaab0", "rgba(255,255,255,.75)", 1.1, 0.85, dt0);

      // 3D 旋转水车轮（8 桨叶，随 qDrive 实时转动）
      const wx = -0.7, wy = 2.9, wz = 0.0, wr = 1.65;
      for (let k = 0; k < 8; k++) {
        const a = this.wheelAngle + (k * Math.PI) / 4;
        const px = wx + Math.cos(a) * wr;
        const py = wy + Math.sin(a) * wr;
        const ix = wx + Math.cos(a) * 0.35;
        const iy = wy + Math.sin(a) * 0.35;
        addPoly([
          [ix, iy, wz - 0.55], [px, py, wz - 0.55],
          [px, py, wz + 0.55], [ix, iy, wz + 0.55]
        ], k % 2 === 0 ? "#c88636" : "#b07125", "rgba(255,244,225,.75)", 0.9, 1.0, dt0);
      }
      addBox(wx - 0.32, wz - 0.8, wx + 0.32, wz + 0.8, wy - 0.32, wy + 0.32,
        { top: "#657780", front: "#52636b", left: "#44545c" }, 1.05, dt0);

      // 机械回抽斜管（η = 0.55）
      const qPump = (P && P[0]) ? P[0].pump_flow_m3s : 0;
      addPoly([[1.6, 0.9, -2.1], [-3.2, 5.7, -2.1], [-3.2, 5.7, -1.55], [1.6, 0.9, -1.55]],
        qPump > 1e-3 ? "rgba(217, 138, 36, 0.86)" : "#8c9ba1", "rgba(255,255,255,.65)", 1.0, 0.8);

      // 后方重力势能实时衰减柱（下半实心琥珀柱 + 上半已耗散透明刻度槽，无遮挡）
      const eRatio = ledger && ledger.initial_energy_mj > 0
        ? clamp(ledger.potential_energy_mj / ledger.initial_energy_mj, 0.05, 1.0) : 1.0;
      const fillTop = 0.04 + eRatio * 5.08;
      addBox(5.72, -4.48, 7.08, -3.82, 0.04, fillTop,
        { top: "#e59a28", front: "#cf8318", left: "#b6700f", stroke: "#fff5df" }, 0.55);
      if (fillTop < 5.08) {
        addBox(5.72, -4.48, 7.08, -3.82, fillTop, 5.12,
          { top: "rgba(215,232,240,.30)", front: "rgba(195,216,228,.22)", left: "rgba(180,204,218,.22)", stroke: "rgba(12,133,153,.32)" }, 0.56);
      }

      if (qDrive > 1e-3) {
        arrows.push({ p1: [-2.6, 5.4, 0.0], p2: [0.5, 3.0, 0.0], col: "#0a7c96", w: 3.4 });
      }
      if (qPump > 1e-3) {
        arrows.push({ p1: [1.2, 1.5, -1.85], p2: [-2.6, 5.3, -1.85], col: "#c97a16", w: 3.0 });
      }

      tags.push({
        pt: [-5.0, 6.8, 0.0], dx: -95, dy: -36, target: t0,
        title: C[0].name, sub: `${C[0].head_m.toFixed(2)} m · ${C[0].volume_m3.toFixed(1)} m³`,
        theme: this._tagTheme(t0, false, C[0].volume_m3 <= 0.1)
      });
      tags.push({
        pt: [-0.7, 4.5, 0.0], dx: 0, dy: -46, target: dt0,
        title: "落水槽 & 耦合回抽 (η=0.55)",
        sub: `落水 ${qDrive.toFixed(2)} / 回抽 ${qPump.toFixed(2)} m³/s`,
        theme: this._tagTheme(dt0, false, qDrive <= 1e-4)
      });
      tags.push({
        pt: [4.2, 1.8, 1.2], dx: 85, dy: 34, target: t1,
        title: C[1].name, sub: `${C[1].head_m.toFixed(2)} m · ${C[1].volume_m3.toFixed(1)} m³`,
        theme: this._tagTheme(t1, false, false)
      });
      tags.push({
        pt: [6.4, 5.3, -4.1], dx: 76, dy: -26, target: t0,
        title: "总重力势能（单调耗散）",
        sub: `${ledger.potential_energy_mj.toFixed(2)} MJ (${Math.round(eRatio * 100)}%)`,
        theme: "normal"
      });
    }

    _addCliffWaterfall(addPoly, door, doorIdx, cx, yTop, zTop, yBot, zBot, alongX) {
      if (!door) return;
      const active = door.flow_m3s > 0.02 || door.waterfall_inflight_m3 > 0.01;
      if (!active) return;
      const target = { type: "door", idx: doorIdx };
      const strength = clamp((door.flow_m3s / 24) + (door.waterfall_inflight_m3 / 12), 0.22, 1.15);
      const hw = 0.35 + 0.85 * strength;
      if (alongX) {
        addPoly([
          [cx, yTop, zTop - hw], [cx, yTop, zTop + hw],
          [cx + 0.7, yBot, zBot + hw * 0.85], [cx + 0.7, yBot, zBot - hw * 0.85]
        ], "rgba(72, 210, 232, 0.68)", "rgba(255, 255, 255, 0.75)", 1.2, 1.2, target);
      } else {
        addPoly([
          [cx - hw, yTop, zTop], [cx + hw, yTop, zTop],
          [cx + hw * 0.85, yBot, zBot], [cx - hw * 0.85, yBot, zBot]
        ], "rgba(72, 210, 232, 0.68)", "rgba(255, 255, 255, 0.75)", 1.2, 1.2, target);
        addPoly([
          [cx - hw * 0.48, yTop - 0.05, zTop + 0.05], [cx + hw * 0.48, yTop - 0.05, zTop + 0.05],
          [cx + hw * 0.40, yBot - 0.3, zBot + 0.05], [cx - hw * 0.40, yBot - 0.3, zBot + 0.05]
        ], "rgba(242, 253, 255, 0.70)", null, 0, 1.25, target);
      }
    }

    _drawWaterfallMists(ctx, proj) {
      const pid = this.scene.preset.id;
      const drawMist = (pt3, rx, ry) => {
        const p = proj(pt3[0], pt3[1], pt3[2]);
        const g = ctx.createRadialGradient(p.x, p.y, rx * 0.1, p.x, p.y, rx);
        g.addColorStop(0, "rgba(255, 255, 255, 0.86)");
        g.addColorStop(0.6, "rgba(238, 250, 255, 0.48)");
        g.addColorStop(1, "rgba(238, 250, 255, 0)");
        ctx.save();
        ctx.translate(p.x, p.y);
        ctx.scale(1, ry / rx);
        ctx.fillStyle = g;
        ctx.beginPath();
        ctx.arc(0, 0, rx, 0, Math.PI * 2);
        ctx.fill();
        ctx.restore();
      };

      if (pid === "stacked-islands") {
        if (this.scene.doors[4] && this.scene.doors[4].flow_m3s > 0.05) {
          drawMist([0.4, -3.1, 1.3], 64, 24);
        }
        if (this.scene.doors[7] && (this.scene.doors[7].flow_m3s > 0.02 || this.scene.doors[7].waterfall_inflight_m3 > 0.01)) {
          drawMist([1.2, -9.8, 7.5], 68, 26);
        }
      } else if (pid !== "pump-loop") {
        const d16 = this.scene.doors[16];
        if (d16 && (d16.flow_m3s > 0.02 || d16.waterfall_inflight_m3 > 0.01)) {
          drawMist([-0.35, -6.6, 8.4], 76, 28);
        }
      }
    }

    _drawFlowArrow(ctx, proj, ar) {
      const a = proj(ar.p1[0], ar.p1[1], ar.p1[2]);
      const b = proj(ar.p2[0], ar.p2[1], ar.p2[2]);
      ctx.save();
      ctx.strokeStyle = "rgba(255,255,255,.82)";
      ctx.lineWidth = ar.w + 2.3;
      ctx.lineCap = "round";
      ctx.beginPath();
      ctx.moveTo(a.x, a.y);
      ctx.lineTo(b.x, b.y);
      ctx.stroke();

      ctx.strokeStyle = ar.col;
      ctx.lineWidth = ar.w;
      ctx.beginPath();
      ctx.moveTo(a.x, a.y);
      ctx.lineTo(b.x, b.y);
      ctx.stroke();

      const ang = Math.atan2(b.y - a.y, b.x - a.x);
      ctx.fillStyle = ar.col;
      ctx.beginPath();
      ctx.moveTo(b.x, b.y);
      ctx.lineTo(b.x - 9.5 * Math.cos(ang - 0.42), b.y - 9.5 * Math.sin(ang - 0.42));
      ctx.lineTo(b.x - 9.5 * Math.cos(ang + 0.42), b.y - 9.5 * Math.sin(ang + 0.42));
      ctx.closePath();
      ctx.fill();
      ctx.restore();
    }

    _tagTheme(target, isRed, isDormant) {
      if (this._isSelected(target)) return "gold";
      if (isRed) return "red";
      if (isDormant) return "dormant";
      return "normal";
    }

    _drawLabels(ctx, proj, tags, W, H) {
      const boxes = tags.map((t) => {
        const anchor = proj(t.pt[0], t.pt[1], t.pt[2]);
        ctx.font = '650 12px "Microsoft YaHei UI",sans-serif';
        const w1 = ctx.measureText(t.title).width;
        ctx.font = '600 11px Consolas,"Microsoft YaHei UI",monospace';
        const w2 = t.sub ? ctx.measureText(t.sub).width : 0;
        const bw = Math.max(w1, w2) + 22;
        const bh = t.sub ? 38 : 24;
        return {
          tag: t,
          ax: anchor.x,
          ay: anchor.y,
          x: anchor.x + t.dx,
          y: anchor.y + t.dy,
          bw,
          bh
        };
      });

      // 屏幕空间防重叠排斥与安全区约束
      const minX = 18, maxX = W - 18;
      const minY = 92, maxY = H - 162;
      for (let iter = 0; iter < 18; iter++) {
        for (let i = 0; i < boxes.length; i++) {
          for (let j = i + 1; j < boxes.length; j++) {
            const a = boxes[i], b = boxes[j];
            const ox = (a.bw + b.bw) * 0.5 + 8 - Math.abs(a.x - b.x);
            const oy = (a.bh + b.bh) * 0.5 + 6 - Math.abs(a.y - b.y);
            if (ox > 0 && oy > 0) {
              if (ox < oy) {
                const s = a.x < b.x ? -0.5 * ox : 0.5 * ox;
                a.x += s; b.x -= s;
              } else {
                const s = a.y < b.y ? -0.5 * oy : 0.5 * oy;
                a.y += s; b.y -= s;
              }
            }
          }
        }
        for (const b of boxes) {
          b.x = clamp(b.x, minX + b.bw * 0.5, Math.max(minX + b.bw * 0.5, maxX - b.bw * 0.5));
          b.y = clamp(b.y, minY + b.bh * 0.5, Math.max(minY + b.bh * 0.5, maxY - b.bh * 0.5));
        }
      }

      for (const b of boxes) {
        const theme = b.tag.theme;
        const bx = b.x - b.bw * 0.5;
        const by = b.y - b.bh * 0.5;
        const lx = clamp(b.ax, bx, bx + b.bw);
        const ly = clamp(b.ay, by, by + b.bh);
        const lineCol = theme === "red" ? "#d9483b" : theme === "gold" ? "#d98218" : theme === "dormant" ? "#7d95a3" : "#0c8599";

        ctx.save();
        ctx.strokeStyle = lineCol;
        ctx.lineWidth = 1.4;
        ctx.beginPath();
        ctx.moveTo(b.ax, b.ay);
        ctx.lineTo(lx, ly);
        ctx.stroke();

        ctx.fillStyle = "#fff";
        ctx.strokeStyle = lineCol;
        ctx.lineWidth = 2;
        ctx.beginPath();
        ctx.arc(b.ax, b.ay, 3.5, 0, Math.PI * 2);
        ctx.fill();
        ctx.stroke();

        ctx.shadowColor = "rgba(17,57,78,.14)";
        ctx.shadowBlur = 11;
        ctx.shadowOffsetY = 3;
        ctx.fillStyle = theme === "red" ? "rgba(255,244,242,.95)"
          : theme === "gold" ? "rgba(255,250,238,.97)"
          : theme === "dormant" ? "rgba(244,248,250,.91)"
          : "rgba(255,255,255,.93)";
        ctx.strokeStyle = theme === "red" ? "rgba(217,72,59,.65)"
          : theme === "gold" ? "#e09024"
          : theme === "dormant" ? "rgba(125,149,163,.42)"
          : "rgba(12,133,153,.32)";
        ctx.lineWidth = (theme === "gold" || theme === "red") ? 1.7 : 1.1;
        ctx.beginPath();
        ctx.roundRect(bx, by, b.bw, b.bh, 9);
        ctx.fill();
        ctx.stroke();
        ctx.shadowColor = "transparent";

        ctx.textAlign = "center";
        ctx.font = '650 12px "Microsoft YaHei UI",sans-serif';
        ctx.fillStyle = theme === "red" ? "#b83428" : theme === "gold" ? "#9c5608" : theme === "dormant" ? "#5d7685" : "#103040";
        ctx.fillText(b.tag.title, b.x, by + 16);
        if (b.tag.sub) {
          ctx.font = '600 11px Consolas,"Microsoft YaHei UI",monospace';
          ctx.fillStyle = theme === "red" ? "#c94638" : theme === "dormant" ? "#7a92a1" : "#0b7b90";
          ctx.fillText(b.tag.sub, b.x, by + 31);
        }
        ctx.restore();

        if (b.tag.target) {
          this.pickZones.push({
            kind: "rect",
            x: bx,
            y: by,
            w: b.bw,
            h: b.bh,
            target: b.tag.target
          });
        }
      }
    }
  }

  window.Container3DView = Container3DView;
})();
