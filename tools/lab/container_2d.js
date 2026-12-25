// 纯容器液态水独立调试台 · 2D 水网蓝图引擎（零外部依赖，支持长条串联容器、双向倒流反转箭头与点击拾取）
(function () {
  "use strict";

  function clamp(v, lo, hi) {
    return v < lo ? lo : (v > hi ? hi : v);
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

  function closestPtOnSeg2D(px, py, ax, ay, bx, by) {
    const dx = bx - ax;
    const dy = by - ay;
    const l2 = dx * dx + dy * dy;
    const t = l2 > 1e-6 ? clamp(((px - ax) * dx + (py - ay) * dy) / l2, 0, 1) : 0;
    return { x: ax + t * dx, y: ay + t * dy, t };
  }

  // 归一化图纸布局（基于 1040 x 560 逻辑画布，自动适配窗口与平移缩放）
  const LAYOUTS = {
    "basin-net": {
      nodes: [
        { idx: 0, x: 24, y: 18, w: 150, h: 86 },
        { idx: 1, x: 238, y: 18, w: 174, h: 86 },
        { idx: 2, x: 468, y: 26, w: 138, h: 72 },
        { idx: 3, x: 668, y: 18, w: 186, h: 86 },
        { idx: 4, x: 238, y: 146, w: 174, h: 66 },
        { idx: 5, x: 238, y: 232, w: 174, h: 66 },
        { idx: 6, x: 238, y: 318, w: 174, h: 66 },
        { idx: 7, x: 486, y: 168, w: 196, h: 98 },
        { idx: 11, x: 786, y: 174, w: 186, h: 86 },
        { idx: 9, x: 24, y: 214, w: 158, h: 76 },
        { idx: 10, x: 24, y: 326, w: 158, h: 78 },
        { idx: 8, x: 24, y: 440, w: 158, h: 72 },
        { idx: 12, x: 486, y: 336, w: 196, h: 90 },
        { idx: 14, x: 760, y: 334, w: 214, h: 94 },
        { idx: 13, x: 760, y: 454, w: 214, h: 62 },
        { idx: 15, x: 874, y: 22, w: 148, h: 78 },
        { idx: 17, x: 874, y: 114, w: 148, h: 46 },
        { id: "cliff_export", special: "export", doorIdx: 16, x: 486, y: 466, w: 196, h: 56 }
      ],
      edges: [
        { doorIdx: 0, from: 0, to: 1 },
        { doorIdx: 1, from: 1, to: 2, pillOffsetY: 44 },
        { doorIdx: 2, from: 2, to: 3, pillOffsetY: 44 },
        { doorIdx: 3, from: 1, to: 4 },
        { doorIdx: 4, from: 4, to: 5 },
        { doorIdx: 5, from: 5, to: 6 },
        { doorIdx: 6, from: 6, to: 7 },
        { doorIdx: 13, from: 7, to: 11, alwaysLabel: true },
        { doorIdx: 10, from: 7, to: 9, curveOffsetY: -135 },
        { doorIdx: 11, from: 9, to: 10 },
        { doorIdx: 12, from: 10, to: 12, curveOffsetY: 85 },
        { doorIdx: 7, from: 7, to: 12, alwaysLabel: true },
        { doorIdx: 15, from: 12, to: 14, alwaysLabel: true },
        { doorIdx: 16, from: 12, to: "cliff_export", alwaysLabel: true },
        { seepFrom: 10, seepTo: 8 },
        { seepFrom: 14, seepTo: 13 }
      ]
    },
    "stacked-islands": {
      nodes: [
        { idx: 0, x: 40, y: 36, w: 190, h: 94 },
        { idx: 1, x: 310, y: 36, w: 205, h: 98 },
        { idx: 2, x: 605, y: 36, w: 195, h: 94 },
        { idx: 3, x: 200, y: 256, w: 205, h: 94 },
        { idx: 4, x: 495, y: 256, w: 200, h: 94 },
        { idx: 6, x: 775, y: 254, w: 215, h: 98 },
        { idx: 5, x: 775, y: 396, w: 215, h: 74 },
        { id: "cliff_export", special: "export", doorIdx: 7, x: 495, y: 408, w: 200, h: 62 }
      ],
      edges: [
        { doorIdx: 0, from: 0, to: 1 },
        { doorIdx: 1, from: 1, to: 2, alwaysLabel: true },
        { doorIdx: 4, from: 2, to: 3, alwaysLabel: true },
        { doorIdx: 5, from: 3, to: 4 },
        { doorIdx: 6, from: 4, to: 6, alwaysLabel: true },
        { doorIdx: 7, from: 4, to: "cliff_export", alwaysLabel: true },
        { seepFrom: 6, seepTo: 5 }
      ]
    },
    "pump-loop": {
      nodes: [
        { idx: 0, x: 165, y: 120, w: 250, h: 128 },
        { idx: 1, x: 615, y: 240, w: 255, h: 132 }
      ],
      edges: [
        { doorIdx: 0, from: 0, to: 1, alwaysLabel: true },
        { pumpIdx: 0, from: 1, to: 0 }
      ]
    }
  };

  class Container2DView {
    constructor(canvas, onSelect) {
      this.canvas = canvas;
      this.ctx = canvas.getContext("2d");
      this.onSelect = onSelect;
      this.scene = null;
      this.selection = null;
      this.hover = null;
      this.visible = false;
      this.componentFilter = null;
      this.zoom = 1.0;
      this.panX = 0;
      this.panY = 0;
      this.drag = null;
      this.pickZones = [];
      this._lastTransform = null;

      this._bindEvents();
    }

    _hasGeoCoords() {
      return Boolean(
        this.scene &&
        Array.isArray(this.scene.containers) &&
        this.scene.containers.length > 0 &&
        Number.isFinite(this.scene.containers[0].x_m) &&
        Number.isFinite(this.scene.containers[0].z_m)
      );
    }

    setComponentFilter(componentId) {
      const next = (componentId === null || componentId === undefined || componentId === "" || componentId === "all")
        ? null
        : Number(componentId);
      const norm = (next !== null && Number.isInteger(next) && next >= 0) ? next : null;
      if (this.componentFilter === norm) return;
      this.componentFilter = norm;
      this.zoom = 1.0;
      this.panX = 0;
      this.panY = 0;
      if (this.visible) this.render();
    }

    setVisible(vis) {
      this.visible = vis;
      if (vis) this.render();
    }

    setScene(scene) {
      const prevHash = this.scene ? this.scene.schema_hash : null;
      const curHash = scene ? scene.schema_hash : null;
      this.scene = scene;
      if (curHash && curHash !== prevHash) {
        const hasMultiComp = Boolean(
          scene &&
          Array.isArray(scene.components) &&
          scene.components.length > 1 &&
          Array.isArray(scene.containers) &&
          scene.containers.length > 24
        );
        if (!hasMultiComp) {
          this.componentFilter = null;
        }
        this.zoom = 1.0;
        this.panX = 0;
        this.panY = 0;
      }
      if (this.visible) this.render();
    }

    updateScene(scene) {
      if (!scene) return;
      const prevLen = this.scene && Array.isArray(this.scene.containers) ? this.scene.containers.length : -1;
      const prevDLen = this.scene && Array.isArray(this.scene.doors) ? this.scene.doors.length : -1;
      const curLen = Array.isArray(scene.containers) ? scene.containers.length : 0;
      const curDLen = Array.isArray(scene.doors) ? scene.doors.length : 0;
      if (curLen !== prevLen || curDLen !== prevDLen) {
        this.setScene(scene);
        return;
      }
      this.scene = scene;
      if (this.visible) this.render();
    }

    setSelection(sel) {
      this.selection = sel;
      if (this.visible) this.render();
    }

    focusSelected() {
      if (!this.scene || !this.selection || !this._hasGeoCoords() || !this._lastTransform) {
        if (this.visible) this.render();
        return;
      }
      const tf = this._lastTransform;
      let tx = null, tz = null;
      if (this.selection.type === "container" && this.scene.containers[this.selection.idx]) {
        const c = this.scene.containers[this.selection.idx];
        tx = c.x_m;
        tz = c.z_m;
      } else if (this.selection.type === "door" && this.scene.doors[this.selection.idx]) {
        const d = this.scene.doors[this.selection.idx];
        const ca = this.scene.containers[d.a];
        const cb = d.b >= 0 ? this.scene.containers[d.b] : null;
        if (ca && cb) {
          tx = (ca.x_m + cb.x_m) * 0.5;
          tz = (ca.z_m + cb.z_m) * 0.5;
        } else if (ca) {
          tx = ca.x_m;
          tz = ca.z_m;
        }
      }
      if (Number.isFinite(tx) && Number.isFinite(tz)) {
        this.zoom = Math.max(this.zoom, 2.35);
        const scale = tf.baseScale * this.zoom;
        this.panX = -(tx - tf.worldCx) * scale;
        this.panY = -(tz - tf.worldCz) * scale;
      }
      if (this.visible) this.render();
    }

    _bindEvents() {
      const c = this.canvas;
      c.addEventListener("mousedown", (e) => {
        if (!this.visible) return;
        this.drag = { sx: e.clientX, sy: e.clientY, lx: e.clientX, ly: e.clientY, moved: false };
      });

      window.addEventListener("mousemove", (e) => {
        if (!this.visible) return;
        const rect = c.getBoundingClientRect();
        const mx = e.clientX - rect.left;
        const my = e.clientY - rect.top;

        if (this.drag) {
          const dx = e.clientX - this.drag.lx;
          const dy = e.clientY - this.drag.ly;
          if (Math.hypot(e.clientX - this.drag.sx, e.clientY - this.drag.sy) > 4) this.drag.moved = true;
          this.drag.lx = e.clientX;
          this.drag.ly = e.clientY;
          this.panX += dx;
          this.panY += dy;
          this.render();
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
        const moved = this.drag.moved;
        this.drag = null;
        if (!moved && this.visible) {
          const rect = c.getBoundingClientRect();
          const hit = this._hitTest(e.clientX - rect.left, e.clientY - rect.top);
          if (hit && this.onSelect) this.onSelect(hit);
        }
      });

      c.addEventListener("dblclick", () => {
        this.zoom = 1.0;
        this.panX = 0;
        this.panY = 0;
        this.render();
      });

      c.addEventListener("wheel", (e) => {
        if (!this.visible) return;
        e.preventDefault();
        const rect = c.getBoundingClientRect();
        const mx = e.clientX - rect.left;
        const my = e.clientY - rect.top;
        const maxZ = this._hasGeoCoords() ? 6.0 : 2.0;
        const prevZ = this.zoom;
        const f = e.deltaY < 0 ? 1.12 : 0.895;
        const nextZ = clamp(prevZ * f, 0.65, maxZ);
        if (this._hasGeoCoords() && Math.abs(nextZ - prevZ) > 1e-6) {
          const cx = c.clientWidth * 0.5 + this.panX;
          const cy = c.clientHeight * 0.5 + this.panY;
          const ratio = nextZ / prevZ;
          this.panX += (mx - cx) * (1 - ratio);
          this.panY += (my - cy) * (1 - ratio);
        }
        this.zoom = nextZ;
        this.render();
      }, { passive: false });
    }

    _hitTest(mx, my) {
      for (let i = this.pickZones.length - 1; i >= 0; i--) {
        const z = this.pickZones[i];
        if (z.kind === "seg") {
          const pt = closestPtOnSeg2D(mx, my, z.x0, z.y0, z.x1, z.y1);
          if (Math.hypot(mx - pt.x, my - pt.y) <= z.r) {
            return z.target;
          }
        } else if (mx >= z.x && mx <= z.x + z.w && my >= z.y && my <= z.y + z.h) {
          return z.target;
        }
      }
      return null;
    }

    _isSelected(target) {
      return Boolean(target && this.selection &&
        this.selection.type === target.type && this.selection.idx === target.idx);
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

      const bg = ctx.createLinearGradient(0, 0, 0, H);
      bg.addColorStop(0, "#eef6fa");
      bg.addColorStop(1, "#e1eff5");
      ctx.fillStyle = bg;
      ctx.fillRect(0, 0, W, H);

      ctx.fillStyle = "rgba(18, 92, 122, 0.10)";
      for (let x = 22; x < W; x += 26) {
        for (let y = 22; y < H; y += 26) {
          ctx.fillRect(x, y, 1.5, 1.5);
        }
      }

      if (!this.scene) {
        ctx.restore();
        return;
      }

      if (this._hasGeoCoords()) {
        this._renderSpatialContainerMap(ctx, W, H);
        ctx.restore();
        return;
      }

      const pid = this.scene.preset.id;
      const layout = pid === "stacked-islands" ? LAYOUTS["stacked-islands"]
        : (pid === "pump-loop" ? LAYOUTS["pump-loop"] : LAYOUTS["basin-net"]);

      const safeTop = 64;
      const safeBottom = 140;
      const availW = Math.max(320, W - 36);
      const availH = Math.max(240, H - safeTop - safeBottom);
      const sx = (availW / 1040) * this.zoom;
      const sy = (availH / 540) * this.zoom;
      const ox = (W - 1040 * sx) * 0.5 + this.panX;
      const oy = safeTop + (availH - 540 * sy) * 0.5 + this.panY;

      const nodeMap = new Map();
      for (const n of layout.nodes) {
        const key = n.special ? n.id : n.idx;
        nodeMap.set(key, {
          def: n,
          rx: ox + n.x * sx,
          ry: oy + n.y * sy,
          rw: n.w * sx,
          rh: n.h * sy
        });
      }

      const edgePills = [];
      for (const e of layout.edges) {
        const na = nodeMap.get(e.from ?? e.seepFrom);
        const nb = nodeMap.get(e.to ?? e.seepTo);
        if (!na || !nb) continue;

        if (e.seepFrom !== undefined) {
          this._drawSeepEdge(ctx, na, nb, this.scene.containers[e.seepFrom]);
        } else if (e.pumpIdx !== undefined) {
          this._drawPumpArc(ctx, na, nb, this.scene.pumps[e.pumpIdx], edgePills);
        } else {
          this._drawDoorEdge(ctx, na, nb, this.scene.doors[e.doorIdx], e.alwaysLabel, e.curveOffsetY || 0, e.pillOffsetY || 0, sy, edgePills);
        }
      }

      for (const n of layout.nodes) {
        const box = nodeMap.get(n.special ? n.id : n.idx);
        if (n.special === "export") {
          this._drawExportNode(ctx, box, this.scene.doors[n.doorIdx], this.scene.ledger);
        } else {
          const c = this.scene.containers[n.idx];
          if (c) this._drawContainerNode(ctx, box, c);
        }
      }

      for (const pill of edgePills) {
        this._drawEdgePill(ctx, pill);
      }

      ctx.restore();
    }

    _connectAnchors(a, b) {
      const acx = a.rx + a.rw * 0.5, acy = a.ry + a.rh * 0.5;
      const bcx = b.rx + b.rw * 0.5, bcy = b.ry + b.rh * 0.5;
      const dx = bcx - acx, dy = bcy - acy;
      if (Math.abs(dx) > Math.abs(dy) * 1.15) {
        if (dx >= 0) {
          return { x1: a.rx + a.rw, y1: acy, x2: b.rx, y2: bcy };
        }
        return { x1: a.rx, y1: acy, x2: b.rx + b.rw, y2: bcy };
      }
      if (dy >= 0) {
        return { x1: acx, y1: a.ry + a.rh, x2: bcx, y2: b.ry };
      }
      return { x1: acx, y1: a.ry, x2: bcx, y2: b.ry + b.rh };
    }

    _drawDoorEdge(ctx, na, nb, door, alwaysLabel, curveOffsetY, pillOffsetY, sy, edgePills) {
      if (!door) return;
      const target = { type: "door", idx: door.idx };
      const sel = this._isSelected(target);
      const q = door.flow_m3s;
      const backflow = door.two_way && q < -1e-4;
      const pts = backflow ? this._connectAnchors(nb, na) : this._connectAnchors(na, nb);
      const absQ = Math.abs(q);
      const closed = door.conductance <= 1e-6;
      const broken = door.breached || door.eroding;

      let col = "#0e95ab";
      if (sel) col = "#d98218";
      else if (broken || (door.idx === 15 && absQ > 0.1) || (door.idx === 6 && this.scene.preset.id === "stacked-islands" && absQ > 0.1)) col = "#d9483b";
      else if (backflow) col = "#096e85";
      else if (closed || absQ <= 1e-4) col = "#8da2ae";

      const lw = sel ? 4.4 : (closed || absQ <= 1e-4 ? 1.9 : clamp(2.3 + Math.log10(1 + absQ) * 1.15, 2.3, 5.2));
      const cpx = (pts.x1 + pts.x2) * 0.5;
      const cpy = (pts.y1 + pts.y2) * 0.5 + curveOffsetY * sy;

      ctx.save();
      ctx.strokeStyle = col;
      ctx.lineWidth = lw;
      ctx.lineCap = "round";
      if (closed || absQ <= 1e-4) ctx.setLineDash([6, 5]);
      ctx.beginPath();
      ctx.moveTo(pts.x1, pts.y1);
      if (Math.abs(curveOffsetY) > 1e-3) {
        ctx.quadraticCurveTo(cpx, cpy, pts.x2, pts.y2);
      } else {
        ctx.lineTo(pts.x2, pts.y2);
      }
      ctx.stroke();
      ctx.setLineDash([]);

      const ang = Math.abs(curveOffsetY) > 1e-3
        ? Math.atan2(pts.y2 - cpy, pts.x2 - cpx)
        : Math.atan2(pts.y2 - pts.y1, pts.x2 - pts.x1);
      ctx.fillStyle = col;
      ctx.beginPath();
      ctx.moveTo(pts.x2, pts.y2);
      ctx.lineTo(pts.x2 - 9.5 * Math.cos(ang - 0.38), pts.y2 - 9.5 * Math.sin(ang - 0.38));
      ctx.lineTo(pts.x2 - 9.5 * Math.cos(ang + 0.38), pts.y2 - 9.5 * Math.sin(ang + 0.38));
      ctx.closePath();
      ctx.fill();
      ctx.restore();

      let label = "";
      if (backflow) {
        label = `⇄ 倒流 ${absQ.toFixed(1)} m³/s`;
      } else if (broken) {
        label = `⚠ ${door.name}失稳(桩) ${absQ.toFixed(0)} m³/s`;
      } else if (door.feeds_waterfall) {
        label = door.waterfall_inflight_m3 > 0.005
          ? `在途 ${door.waterfall_inflight_m3.toFixed(1)} m³`
          : (closed ? "悬崖出口关闭" : `${absQ.toFixed(1)} m³/s`);
      } else if (closed) {
        label = alwaysLabel ? "开度 0" : "";
      } else if (alwaysLabel || sel) {
        label = absQ >= 0.05 ? `${door.name} ${absQ.toFixed(1)} m³/s` : `${door.name} (未越槛)`;
      } else if (absQ >= 25) {
        label = `${absQ.toFixed(1)} m³/s`;
      }

      const mx = Math.abs(curveOffsetY) > 1e-3 ? 0.25 * pts.x1 + 0.5 * cpx + 0.25 * pts.x2 : (pts.x1 + pts.x2) * 0.5;
      const my = (Math.abs(curveOffsetY) > 1e-3 ? 0.25 * pts.y1 + 0.5 * cpy + 0.25 * pts.y2 : (pts.y1 + pts.y2) * 0.5) + (pillOffsetY || 0) * sy;
      edgePills.push({ mx, my, label, col, sel, target });
    }

    _drawEdgePill(ctx, pill) {
      const { mx, my, label, col, sel, target } = pill;
      if (!label) {
        this.pickZones.push({ kind: "rect", x: mx - 12, y: my - 12, w: 24, h: 24, target });
        return;
      }
      ctx.save();
      ctx.font = '650 11px "Microsoft YaHei UI",sans-serif';
      const tw = ctx.measureText(label).width + 15;
      const th = 21;
      ctx.shadowColor = "rgba(17,57,78,.10)";
      ctx.shadowBlur = 6;
      ctx.fillStyle = col === "#d9483b" ? "#fff1ef" : (sel ? "#fff8ea" : "#ffffff");
      ctx.strokeStyle = col;
      ctx.lineWidth = sel ? 1.7 : 1.2;
      ctx.beginPath();
      ctx.roundRect(mx - tw * 0.5, my - th * 0.5, tw, th, 10.5);
      ctx.fill();
      ctx.stroke();
      ctx.shadowColor = "transparent";

      ctx.fillStyle = col === "#d9483b" ? "#b83428" : (sel ? "#9c5608" : "#0b6e82");
      ctx.textAlign = "center";
      ctx.fillText(label, mx, my + 4);
      ctx.restore();
      if (target) {
        this.pickZones.push({ kind: "rect", x: mx - tw * 0.5, y: my - th * 0.5, w: tw, h: th, target });
      }
    }

    _drawSeepEdge(ctx, na, nb, srcC) {
      if (!srcC || srcC.seep_rate_ms <= 0) return;
      const pts = this._connectAnchors(na, nb);
      ctx.save();
      ctx.strokeStyle = "rgba(88, 134, 152, 0.55)";
      ctx.lineWidth = 1.6;
      ctx.setLineDash([4, 4]);
      ctx.beginPath();
      ctx.moveTo(pts.x1, pts.y1);
      ctx.lineTo(pts.x2, pts.y2);
      ctx.stroke();
      ctx.restore();
    }

    _drawPumpArc(ctx, na, nb, pump, edgePills) {
      if (!pump) return;
      const x1 = na.rx + na.rw * 0.5, y1 = na.ry;
      const x2 = nb.rx + nb.rw * 0.5, y2 = nb.ry;
      const cx = (x1 + x2) * 0.5, cy = Math.min(y1, y2) - 68;
      ctx.save();
      ctx.strokeStyle = "#c97a16";
      ctx.lineWidth = 3.0;
      ctx.setLineDash([7, 4]);
      ctx.beginPath();
      ctx.moveTo(x1, y1);
      ctx.quadraticCurveTo(cx, cy, x2, y2);
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.restore();

      const label = `⟳ 机械回抽 ${pump.pump_flow_m3s.toFixed(2)} m³/s (η=${Math.round(pump.lift_ratio * 100)}%)`;
      edgePills.push({ mx: cx, my: cy + 20, label, col: "#c97a16", sel: true, target: null });
    }

    _drawContainerNode(ctx, box, c) {
      const target = { type: "container", idx: c.idx };
      const sel = this._isSelected(target);
      const alarm = c.threshold_active;
      const dormant = c.dormant;
      const { rx, ry, rw, rh } = box;

      ctx.save();
      ctx.shadowColor = "rgba(17,57,78,.09)";
      ctx.shadowBlur = 13;
      ctx.shadowOffsetY = 4;

      const border = sel ? "#d98218" : (alarm ? "#d9483b" : (dormant ? "rgba(110,140,156,.42)" : "rgba(12,133,153,.34)"));
      ctx.fillStyle = alarm ? "#fff6f4" : (dormant ? "rgba(244,249,251,.86)" : "#ffffff");
      ctx.strokeStyle = border;
      ctx.lineWidth = (sel || alarm) ? 2.0 : 1.2;
      if (dormant && !sel) ctx.setLineDash([5, 4]);
      ctx.beginPath();
      ctx.roundRect(rx, ry, rw, rh, 11);
      ctx.fill();
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.shadowColor = "transparent";

      if (c.volume_m3 > 1e-6 && c.fill_ratio > 0) {
        const fh = clamp((rh - 6) * c.fill_ratio, 6, rh - 6);
        const grad = ctx.createLinearGradient(rx, ry + rh - fh, rx, ry + rh);
        if (alarm) {
          grad.addColorStop(0, "rgba(217,72,59,.24)");
          grad.addColorStop(1, "rgba(217,72,59,.10)");
        } else {
          grad.addColorStop(0, "rgba(21,170,191,.23)");
          grad.addColorStop(1, "rgba(12,133,153,.09)");
        }
        ctx.fillStyle = grad;
        ctx.beginPath();
        ctx.roundRect(rx + 2, ry + rh - fh - 2, rw - 4, fh, 9);
        ctx.fill();
      }

      ctx.fillStyle = alarm ? "#a82a1f" : (dormant ? "#5d7685" : "#103040");
      ctx.font = '700 12.5px "Microsoft YaHei UI",sans-serif';
      const title = alarm ? `⚠ ${c.name}（越线）` : c.name;
      ctx.fillText(title, rx + 10, ry + 20);

      if (rh >= 60) {
        ctx.fillStyle = dormant ? "#7a92a1" : "#4b6d7e";
        ctx.font = '500 11px Consolas,"Microsoft YaHei UI",monospace';
        const subLine = c.is_movable
          ? `${c.evap_factor <= 1e-6 ? "盖盖零蒸发" : "敞口可蒸发"}`
          : `水位 ${c.head_m.toFixed(c.has_threshold ? 2 : 1)} m`;
        ctx.fillText(subLine, rx + 10, ry + 38);
      }

      ctx.fillStyle = alarm ? "#c2392b" : (dormant ? "#7a92a1" : "#0b7b90");
      ctx.font = '700 12px Consolas,"Microsoft YaHei UI",monospace';
      ctx.fillText(fmtVolShort(c.volume_m3), rx + 10, ry + rh - 10);
      ctx.restore();

      this.pickZones.push({ kind: "rect", x: rx, y: ry, w: rw, h: rh, target });
    }

    // -----------------------------------------------------------------------
    // 纯空间坐标驱动 2D 容器水网蓝图模式（长条圆角玻璃槽 + 紧凑容积盆 + 对接边界缝）
    // -----------------------------------------------------------------------
    _facingScreenPair(gA, gB) {
      if (gA.isSeg && gB.isSeg) {
        const cands = [];
        for (const ea of [gA.p0, gA.p1]) {
          const cb = closestPtOnSeg2D(ea.x, ea.y, gB.p0.x, gB.p0.y, gB.p1.x, gB.p1.y);
          cands.push({ a: ea, b: cb, d: Math.hypot(cb.x - ea.x, cb.y - ea.y) });
        }
        for (const eb of [gB.p0, gB.p1]) {
          const ca = closestPtOnSeg2D(eb.x, eb.y, gA.p0.x, gA.p0.y, gA.p1.x, gA.p1.y);
          cands.push({ a: ca, b: eb, d: Math.hypot(eb.x - ca.x, eb.y - ca.y) });
        }
        cands.sort((u, v) => u.d - v.d);
        return { aPt: cands[0].a, bPt: cands[0].b };
      }
      if (gA.isSeg && !gB.isSeg) {
        const ca = closestPtOnSeg2D(gB.cx, gB.cy, gA.p0.x, gA.p0.y, gA.p1.x, gA.p1.y);
        const dx = gB.cx - ca.x, dy = gB.cy - ca.y;
        const dist = Math.max(1e-3, Math.hypot(dx, dy));
        const vx = dx / dist, vy = dy / dist;
        const offA = (ca.t > 0.08 && ca.t < 0.92) ? gA.wPx * 0.5 : 0.0;
        const offB = Math.min(gB.hw, gB.hh) * 0.95;
        return {
          aPt: { x: ca.x + vx * Math.min(offA, dist * 0.35), y: ca.y + vy * Math.min(offA, dist * 0.35) },
          bPt: { x: gB.cx - vx * Math.min(offB, dist * 0.42), y: gB.cy - vy * Math.min(offB, dist * 0.42) }
        };
      }
      if (!gA.isSeg && gB.isSeg) {
        const cb = closestPtOnSeg2D(gA.cx, gA.cy, gB.p0.x, gB.p0.y, gB.p1.x, gB.p1.y);
        const dx = cb.x - gA.cx, dy = cb.y - gA.cy;
        const dist = Math.max(1e-3, Math.hypot(dx, dy));
        const vx = dx / dist, vy = dy / dist;
        const offA = Math.min(gA.hw, gA.hh) * 0.95;
        const offB = (cb.t > 0.08 && cb.t < 0.92) ? gB.wPx * 0.5 : 0.0;
        return {
          aPt: { x: gA.cx + vx * Math.min(offA, dist * 0.42), y: gA.cy + vy * Math.min(offA, dist * 0.42) },
          bPt: { x: cb.x - vx * Math.min(offB, dist * 0.35), y: cb.y - vy * Math.min(offB, dist * 0.35) }
        };
      }
      const dx = gB.cx - gA.cx, dy = gB.cy - gA.cy;
      const dist = Math.max(1e-3, Math.hypot(dx, dy));
      const vx = dx / dist, vy = dy / dist;
      const offA = Math.min(gA.hw, gA.hh) * 0.95;
      const offB = Math.min(gB.hw, gB.hh) * 0.95;
      return {
        aPt: { x: gA.cx + vx * Math.min(offA, dist * 0.42), y: gA.cy + vy * Math.min(offA, dist * 0.42) },
        bPt: { x: gB.cx - vx * Math.min(offB, dist * 0.42), y: gB.cy - vy * Math.min(offB, dist * 0.42) }
      };
    }

    _renderSpatialContainerMap(ctx, W, H) {
      const containers = this.scene.containers || [];
      const doors = this.scene.doors || [];
      const components = this.scene.components || [];
      const compRankMap = new Map();
      components.forEach((cg, i) => compRankMap.set(cg.component_id, i + 1));

      const hasMultiComp = components.length > 1 && containers.length > 24;
      let effComp = (hasMultiComp && this.componentFilter !== null) ? this.componentFilter : null;
      if (effComp !== null && !containers.some((c) => c.component_id === effComp)) {
        effComp = null;
      }

      const visC = containers.map((c) => effComp === null || c.component_id === effComp);
      const visD = doors.map((d) =>
        d.a >= 0 && d.a < containers.length && visC[d.a] &&
        (d.b < 0 || (d.b < containers.length && visC[d.b]))
      );

      let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
      let allMinX = Infinity, allMaxX = -Infinity, allMinZ = Infinity, allMaxZ = -Infinity;
      for (let i = 0; i < containers.length; i++) {
        const c = containers[i];
        if (!Number.isFinite(c.x_m) || !Number.isFinite(c.z_m)) continue;
        allMinX = Math.min(allMinX, c.x_m);
        allMaxX = Math.max(allMaxX, c.x_m);
        allMinZ = Math.min(allMinZ, c.z_m);
        allMaxZ = Math.max(allMaxZ, c.z_m);
        if (visC[i]) {
          minX = Math.min(minX, c.x_m);
          maxX = Math.max(maxX, c.x_m);
          minZ = Math.min(minZ, c.z_m);
          maxZ = Math.max(maxZ, c.z_m);
          if (c.has_segment && Number.isFinite(c.x0_m) && Number.isFinite(c.z0_m) &&
              Number.isFinite(c.x1_m) && Number.isFinite(c.z1_m)) {
            minX = Math.min(minX, c.x0_m, c.x1_m);
            maxX = Math.max(maxX, c.x0_m, c.x1_m);
            minZ = Math.min(minZ, c.z0_m, c.z1_m);
            maxZ = Math.max(maxZ, c.z0_m, c.z1_m);
          }
        }
      }
      if (!Number.isFinite(minX)) {
        minX = 0; maxX = 1000; minZ = 0; maxZ = 1000;
      }

      const safeTop = 104;
      const dockEl = (typeof document !== "undefined") ? document.querySelector(".hud-bottom") : null;
      const dockH = (dockEl && dockEl.offsetHeight > 40) ? dockEl.offsetHeight : 148;
      const safeBottom = dockH + 64;
      const safeSide = 36;
      const availW = Math.max(260, W - safeSide * 2);
      const availH = Math.max(200, H - safeTop - safeBottom);
      const spanX = Math.max(500.0, (maxX - minX) * 1.10);
      const spanZ = Math.max(500.0, (maxZ - minZ) * 1.10);
      const baseScale = Math.min(availW / spanX, availH / spanZ);
      const scale = baseScale * this.zoom;

      const worldCx = (minX + maxX) * 0.5;
      const worldCz = (minZ + maxZ) * 0.5;
      const sceneCx = (allMinX + allMaxX) * 0.5;
      const sceneCz = (allMinZ + allMaxZ) * 0.5;
      const screenCx = W * 0.5 + this.panX;
      const screenCy = safeTop + availH * 0.5 + this.panY;

      this._lastTransform = { baseScale, worldCx, worldCz, safeTop, availH };

      const toScreen = (xm, zm) => ({
        x: screenCx + (xm - worldCx) * scale,
        y: screenCy + (zm - worldCz) * scale
      });

      const maxAreas = containers.map((c) => {
        if (Array.isArray(c.knots) && c.knots.length >= 2) {
          let best = 100;
          for (const pt of c.knots) {
            if (pt[2] > best) best = pt[2];
          }
          return best;
        }
        return Math.max(100, c.rain_area_m2 || 100);
      });

      const zoomNodeScale = clamp(Math.pow(this.zoom, 0.28), 0.92, 1.55);
      const cGeoms = new Array(containers.length).fill(null);

      for (let i = 0; i < containers.length; i++) {
        if (!visC[i]) continue;
        const c = containers[i];
        const centerPt = toScreen(c.x_m, c.z_m);
        if (c.has_segment && Number.isFinite(c.x0_m) && Number.isFinite(c.z0_m) &&
            Number.isFinite(c.x1_m) && Number.isFinite(c.z1_m)) {
          const rawP0 = toScreen(c.x0_m, c.z0_m);
          const rawP1 = toScreen(c.x1_m, c.z1_m);
          const rawLen = Math.hypot(rawP1.x - rawP0.x, rawP1.y - rawP0.y);
          const wPx = clamp(3.2 + Math.pow(Math.max(1, c.width_m || 10), 0.42) * 1.4 * zoomNodeScale, 6.0, 22.0);
          if (rawLen >= 7.0) {
            const ux = (rawP1.x - rawP0.x) / rawLen;
            const uy = (rawP1.y - rawP0.y) / rawLen;
            const inset = Math.min(2.5, rawLen * 0.18);
            const p0 = { x: rawP0.x + ux * inset, y: rawP0.y + uy * inset };
            const p1 = { x: rawP1.x - ux * inset, y: rawP1.y - uy * inset };
            cGeoms[i] = {
              isSeg: true,
              cx: (p0.x + p1.x) * 0.5,
              cy: (p0.y + p1.y) * 0.5,
              p0,
              p1,
              ux,
              uy,
              drawLen: Math.max(2.5, rawLen - 2 * inset),
              wPx
            };
            continue;
          }
          // 屏幕长度 < 7 px 的极短串联子段按紧凑胶囊绘制
          const rShort = Math.max(4.5, wPx * 0.55);
          cGeoms[i] = {
            isSeg: false,
            isShortSeg: true,
            cx: centerPt.x,
            cy: centerPt.y,
            r: rShort,
            hw: rShort * 1.05,
            hh: rShort * 0.85
          };
        } else {
          const r = clamp(Math.pow(maxAreas[i], 0.19) * 1.15 * zoomNodeScale, 7.2, 19.5);
          const isDryTray = Boolean(c.wakes_from_dry && c.dormant);
          cGeoms[i] = {
            isSeg: false,
            isShortSeg: false,
            cx: centerPt.x,
            cy: centerPt.y,
            r,
            hw: isDryTray ? r * 0.92 : r * 1.15,
            hh: isDryTray ? r * 0.66 : r * 0.88
          };
        }
      }

      const labelCandidates = [];
      const doorHoverAnchors = new Map();
      const seamOverlays = [];

      // 1. 底层绘制旁路通道虚线弧、外部导出箭头及较长间隔接触连线
      for (let e = 0; e < doors.length; e++) {
        if (!visD[e]) continue;
        const d = doors[e];
        const gA = cGeoms[d.a];
        if (!gA) continue;
        const target = { type: "door", idx: d.idx };
        const sel = this._isSelected(target);
        const hov = Boolean(this.hover && this.hover.type === "door" && this.hover.idx === d.idx);
        const q = d.flow_m3s;
        const absQ = Math.abs(q);
        const backflow = d.two_way && q < -1e-4;

        if (d.b < 0) {
          const cA = containers[d.a];
          let startPt = { x: gA.cx, y: gA.cy };
          let vx = 0, vz = 1;
          if (gA.isSeg) {
            startPt = gA.p1;
            vx = gA.ux;
            vz = gA.uy;
          } else {
            vx = (cA.x_m || 0) - sceneCx;
            vz = (cA.z_m || 0) - sceneCz;
            const vlen = Math.hypot(vx, vz);
            if (vlen > 1e-3) { vx /= vlen; vz /= vlen; } else { vx = 0; vz = 1; }
            startPt = { x: gA.cx + vx * gA.hw * 0.85, y: gA.cy + vz * gA.hh * 0.85 };
          }
          const lenPx = clamp(18 * Math.sqrt(this.zoom), 15, 30);
          const x2 = startPt.x + vx * lenPx;
          const y2 = startPt.y + vz * lenPx;
          const col = (sel || hov) ? "#d98218" : (absQ > 1e-3 ? "#0b7285" : "#8da2ae");

          ctx.save();
          ctx.strokeStyle = col;
          ctx.lineWidth = (sel || hov) ? 3.2 : 2.1;
          ctx.beginPath();
          ctx.moveTo(startPt.x, startPt.y);
          ctx.lineTo(x2, y2);
          ctx.stroke();

          const ang = Math.atan2(y2 - startPt.y, x2 - startPt.x);
          ctx.fillStyle = col;
          ctx.beginPath();
          ctx.moveTo(x2, y2);
          ctx.lineTo(x2 - 7.5 * Math.cos(ang - 0.42), y2 - 7.5 * Math.sin(ang - 0.42));
          ctx.lineTo(x2 - 7.5 * Math.cos(ang + 0.42), y2 - 7.5 * Math.sin(ang + 0.42));
          ctx.closePath();
          ctx.fill();

          if (d.waterfall_inflight_m3 > 0.01) {
            ctx.strokeStyle = "rgba(21, 170, 191, 0.55)";
            ctx.lineWidth = 1.3;
            ctx.beginPath();
            ctx.arc(x2, y2, 5.6, 0, Math.PI * 2);
            ctx.stroke();
          }
          ctx.restore();

          doorHoverAnchors.set(d.idx, { x: x2, y: y2 });
          seamOverlays.push({ kind: "export_pick", x: x2, y: y2, mx: (startPt.x + x2) * 0.5, my: (startPt.y + y2) * 0.5, target });
          if (sel || hov) {
            labelCandidates.push({
              x: x2, y: y2 - 10,
              text: `${d.name} · ${absQ.toFixed(1)} m³/s`,
              theme: "gold",
              priority: 950,
              target
            });
          }
          continue;
        }

        const gB = cGeoms[d.b];
        if (!gB) continue;
        const pair = this._facingScreenPair(gA, gB);
        const fromPt = backflow ? pair.bPt : pair.aPt;
        const toPt = backflow ? pair.aPt : pair.bPt;

        if (d.is_bypass) {
          const dx = toPt.x - fromPt.x;
          const dy = toPt.y - fromPt.y;
          const dist = Math.max(1.0, Math.hypot(dx, dy));
          const nx = -dy / dist;
          const ny = dx / dist;
          const bend = clamp(dist * 0.28, 16, 48);
          const cpx = (fromPt.x + toPt.x) * 0.5 + nx * bend;
          const cpy = (fromPt.y + toPt.y) * 0.5 + ny * bend;
          const col = (sel || hov) ? "#d98218" : "#364fc7";

          ctx.save();
          ctx.strokeStyle = col;
          ctx.lineWidth = (sel || hov) ? 3.2 : 2.1;
          ctx.setLineDash([6, 4]);
          ctx.beginPath();
          ctx.moveTo(fromPt.x, fromPt.y);
          ctx.quadraticCurveTo(cpx, cpy, toPt.x, toPt.y);
          ctx.stroke();
          ctx.setLineDash([]);

          const mx = 0.25 * fromPt.x + 0.5 * cpx + 0.25 * toPt.x;
          const my = 0.25 * fromPt.y + 0.5 * cpy + 0.25 * toPt.y;
          const ang = Math.atan2(toPt.y - fromPt.y, toPt.x - fromPt.x);
          ctx.fillStyle = col;
          ctx.beginPath();
          ctx.moveTo(mx + 4.5 * Math.cos(ang), my + 4.5 * Math.sin(ang));
          ctx.lineTo(mx - 5.2 * Math.cos(ang - 0.5), my - 5.2 * Math.sin(ang - 0.5));
          ctx.lineTo(mx - 5.2 * Math.cos(ang + 0.5), my - 5.2 * Math.sin(ang + 0.5));
          ctx.closePath();
          ctx.fill();
          ctx.restore();

          doorHoverAnchors.set(d.idx, { x: mx, y: my });
          seamOverlays.push({ kind: "bypass_pick", x: mx, y: my, target });
          if (sel || hov || this.zoom >= 1.8 || effComp !== null) {
            labelCandidates.push({
              x: mx, y: my - 9,
              text: `${d.name} · ${absQ.toFixed(1)}m³/s`,
              theme: (sel || hov) ? "gold" : "bypass",
              priority: (sel || hov) ? 950 : 62,
              target
            });
          }
          continue;
        }

        // 直接接触边界：若两容器边缘存在明显间距（如侧向休眠干容器连接），绘制短接边并在接缝处叠加门槛短横杠与流向箭头
        const gapDist = Math.hypot(toPt.x - fromPt.x, toPt.y - fromPt.y);
        const sillChanged = Math.abs(d.sill_m - d.default_sill_m) > 0.05;
        const wakeFlow = Boolean((containers[d.b] && containers[d.b].wakes_from_dry) && (absQ > 1e-3 || sillChanged));
        if (gapDist > 4.5) {
          const lineCol = (sel || hov)
            ? "#d98218"
            : (wakeFlow ? "#d9483b" : (absQ > 1e-4 ? "rgba(12, 133, 153, 0.72)" : "rgba(128, 152, 166, 0.52)"));
          ctx.save();
          ctx.strokeStyle = lineCol;
          ctx.lineWidth = (sel || hov) ? 2.8 : (wakeFlow ? 2.1 : 1.4);
          if (absQ <= 1e-4 && !sel && !hov) ctx.setLineDash([3, 3]);
          ctx.beginPath();
          ctx.moveTo(fromPt.x, fromPt.y);
          ctx.lineTo(toPt.x, toPt.y);
          ctx.stroke();
          ctx.restore();
        }

        const mx = (fromPt.x + toPt.x) * 0.5;
        const my = (fromPt.y + toPt.y) * 0.5;
        let dirAng = Math.atan2(toPt.y - fromPt.y, toPt.x - fromPt.x);
        if (gapDist <= 1.2 && gA.isSeg) {
          dirAng = Math.atan2(backflow ? -gA.uy : gA.uy, backflow ? -gA.ux : gA.ux);
        }
        doorHoverAnchors.set(d.idx, { x: mx, y: my });
        seamOverlays.push({
          kind: "seam",
          door: d,
          mx,
          my,
          dirAng,
          absQ,
          backflow,
          sel,
          hov,
          sillChanged,
          wakeFlow,
          refW: gA.isSeg ? gA.wPx : (gB.isSeg ? gB.wPx : 10),
          minSegLen: Math.min(gA.isSeg ? gA.drawLen : 99, gB.isSeg ? gB.drawLen : 99),
          target
        });

        if (sel || hov || (wakeFlow && absQ > 0.1)) {
          labelCandidates.push({
            x: mx,
            y: my - 10,
            text: `${d.name} · ${q.toFixed(2)} m³/s`,
            theme: (sel || hov) ? "gold" : "red",
            priority: (sel || hov) ? 950 : 185,
            target
          });
        }
      }

      // 2. 绘制长条串联容器（带旋转圆角玻璃壳与按 fill_ratio 比例填充的碧蓝水芯）与紧凑容积容器
      const drawOrder = [];
      for (let i = 0; i < containers.length; i++) {
        if (visC[i] && cGeoms[i]) drawOrder.push(i);
      }
      drawOrder.sort((a, b) => {
        const rank = (idx) => {
          const c = containers[idx];
          if (!c.has_segment && !c.dormant) return 2;
          if (!c.has_segment) return 1;
          return 0;
        };
        return rank(a) - rank(b);
      });

      for (const i of drawOrder) {
        const c = containers[i];
        const g = cGeoms[i];
        const target = { type: "container", idx: i };
        const sel = this._isSelected(target);
        const hov = Boolean(this.hover && this.hover.type === "container" && this.hover.idx === i);
        const alarm = Boolean(c.wakes_from_dry && c.threshold_active);

        if (g.isSeg) {
          const { cx, cy, drawLen, wPx, ux, uy, p0, p1 } = g;
          const ang = Math.atan2(uy, ux);
          const rr = Math.min(wPx * 0.45, drawLen * 0.42, 6.5);

          ctx.save();
          ctx.translate(cx, cy);
          ctx.rotate(ang);

          ctx.fillStyle = alarm
            ? "rgba(255, 236, 232, 0.94)"
            : (c.dormant ? "rgba(244, 249, 251, 0.85)" : "rgba(243, 252, 254, 0.94)");
          ctx.beginPath();
          ctx.roundRect(-drawLen * 0.5, -wPx * 0.5, drawLen, wPx, rr);
          ctx.fill();

          if (c.volume_m3 > 1e-6) {
            const fillRatio = clamp(c.fill_ratio || 0.25, 0.24, 1.0);
            const pad = Math.min(1.3, wPx * 0.14);
            const maxH = Math.max(2.2, wPx - pad * 2);
            const fillH = Math.max(2.2, maxH * fillRatio);
            const inW = Math.max(1.5, drawLen - pad * 1.6);
            ctx.save();
            ctx.beginPath();
            ctx.roundRect(-inW * 0.5, -maxH * 0.5, inW, maxH, Math.max(1, rr - 0.8));
            ctx.clip();
            ctx.fillStyle = alarm ? "rgba(217, 72, 59, 0.65)" : "rgba(18, 168, 196, 0.66)";
            ctx.fillRect(-inW * 0.5 - 1, maxH * 0.5 - fillH, inW + 2, fillH + 1);
            ctx.restore();
          }

          ctx.strokeStyle = (sel || hov)
            ? "#d98218"
            : (alarm ? "#d9483b" : (c.dormant ? "rgba(120, 146, 160, 0.72)" : "#0c8599"));
          ctx.lineWidth = (sel || hov) ? 2.3 : (alarm ? 1.85 : 1.35);
          if (c.dormant && !sel && !hov) ctx.setLineDash([3, 2.5]);
          ctx.beginPath();
          ctx.roundRect(-drawLen * 0.5, -wPx * 0.5, drawLen, wPx, rr);
          ctx.stroke();
          ctx.restore();

          this.pickZones.push({
            kind: "seg",
            x0: p0.x,
            y0: p0.y,
            x1: p1.x,
            y1: p1.y,
            r: Math.max(8, wPx * 0.5 + 3),
            target
          });

          if (sel || hov || (this.zoom >= 2.2 && drawLen >= 26) || (effComp !== null && this.zoom >= 1.5 && drawLen >= 22)) {
            labelCandidates.push({
              x: cx,
              y: cy - wPx * 0.5 - 4,
              text: (sel || hov) ? `${c.name} · ${c.head_m.toFixed(1)}m` : c.name,
              theme: (sel || hov) ? "gold" : "normal",
              priority: (sel || hov) ? 980 : 42,
              target
            });
          }
        } else {
          // 紧凑容积容器（L* / P-* / 极短胶囊）
          const { cx, cy, hw, hh, r } = g;
          const rad = g.isShortSeg ? Math.min(hw, hh) * 0.75 : (c.dormant ? 4.5 : Math.min(hw, hh) * 0.65);

          ctx.save();
          if (!c.dormant && !g.isShortSeg) {
            ctx.shadowColor = "rgba(12, 92, 118, 0.16)";
            ctx.shadowBlur = (sel || hov) ? 12 : 6;
          }
          ctx.fillStyle = alarm
            ? "rgba(255, 234, 228, 0.95)"
            : (c.dormant ? "rgba(245, 249, 251, 0.86)" : "#f2fbfd");
          ctx.strokeStyle = (sel || hov)
            ? "#d98218"
            : (alarm ? "#d9483b" : (c.dormant ? "rgba(120, 146, 160, 0.74)" : "#0c8599"));
          ctx.lineWidth = (sel || hov) ? 2.5 : (alarm ? 1.9 : (c.dormant ? 1.25 : 1.65));
          if (c.dormant && !sel && !hov) ctx.setLineDash([3.5, 2.5]);
          ctx.beginPath();
          ctx.roundRect(cx - hw, cy - hh, hw * 2, hh * 2, rad);
          ctx.fill();
          ctx.stroke();
          ctx.setLineDash([]);
          ctx.shadowColor = "transparent";

          if (c.volume_m3 > 1e-6) {
            const fillFrac = clamp(c.fill_ratio || 0.4, 0.18, 1.0);
            const fh = Math.max(2.5, (hh * 2 - 4) * fillFrac);
            ctx.fillStyle = alarm ? "rgba(217, 72, 59, 0.42)" : "rgba(15, 156, 181, 0.40)";
            ctx.beginPath();
            ctx.roundRect(cx - hw + 2, cy + hh - 2 - fh, hw * 2 - 4, fh, Math.min(rad * 0.75, fh * 0.5));
            ctx.fill();
          }

          if (!g.isShortSeg && r >= 10.0) {
            ctx.fillStyle = (sel || hov) ? "#9c5608" : (alarm ? "#a82a1f" : "#0b4f6c");
            ctx.font = '700 9.5px Consolas,"Microsoft YaHei UI",monospace';
            ctx.textAlign = "center";
            ctx.fillText(c.name, cx, cy + 3.2);
          }
          ctx.restore();

          const hitPad = 3.0;
          this.pickZones.push({
            kind: "rect",
            x: cx - hw - hitPad,
            y: cy - hh - hitPad,
            w: hw * 2 + hitPad * 2,
            h: hh * 2 + hitPad * 2,
            target
          });

          if (!g.isShortSeg) {
            const nameInside = r >= 10.0;
            const needPill = sel || hov || alarm || c.dormant || !nameInside;
            if (needPill && (sel || hov || alarm || !c.dormant || this.zoom >= 1.9 || effComp !== null)) {
              const prio = (sel || hov)
                ? 980
                : (alarm ? 420 : (!c.dormant ? (110 + Math.log10(10 + maxAreas[i]) * 26) : 52));
              labelCandidates.push({
                x: cx,
                y: cy - hh - 4,
                text: (sel || hov)
                  ? `${c.name} · ${c.head_m.toFixed(1)}m (${fmtVolShort(c.volume_m3)})`
                  : (alarm ? `★ ${c.name} · ${fmtVolShort(c.volume_m3)}` : `${c.name}${c.dormant ? " (休眠)" : ""}`),
                theme: (sel || hov) ? "gold" : (alarm ? "red" : (c.dormant ? "dormant" : "normal")),
                priority: prio,
                target
              });
            }
          }
        }
      }

      // 3. 在对接缝隙处绘制紧凑门槛横杠 + 有向过流尖头，并挂载接缝拾取区
      for (const sm of seamOverlays) {
        if (sm.kind === "export_pick") {
          this.pickZones.push({ kind: "rect", x: sm.x - 8, y: sm.y - 8, w: 16, h: 16, target: sm.target });
          this.pickZones.push({ kind: "rect", x: sm.mx - 6, y: sm.my - 6, w: 12, h: 12, target: sm.target });
          continue;
        }
        if (sm.kind === "bypass_pick") {
          this.pickZones.push({ kind: "rect", x: sm.x - 9, y: sm.y - 9, w: 18, h: 18, target: sm.target });
          continue;
        }

        const { mx, my, dirAng, absQ, backflow, sel, hov, sillChanged, wakeFlow, refW, minSegLen, target } = sm;
        const barHalf = clamp(refW * 0.48, 3.2, 7.5);
        const nx = -Math.sin(dirAng);
        const ny = Math.cos(dirAng);
        const seamCol = (sel || hov)
          ? "#d98218"
          : (wakeFlow || sillChanged ? "#d9483b" : (backflow ? "#c97a16" : (absQ > 1e-4 ? "#0b5e73" : "rgba(128, 150, 164, 0.72)")));

        ctx.save();
        // 门槛横杠
        ctx.strokeStyle = seamCol;
        ctx.lineWidth = (sel || hov) ? 2.6 : 1.7;
        ctx.beginPath();
        ctx.moveTo(mx - nx * barHalf, my - ny * barHalf);
        ctx.lineTo(mx + nx * barHalf, my + ny * barHalf);
        ctx.stroke();

        // 过流方向尖头（双向门倒流时自动反向）
        if (absQ > 1e-4 || sel || hov) {
          const ah = (sel || hov) ? 5.6 : clamp(refW * 0.36, 3.6, 5.4);
          const ux = Math.cos(dirAng);
          const uy = Math.sin(dirAng);
          ctx.fillStyle = seamCol;
          ctx.beginPath();
          ctx.moveTo(mx + ux * ah * 0.72, my + uy * ah * 0.72);
          ctx.lineTo(mx - ux * ah * 0.55 - nx * ah * 0.62, my - uy * ah * 0.55 - ny * ah * 0.62);
          ctx.lineTo(mx - ux * ah * 0.55 + nx * ah * 0.62, my - uy * ah * 0.55 + ny * ah * 0.62);
          ctx.closePath();
          ctx.fill();
        }
        ctx.restore();

        const pickHalf = (sel || hov || this.zoom >= 1.7 || minSegLen >= 18) ? 6.0 : 4.0;
        this.pickZones.push({
          kind: "rect",
          x: mx - pickHalf,
          y: my - pickHalf,
          w: pickHalf * 2,
          h: pickHalf * 2,
          target
        });
      }

      // 4. 智能防碰撞标注排布
      labelCandidates.sort((a, b) => b.priority - a.priority);
      const placedBoxes = [];
      const maxLabels = Math.round(clamp(16 + (this.zoom - 1) * 14, 16, 48));
      ctx.font = '650 10.5px "Microsoft YaHei UI",sans-serif';

      for (const lb of labelCandidates) {
        if (placedBoxes.length >= maxLabels && lb.priority < 900) continue;
        const tw = ctx.measureText(lb.text).width + 12;
        const th = 18;
        const bx = clamp(lb.x - tw * 0.5, 10, Math.max(10, W - tw - 10));
        const by = clamp(lb.y - th, safeTop - 10, Math.max(safeTop, H - safeBottom - 10));

        let collided = false;
        if (lb.priority < 900) {
          for (const ob of placedBoxes) {
            if (bx < ob.x + ob.w + 5 && bx + tw + 5 > ob.x && by < ob.y + ob.h + 4 && by + th + 4 > ob.y) {
              collided = true;
              break;
            }
          }
        }
        if (collided) continue;
        placedBoxes.push({ x: bx, y: by, w: tw, h: th });

        ctx.save();
        ctx.fillStyle = lb.theme === "gold"
          ? "rgba(255, 249, 235, 0.96)"
          : (lb.theme === "red"
            ? "rgba(255, 241, 238, 0.95)"
            : (lb.theme === "bypass" ? "rgba(237, 242, 255, 0.93)" : "rgba(255, 255, 255, 0.90)"));
        ctx.strokeStyle = lb.theme === "gold"
          ? "#e09226"
          : (lb.theme === "red"
            ? "rgba(217, 72, 59, 0.60)"
            : (lb.theme === "bypass" ? "rgba(54, 79, 199, 0.42)" : "rgba(12, 133, 153, 0.28)"));
        ctx.lineWidth = lb.theme === "gold" || lb.theme === "red" ? 1.45 : 1.0;
        ctx.beginPath();
        ctx.roundRect(bx, by, tw, th, 6);
        ctx.fill();
        ctx.stroke();

        ctx.fillStyle = lb.theme === "gold"
          ? "#9c5608"
          : (lb.theme === "red"
            ? "#b83428"
            : (lb.theme === "bypass"
              ? "#2b44a8"
              : (lb.theme === "dormant" ? "#5d7685" : "#0e3547")));
        ctx.textAlign = "center";
        ctx.fillText(lb.text, bx + tw * 0.5, by + 12.8);
        ctx.restore();

        if (lb.target) {
          this.pickZones.push({ kind: "rect", x: bx, y: by, w: tw, h: th, target: lb.target });
        }
      }

      // 5. 纯通用图例与右下动态比例尺
      this._drawSpatialScaleAndLegend(ctx, W, H, scale, effComp, compRankMap);

      // 6. 悬停即时详情浮窗
      if (this.hover) {
        this._drawSpatialHoverTooltip(ctx, W, H, cGeoms, doorHoverAnchors, compRankMap);
      }
    }

    _drawSpatialScaleAndLegend(ctx, W, H, scalePxPerM, effComp, compRankMap) {
      const niceMeters = [200, 500, 1000, 2000, 5000];
      let barM = 1000;
      for (const m of niceMeters) {
        const px = m * scalePxPerM;
        if (px >= 54 && px <= 150) {
          barM = m;
          break;
        }
        if (px < 54) barM = m;
      }
      const barPx = clamp(barM * scalePxPerM, 36, 170);
      const label = barM >= 1000 ? `${(barM / 1000).toFixed(barM % 1000 === 0 ? 0 : 1)} km` : `${barM} m`;

      const dockEl = (typeof document !== "undefined") ? document.querySelector(".hud-bottom") : null;
      const dockH = (dockEl && dockEl.offsetHeight > 40) ? dockEl.offsetHeight : 148;
      const rx = W - 20 - barPx - 24;
      const ry = H - dockH - 58;
      ctx.save();
      ctx.fillStyle = "rgba(255, 255, 255, 0.86)";
      ctx.strokeStyle = "rgba(18, 92, 120, 0.18)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(rx, ry, barPx + 24, 34, 8);
      ctx.fill();
      ctx.stroke();

      const lx0 = rx + 12;
      const ly = ry + 23;
      ctx.strokeStyle = "#0b5e73";
      ctx.lineWidth = 2.0;
      ctx.beginPath();
      ctx.moveTo(lx0, ly - 4);
      ctx.lineTo(lx0, ly);
      ctx.lineTo(lx0 + barPx, ly);
      ctx.lineTo(lx0 + barPx, ly - 4);
      ctx.stroke();

      ctx.fillStyle = "#123748";
      ctx.font = '650 10.5px Consolas,"Microsoft YaHei UI",monospace';
      ctx.textAlign = "center";
      const rankNum = effComp === null ? 0 : (compRankMap.get(effComp) || (effComp + 1));
      const scopeTxt = effComp === null ? `全部分组 · ${label}` : `分组 #${rankNum} · ${label}`;
      ctx.fillText(scopeTxt, lx0 + barPx * 0.5, ry + 13.5);
      ctx.restore();

      // 左下纯通用 2D 容器图例胶囊（动态位于 .hud-bottom 之上）
      const legendTxt = "▢ 容积容器（填色=水位）   ▬ 长条串联容器   ─→ 接触边界   ┄→ 旁路通道   ▢ 虚线=休眠空容器   ↗ 外部导出";
      const gx = 16;
      const gy = H - dockH - 52;
      ctx.save();
      ctx.font = '600 11px "Microsoft YaHei UI",sans-serif';
      const gw = Math.ceil(ctx.measureText(legendTxt).width) + 26;
      ctx.fillStyle = "rgba(255, 255, 255, 0.90)";
      ctx.strokeStyle = "rgba(18, 92, 120, 0.18)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(gx, gy, gw, 28, 8);
      ctx.fill();
      ctx.stroke();
      ctx.fillStyle = "#1f4557";
      ctx.fillText(legendTxt, gx + 13, gy + 18);
      ctx.restore();
    }

    _drawSpatialHoverTooltip(ctx, W, H, cGeoms, doorHoverAnchors, compRankMap) {
      const h = this.hover;
      if (!h || !this.scene) return;
      let ax = W * 0.5, ay = H * 0.5;
      let line1 = "", line2 = "";
      if (h.type === "container" && this.scene.containers[h.idx]) {
        const c = this.scene.containers[h.idx];
        const g = cGeoms[h.idx];
        if (!g) return;
        ax = g.cx;
        ay = g.cy;
        const compRank = compRankMap.get(c.component_id) || ((c.component_id || 0) + 1);
        line1 = `${c.name} · 分组 #${compRank}`;
        line2 = `水位 ${c.head_m.toFixed(2)} m · 蓄水 ${fmtVolShort(c.volume_m3)}`;
      } else if (h.type === "door" && this.scene.doors[h.idx]) {
        const d = this.scene.doors[h.idx];
        const pt = doorHoverAnchors.get(h.idx);
        if (!pt) return;
        ax = pt.x;
        ay = pt.y;
        const compRank = compRankMap.get(d.component_id) || ((d.component_id || 0) + 1);
        line1 = `${d.name} · 分组 #${compRank}`;
        line2 = `门槛 ${d.sill_m.toFixed(2)} m · 流量 ${d.flow_m3s.toFixed(2)} m³/s · 开度 ${d.conductance.toFixed(1)}`;
      } else {
        return;
      }

      const dockEl = (typeof document !== "undefined") ? document.querySelector(".hud-bottom") : null;
      const dockH = (dockEl && dockEl.offsetHeight > 40) ? dockEl.offsetHeight : 148;

      ctx.save();
      ctx.font = '700 11.5px "Microsoft YaHei UI",sans-serif';
      const w1 = ctx.measureText(line1).width;
      ctx.font = '500 11px Consolas,"Microsoft YaHei UI",monospace';
      const w2 = ctx.measureText(line2).width;
      const bw = Math.max(w1, w2) + 20;
      const bh = 42;
      const bx = clamp(ax + 14, 14, Math.max(14, W - bw - 14));
      const by = clamp(ay - bh - 10, 72, Math.max(72, H - dockH - 16 - bh));

      ctx.shadowColor = "rgba(14, 48, 66, 0.18)";
      ctx.shadowBlur = 14;
      ctx.fillStyle = "rgba(16, 43, 58, 0.93)";
      ctx.beginPath();
      ctx.roundRect(bx, by, bw, bh, 8);
      ctx.fill();
      ctx.shadowColor = "transparent";

      ctx.fillStyle = "#ffffff";
      ctx.font = '700 11.5px "Microsoft YaHei UI",sans-serif';
      ctx.fillText(line1, bx + 10, by + 17);
      ctx.fillStyle = "#a5e8f5";
      ctx.font = '500 11px Consolas,"Microsoft YaHei UI",monospace';
      ctx.fillText(line2, bx + 10, by + 33);
      ctx.restore();
    }

    _drawExportNode(ctx, box, door, ledger) {
      if (!door) return;
      const target = { type: "door", idx: door.idx };
      const sel = this._isSelected(target);
      const { rx, ry, rw, rh } = box;
      ctx.save();
      ctx.fillStyle = "#f7fcfd";
      ctx.strokeStyle = sel ? "#d98218" : "rgba(12,133,153,.32)";
      ctx.lineWidth = sel ? 2.0 : 1.2;
      ctx.beginPath();
      ctx.roundRect(rx, ry, rw, rh, 11);
      ctx.fill();
      ctx.stroke();

      ctx.fillStyle = "#103040";
      ctx.font = '700 12.5px "Microsoft YaHei UI",sans-serif';
      ctx.fillText("悬崖外部总出口", rx + 10, ry + 20);

      ctx.fillStyle = "#0b7b90";
      ctx.font = '600 11px Consolas,"Microsoft YaHei UI",monospace';
      ctx.fillText(`累计导出 ${fmtVolShort(ledger.island_export_m3)}`, rx + 10, ry + rh - 10);
      ctx.restore();

      this.pickZones.push({ kind: "rect", x: rx, y: ry, w: rw, h: rh, target });
    }
  }

  window.Container2DView = Container2DView;
})();
