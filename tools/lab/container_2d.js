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
      this.zoom = 1.0;
      this.panX = 0;
      this.panY = 0;
      this.drag = null;
      this.pickZones = [];

      this._bindEvents();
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
        const f = e.deltaY < 0 ? 1.08 : 0.925;
        this.zoom = clamp(this.zoom * f, 0.65, 2.0);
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
