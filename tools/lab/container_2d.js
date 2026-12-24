// 纯容器液态水独立调试台 · 2D 水网蓝图引擎（零外部依赖，支持双向倒流反转箭头、悬崖在途水与点击拾取）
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
        { doorIdx: 1, from: 1, to: 2 },
        { doorIdx: 2, from: 2, to: 3 },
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
      this.basinFilter = null;
      this.zoom = 1.0;
      this.panX = 0;
      this.panY = 0;
      this.drag = null;
      this.pickZones = [];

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

    setBasinFilter(basinId) {
      const next = (basinId === null || basinId === undefined || basinId === "" || basinId === "all")
        ? null
        : Number(basinId);
      const norm = (next !== null && Number.isInteger(next) && next >= 0) ? next : null;
      if (this.basinFilter === norm) return;
      this.basinFilter = norm;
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
      const prev = this.scene && this.scene.preset ? this.scene.preset.id : null;
      this.scene = scene;
      const cur = scene && scene.preset ? scene.preset.id : null;
      if (cur && cur !== prev) {
        if (!(scene && Array.isArray(scene.basins) && scene.basins.length > 1)) {
          this.basinFilter = null;
        }
        this.zoom = 1.0;
        this.panX = 0;
        this.panY = 0;
      }
      if (this.visible) this.render();
    }

    setSelection(sel) {
      this.selection = sel;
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
        if (mx >= z.x && mx <= z.x + z.w && my >= z.y && my <= z.y + z.h) {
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

      // 海盐白点阵工程水文蓝图底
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
        this._renderGeoWaterMap(ctx, W, H);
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

      // 1. 第1层：绘制连接通道线条与流向箭头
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
          this._drawDoorEdge(ctx, na, nb, this.scene.doors[e.doorIdx], e.alwaysLabel, e.curveOffsetY || 0, sy, edgePills);
        }
      }

      // 2. 第2层：绘制容器节点卡片
      for (const n of layout.nodes) {
        const box = nodeMap.get(n.special ? n.id : n.idx);
        if (n.special === "export") {
          this._drawExportNode(ctx, box, this.scene.doors[n.doorIdx], this.scene.ledger);
        } else {
          const c = this.scene.containers[n.idx];
          if (c) this._drawContainerNode(ctx, box, c);
        }
      }

      // 3. 第3层：在顶层绘制所有流量胶丸标签（避免被相邻节点卡片边缘遮挡）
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

    _drawDoorEdge(ctx, na, nb, door, alwaysLabel, curveOffsetY, sy, edgePills) {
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
          : (closed ? "悬崖口关闭" : `${absQ.toFixed(1)} m³/s`);
      } else if (closed) {
        label = alwaysLabel ? "开度 0" : "";
      } else if (alwaysLabel || sel) {
        label = absQ >= 0.05 ? `${door.name} ${absQ.toFixed(1)} m³/s` : `${door.name} (未越槛)`;
      } else if (absQ >= 25) {
        label = `${absQ.toFixed(1)} m³/s`;
      }

      const mx = Math.abs(curveOffsetY) > 1e-3 ? 0.25 * pts.x1 + 0.5 * cpx + 0.25 * pts.x2 : (pts.x1 + pts.x2) * 0.5;
      const my = Math.abs(curveOffsetY) > 1e-3 ? 0.25 * pts.y1 + 0.5 * cpy + 0.25 * pts.y2 : (pts.y1 + pts.y2) * 0.5;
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
    // 实岛真实地理坐标 2D 水网蓝图模式（自动等比框选、19 流域过滤、6x 缩放与智能去重标注）
    // -----------------------------------------------------------------------
    _renderGeoWaterMap(ctx, W, H) {
      const containers = this.scene.containers || [];
      const doors = this.scene.doors || [];
      const hasBasins = Array.isArray(this.scene.basins) && this.scene.basins.length > 1;
      let effBasin = (hasBasins && this.basinFilter !== null) ? this.basinFilter : null;
      if (effBasin !== null && !containers.some((c) => c.basin_id === effBasin)) {
        effBasin = null;
      }

      const visC = containers.map((c) => effBasin === null || c.basin_id === effBasin);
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
      const scale = Math.min(availW / spanX, availH / spanZ) * this.zoom;

      const worldCx = (minX + maxX) * 0.5;
      const worldCz = (minZ + maxZ) * 0.5;
      const islandCx = (allMinX + allMaxX) * 0.5;
      const islandCz = (allMinZ + allMaxZ) * 0.5;
      const screenCx = W * 0.5 + this.panX;
      const screenCy = safeTop + availH * 0.5 + this.panY;

      const toScreen = (xm, zm) => ({
        x: screenCx + (xm - worldCx) * scale,
        y: screenCy + (zm - worldCz) * scale
      });

      const screenPts = containers.map((c) =>
        (Number.isFinite(c.x_m) && Number.isFinite(c.z_m)) ? toScreen(c.x_m, c.z_m) : { x: screenCx, y: screenCy }
      );

      // 估算容器代表水面面积用于湖泊徽章尺寸分级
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

      const labelCandidates = [];
      const doorHoverAnchors = new Map();

      // 1. 绘制水网有向通道、岩溶暗河虚线弧、漫滩岸坎连接线与悬崖外排箭头
      for (let e = 0; e < doors.length; e++) {
        if (!visD[e]) continue;
        const d = doors[e];
        const pA = screenPts[d.a];
        if (!pA) continue;
        const target = { type: "door", idx: d.idx };
        const sel = this._isSelected(target);
        const hov = Boolean(this.hover && this.hover.type === "door" && this.hover.idx === d.idx);
        const q = d.flow_m3s;
        const absQ = Math.abs(q);
        const backflow = d.two_way && q < -1e-4;

        if (d.b < 0) {
          // 临空悬崖/岛缘出口外向箭头
          const cA = containers[d.a];
          let vx = (cA.x_m || 0) - islandCx;
          let vz = (cA.z_m || 0) - islandCz;
          const vlen = Math.hypot(vx, vz);
          if (vlen > 1e-3) { vx /= vlen; vz /= vlen; } else { vx = 0; vz = 1; }
          const lenPx = clamp(20 * Math.sqrt(this.zoom), 17, 34);
          const x2 = pA.x + vx * lenPx;
          const y2 = pA.y + vz * lenPx;
          const col = (sel || hov) ? "#d98218" : (absQ > 1e-3 ? "#0b7285" : "#8da2ae");

          ctx.save();
          ctx.strokeStyle = col;
          ctx.lineWidth = (sel || hov) ? 3.2 : 2.1;
          ctx.beginPath();
          ctx.moveTo(pA.x, pA.y);
          ctx.lineTo(x2, y2);
          ctx.stroke();

          const ang = Math.atan2(y2 - pA.y, x2 - pA.x);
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
            ctx.arc(x2, y2, 5.8, 0, Math.PI * 2);
            ctx.stroke();
          }
          ctx.restore();

          const mx = (pA.x + x2) * 0.5;
          const my = (pA.y + y2) * 0.5;
          doorHoverAnchors.set(d.idx, { x: x2, y: y2 });
          this.pickZones.push({ kind: "rect", x: x2 - 9, y: y2 - 9, w: 18, h: 18, target });
          this.pickZones.push({ kind: "rect", x: mx - 7, y: my - 7, w: 14, h: 14, target });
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

        const pB = screenPts[d.b];
        if (!pB) continue;
        const fromPt = backflow ? pB : pA;
        const toPt = backflow ? pA : pB;

        if (d.kind === "karst_bypass") {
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
          ctx.moveTo(mx + 4 * Math.cos(ang), my + 4 * Math.sin(ang));
          ctx.lineTo(mx - 5 * Math.cos(ang - 0.5), my - 5 * Math.sin(ang - 0.5));
          ctx.lineTo(mx - 5 * Math.cos(ang + 0.5), my - 5 * Math.sin(ang + 0.5));
          ctx.closePath();
          ctx.fill();
          ctx.restore();

          doorHoverAnchors.set(d.idx, { x: mx, y: my });
          this.pickZones.push({ kind: "rect", x: mx - 10, y: my - 10, w: 20, h: 20, target });
          if (sel || hov || this.zoom >= 1.7 || effBasin !== null) {
            labelCandidates.push({
              x: mx, y: my - 9,
              text: sel || hov ? `${d.name} · ${absQ.toFixed(1)}m³/s` : `暗河旁路 ${absQ.toFixed(1)}m³/s`,
              theme: (sel || hov) ? "gold" : "karst",
              priority: (sel || hov) ? 950 : 62,
              target
            });
          }
          continue;
        }

        if (d.kind === "floodplain_bank") {
          const sillLowered = Math.abs(d.sill_m - d.default_sill_m) > 0.05;
          const active = absQ > 1e-3 || sillLowered;
          const col = (sel || hov) ? "#d98218" : (active ? "#d9483b" : "rgba(128, 152, 166, 0.55)");

          ctx.save();
          ctx.strokeStyle = col;
          ctx.lineWidth = (sel || hov) ? 3.0 : (active ? 2.2 : 1.3);
          ctx.setLineDash([3, 3]);
          ctx.beginPath();
          ctx.moveTo(fromPt.x, fromPt.y);
          ctx.lineTo(toPt.x, toPt.y);
          ctx.stroke();
          ctx.restore();

          const mx = (fromPt.x + toPt.x) * 0.5;
          const my = (fromPt.y + toPt.y) * 0.5;
          doorHoverAnchors.set(d.idx, { x: mx, y: my });
          this.pickZones.push({ kind: "rect", x: mx - 8, y: my - 8, w: 16, h: 16, target });
          if (sel || hov || (active && absQ > 0.1)) {
            labelCandidates.push({
              x: mx, y: my - 9,
              text: `${d.name} (${d.sill_m.toFixed(1)}m)`,
              theme: (sel || hov) ? "gold" : "red",
              priority: (sel || hov) ? 950 : 180,
              target
            });
          }
          continue;
        }

        // 河槽主干/支流/出入湖有向线段
        const isMain = Boolean(containers[d.a] && containers[d.a].is_main_stem && containers[d.b] && containers[d.b].is_main_stem);
        const isEphemDry = Boolean(containers[d.a] && containers[d.a].is_ephemeral && absQ < 0.01);
        let col = isMain ? "#0b7285" : "#1598ad";
        if (sel || hov) col = "#d98218";
        else if (backflow) col = "#c97a16";
        else if (isEphemDry || absQ <= 1e-4) col = "rgba(130, 156, 170, 0.58)";

        const lw = (sel || hov)
          ? 3.8
          : (absQ <= 1e-4 ? 1.25 : clamp((isMain ? 2.1 : 1.45) + Math.log10(1 + absQ) * 0.95, 1.4, 4.8));

        ctx.save();
        ctx.strokeStyle = col;
        ctx.lineWidth = lw;
        ctx.lineCap = "round";
        if (isEphemDry) ctx.setLineDash([4, 4]);
        ctx.beginPath();
        ctx.moveTo(fromPt.x, fromPt.y);
        ctx.lineTo(toPt.x, toPt.y);
        ctx.stroke();
        ctx.setLineDash([]);

        const segLen = Math.hypot(toPt.x - fromPt.x, toPt.y - fromPt.y);
        if (segLen >= 13 && (absQ > 1e-4 || sel || hov)) {
          const mx = (fromPt.x + toPt.x) * 0.5;
          const my = (fromPt.y + toPt.y) * 0.5;
          const ang = Math.atan2(toPt.y - fromPt.y, toPt.x - fromPt.x);
          const ah = clamp(lw * 1.65, 4.2, 7.2);
          ctx.fillStyle = col;
          ctx.beginPath();
          ctx.moveTo(mx + ah * 0.55 * Math.cos(ang), my + ah * 0.55 * Math.sin(ang));
          ctx.lineTo(mx - ah * 0.65 * Math.cos(ang - 0.52), my - ah * 0.65 * Math.sin(ang - 0.52));
          ctx.lineTo(mx - ah * 0.65 * Math.cos(ang + 0.52), my - ah * 0.65 * Math.sin(ang + 0.52));
          ctx.closePath();
          ctx.fill();
        }
        ctx.restore();

        const mx = (fromPt.x + toPt.x) * 0.5;
        const my = (fromPt.y + toPt.y) * 0.5;
        doorHoverAnchors.set(d.idx, { x: mx, y: my });
        this.pickZones.push({ kind: "rect", x: mx - 7, y: my - 7, w: 14, h: 14, target });
        if (sel || hov) {
          labelCandidates.push({
            x: mx, y: my - 10,
            text: `${d.name} · ${q.toFixed(2)} m³/s`,
            theme: "gold",
            priority: 950,
            target
          });
        }
      }

      // 2. 绘制地理容器节点（先画河段节点与漫滩虚线框，最后置顶绘制湖盆徽章）
      const drawOrder = [];
      for (let i = 0; i < containers.length; i++) {
        if (visC[i]) drawOrder.push(i);
      }
      drawOrder.sort((a, b) => {
        const rank = (k) => k === "lake" ? 2 : (k === "floodplain" ? 1 : 0);
        return rank(containers[a].kind) - rank(containers[b].kind);
      });

      const zoomNodeScale = clamp(Math.pow(this.zoom, 0.25), 0.92, 1.45);
      for (const i of drawOrder) {
        const c = containers[i];
        const pt = screenPts[i];
        const target = { type: "container", idx: i };
        const sel = this._isSelected(target);
        const hov = Boolean(this.hover && this.hover.type === "container" && this.hover.idx === i);

        if (c.kind === "lake") {
          const r = clamp(Math.pow(maxAreas[i], 0.19) * 1.15 * zoomNodeScale, 7.5, 19.5);
          const overSpill = Boolean(c.threshold_active);
          ctx.save();
          ctx.shadowColor = "rgba(12, 92, 118, 0.18)";
          ctx.shadowBlur = (sel || hov) ? 12 : 6;
          ctx.fillStyle = overSpill ? "#e3f7fa" : "#f2fbfd";
          ctx.strokeStyle = (sel || hov) ? "#d98218" : (overSpill ? "#0c8599" : "#1971c2");
          ctx.lineWidth = (sel || hov) ? 2.6 : 1.75;
          ctx.beginPath();
          ctx.roundRect(pt.x - r * 1.15, pt.y - r * 0.88, r * 2.3, r * 1.76, r * 0.72);
          ctx.fill();
          ctx.stroke();
          ctx.shadowColor = "transparent";

          // 湖内液位填充
          const fillFrac = clamp(c.fill_ratio || 0.5, 0.15, 1.0);
          const fh = (r * 1.76 - 4) * fillFrac;
          ctx.fillStyle = overSpill ? "rgba(15, 156, 181, 0.42)" : "rgba(25, 113, 194, 0.30)";
          ctx.beginPath();
          ctx.roundRect(pt.x - r * 1.15 + 2, pt.y + r * 0.88 - 2 - fh, r * 2.3 - 4, fh, Math.min(r * 0.55, fh * 0.5));
          ctx.fill();

          ctx.fillStyle = (sel || hov) ? "#9c5608" : "#0b4f6c";
          ctx.font = '700 9.5px Consolas,"Microsoft YaHei UI",monospace';
          ctx.textAlign = "center";
          const shortId = `#${c.name.replace(/^[^#]*#/, "")}`;
          ctx.fillText(shortId, pt.x, pt.y + 3.2);
          ctx.restore();

          this.pickZones.push({
            kind: "rect",
            x: pt.x - r * 1.2,
            y: pt.y - r * 0.95,
            w: r * 2.4,
            h: r * 1.9,
            target
          });

          const lakePrio = (sel || hov) ? 980 : (110 + Math.log10(10 + maxAreas[i]) * 26);
          labelCandidates.push({
            x: pt.x,
            y: pt.y - r * 0.95 - 4,
            text: (sel || hov) ? `${c.name} · ${c.head_m.toFixed(1)}m (${fmtVolShort(c.volume_m3)})` : `${c.name} (${c.head_m.toFixed(0)}m)`,
            theme: (sel || hov) ? "gold" : "lake",
            priority: lakePrio,
            target
          });
        } else if (c.kind === "floodplain") {
          const woken = !c.dormant || c.threshold_active || c.volume_m3 > 0.5;
          const hw = (woken ? 10.5 : 8.5) * zoomNodeScale;
          const hh = (woken ? 7.2 : 5.8) * zoomNodeScale;
          ctx.save();
          ctx.fillStyle = woken ? "rgba(255, 232, 226, 0.94)" : "rgba(245, 249, 251, 0.85)";
          ctx.strokeStyle = (sel || hov) ? "#d98218" : (woken ? "#d9483b" : "rgba(120, 146, 160, 0.72)");
          ctx.lineWidth = (sel || hov) ? 2.4 : (woken ? 1.9 : 1.2);
          if (!woken && !sel && !hov) ctx.setLineDash([3, 2]);
          ctx.beginPath();
          ctx.roundRect(pt.x - hw, pt.y - hh, hw * 2, hh * 2, 4);
          ctx.fill();
          ctx.stroke();
          ctx.restore();

          this.pickZones.push({ kind: "rect", x: pt.x - hw - 3, y: pt.y - hh - 3, w: hw * 2 + 6, h: hh * 2 + 6, target });
          if (sel || hov || woken || this.zoom >= 1.9 || effBasin !== null) {
            labelCandidates.push({
              x: pt.x,
              y: pt.y - hh - 4,
              text: woken ? `★ ${c.name} · ${fmtVolShort(c.volume_m3)}` : `${c.name} (休眠)`,
              theme: (sel || hov) ? "gold" : (woken ? "red" : "dormant"),
              priority: (sel || hov) ? 980 : (woken ? 420 : 52),
              target
            });
          }
        } else {
          // 河段断面节点
          const r = ((c.is_main_stem ? 4.4 : 3.1) + ((sel || hov) ? 2.0 : 0)) * zoomNodeScale;
          ctx.save();
          ctx.fillStyle = (sel || hov) ? "#fff4e0" : (c.dormant ? "#e9f0f3" : (c.is_main_stem ? "#129ab0" : "#e3f6f9"));
          ctx.strokeStyle = (sel || hov) ? "#d98218" : (c.is_main_stem ? "#085f73" : "#0c8599");
          ctx.lineWidth = (sel || hov) ? 2.3 : 1.3;
          ctx.beginPath();
          ctx.arc(pt.x, pt.y, r, 0, Math.PI * 2);
          ctx.fill();
          ctx.stroke();
          ctx.restore();

          const hitR = Math.max(7.5, r + 3.5);
          this.pickZones.push({ kind: "rect", x: pt.x - hitR, y: pt.y - hitR, w: hitR * 2, h: hitR * 2, target });
          if (sel || hov || (c.is_main_stem && (this.zoom >= 2.1 || (effBasin !== null && this.zoom >= 1.3)))) {
            labelCandidates.push({
              x: pt.x,
              y: pt.y - r - 4,
              text: (sel || hov) ? `${c.name} · ${c.head_m.toFixed(1)}m` : c.name,
              theme: (sel || hov) ? "gold" : "normal",
              priority: (sel || hov) ? 980 : 40,
              target
            });
          }
        }
      }

      // 3. 智能防碰撞标注排布（按优先级贪心占格，缩放越大自动浮现越多细节）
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
            : (lb.theme === "karst" ? "rgba(237, 242, 255, 0.93)" : "rgba(255, 255, 255, 0.90)"));
        ctx.strokeStyle = lb.theme === "gold"
          ? "#e09226"
          : (lb.theme === "red"
            ? "rgba(217, 72, 59, 0.60)"
            : (lb.theme === "karst" ? "rgba(54, 79, 199, 0.42)" : "rgba(12, 133, 153, 0.28)"));
        ctx.lineWidth = lb.theme === "gold" || lb.theme === "red" ? 1.45 : 1.0;
        ctx.beginPath();
        ctx.roundRect(bx, by, tw, th, 6);
        ctx.fill();
        ctx.stroke();

        ctx.fillStyle = lb.theme === "gold"
          ? "#9c5608"
          : (lb.theme === "red"
            ? "#b83428"
            : (lb.theme === "karst"
              ? "#2b44a8"
              : (lb.theme === "dormant" ? "#5d7685" : "#0e3547")));
        ctx.textAlign = "center";
        ctx.fillText(lb.text, bx + tw * 0.5, by + 12.8);
        ctx.restore();

        if (lb.target) {
          this.pickZones.push({ kind: "rect", x: bx, y: by, w: tw, h: th, target: lb.target });
        }
      }

      // 4. 右下比例尺与图例条（滚轮缩放至 6x 实时联动）
      this._drawGeoScaleAndLegend(ctx, W, H, scale, effBasin);

      // 5. 悬停即时详情浮窗
      if (this.hover) {
        this._drawGeoHoverTooltip(ctx, W, H, screenPts, doorHoverAnchors);
      }
    }

    _drawGeoScaleAndLegend(ctx, W, H, scalePxPerM, effBasin) {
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
      const scopeTxt = effBasin === null ? `全岛 · ${label}` : `流域 #${effBasin + 1} · ${label}`;
      ctx.fillText(scopeTxt, lx0 + barPx * 0.5, ry + 13.5);
      ctx.restore();

      // 左下 2D 地理水网图例胶囊（置于底部时间坞之上，动态测量宽度杜绝截断）
      const legendTxt = "● 湖盆徽章   ─→ 干支流河段   ┄→ 岩溶暗河旁路   ▢ 休眠/唤醒漫滩   ↗ 临空崖口";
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

    _drawGeoHoverTooltip(ctx, W, H, screenPts, doorHoverAnchors) {
      const h = this.hover;
      if (!h || !this.scene) return;
      let ax = W * 0.5, ay = H * 0.5;
      let line1 = "", line2 = "";
      if (h.type === "container" && this.scene.containers[h.idx]) {
        const c = this.scene.containers[h.idx];
        const pt = screenPts[h.idx];
        if (!pt) return;
        ax = pt.x; ay = pt.y;
        const kindCn = c.kind === "lake" ? "天然湖盆" : (c.kind === "floodplain" ? "冲积漫滩" : (c.is_main_stem ? "主干河槽" : "支流河槽"));
        line1 = `${c.name} · ${kindCn} (流域 #${(c.basin_id || 0) + 1})`;
        line2 = `水位 ${c.head_m.toFixed(2)} m · 蓄水 ${fmtVolShort(c.volume_m3)}${c.dormant ? " · 休眠" : ""}`;
      } else if (h.type === "door" && this.scene.doors[h.idx]) {
        const d = this.scene.doors[h.idx];
        const pt = doorHoverAnchors.get(h.idx);
        if (!pt) return;
        ax = pt.x; ay = pt.y;
        line1 = `${d.name}`;
        line2 = `门槛 ${d.sill_m.toFixed(2)} m · 流量 ${d.flow_m3s.toFixed(2)} m³/s · 开度 ${d.conductance.toFixed(1)}`;
      } else {
        return;
      }

      ctx.save();
      ctx.font = '700 11.5px "Microsoft YaHei UI",sans-serif';
      const w1 = ctx.measureText(line1).width;
      ctx.font = '500 11px Consolas,"Microsoft YaHei UI",monospace';
      const w2 = ctx.measureText(line2).width;
      const bw = Math.max(w1, w2) + 20;
      const bh = 42;
      const bx = clamp(ax + 14, 14, Math.max(14, W - bw - 14));
      const by = clamp(ay - bh - 10, 72, Math.max(72, H - 156 - bh));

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
      ctx.fillText("离岛悬崖总出口", rx + 10, ry + 20);

      ctx.fillStyle = "#0b7b90";
      ctx.font = '600 11px Consolas,"Microsoft YaHei UI",monospace';
      ctx.fillText(`累计导出 ${fmtVolShort(ledger.island_export_m3)}`, rx + 10, ry + rh - 10);
      ctx.restore();

      this.pickZones.push({ kind: "rect", x: rx, y: ry, w: rw, h: rh, target });
    }
  }

  window.Container2DView = Container2DView;
})();
