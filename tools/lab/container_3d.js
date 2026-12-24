// 纯容器液态水独立调试台 · V4 纯抽象通用 3D 容器标高沙盘引擎
// 100% 数据驱动（零特定场景硬编码地形/造型、零外部依赖、纯水文容器与接触边界口径）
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

  // -------------------------------------------------------------------------
  // 1. 自动标高标尺与大落差断裂带映射（支持单连续区间与任意跨岛多段高差）
  // -------------------------------------------------------------------------
  function chooseNiceStep(span, targetTicks) {
    const raw = Math.max(1, span) / Math.max(2, targetTicks);
    const steps = [1, 2, 5, 10, 15, 20, 25, 50, 100, 200, 250, 500];
    for (const s of steps) {
      if (s >= raw * 0.82) return s;
    }
    return 500;
  }

  function buildElevationMapper(containers, doors) {
    const intervals = [];
    for (const c of containers) {
      const lo = Number.isFinite(c.bed_m) ? c.bed_m : 0;
      const hi = Number.isFinite(c.top_head_m) ? Math.max(lo + 0.2, c.top_head_m) : lo + 1;
      intervals.push({ lo, hi });
    }
    for (const d of doors) {
      if (Number.isFinite(d.sill_m)) {
        intervals.push({ lo: d.sill_m, hi: d.sill_m + 0.1 });
      }
      if (Number.isFinite(d.init_sill_m)) {
        intervals.push({ lo: d.init_sill_m, hi: d.init_sill_m + 0.1 });
      }
    }
    if (intervals.length === 0) {
      intervals.push({ lo: 0, hi: 10 });
    }
    intervals.sort((a, b) => a.lo - b.lo);

    // 先做紧邻聚合（间距 <= 80m 视为连续高程域），再检验是否真正需要高程断裂带
    const prelim = [{ rawLo: intervals[0].lo, rawHi: intervals[0].hi }];
    for (let i = 1; i < intervals.length; i++) {
      const cur = prelim[prelim.length - 1];
      if (intervals[i].lo - cur.rawHi <= 80.0) {
        cur.rawHi = Math.max(cur.rawHi, intervals[i].hi);
      } else {
        prelim.push({ rawLo: intervals[i].lo, rawHi: intervals[i].hi });
      }
    }

    const activeSpan = prelim.reduce((s, b) => s + Math.max(2, b.rawHi - b.rawLo), 0);
    const merged = [Object.assign({}, prelim[0])];
    for (let i = 1; i < prelim.length; i++) {
      const prev = merged[merged.length - 1];
      const gap = prelim[i].rawLo - prev.rawHi;
      // 仅当空白高差远超有效容器高度（例如跨浮空岛 500m 落差）时才启用分段断裂标尺
      if (gap > 90.0 && gap > activeSpan * 1.05) {
        merged.push(Object.assign({}, prelim[i]));
      } else {
        prev.rawHi = Math.max(prev.rawHi, prelim[i].rawHi);
      }
    }

    const bandCount = merged.length;
    const totalVisY = bandCount > 1 ? 10.6 : 9.6;
    const breakVisGap = bandCount > 1 ? 2.25 : 0.0;
    const usableVisY = Math.max(4.0, totalVisY - (bandCount - 1) * breakVisGap);

    const spans = merged.map((b) => Math.max(4.0, b.rawHi - b.rawLo));
    const sumSpans = spans.reduce((a, b) => a + b, 0);
    const rawShares = spans.map((sp) => Math.max(2.7, (sp / sumSpans) * usableVisY));
    const shareSum = rawShares.reduce((a, b) => a + b, 0);

    let yCursor = 0.0;
    const bands = [];
    const breaks = [];

    for (let i = 0; i < bandCount; i++) {
      const b = merged[i];
      const rawSpan = Math.max(2.0, b.rawHi - b.rawLo);
      const tickStep = chooseNiceStep(rawSpan, bandCount > 1 ? 4 : 8);
      const lo = Math.floor(b.rawLo);
      const hi = Math.ceil(b.rawHi + Math.max(0.8, rawSpan * 0.04));
      const visH = (rawShares[i] / shareSum) * usableVisY;
      const y0 = yCursor;
      const y1 = yCursor + visH;

      const ticks = [];
      const firstTick = Math.ceil(lo / tickStep) * tickStep;
      for (let t = firstTick; t <= hi + 1e-6; t += tickStep) {
        if (t >= lo - 1e-6 && t <= hi + 1e-6) {
          ticks.push(t);
        }
      }

      bands.push({
        rawLo: b.rawLo,
        rawHi: b.rawHi,
        lo,
        hi: Math.max(lo + 1, hi),
        y0,
        y1,
        tickStep,
        ticks
      });

      yCursor = y1;
      if (i < bandCount - 1) {
        const nextRawLo = merged[i + 1].rawLo;
        const approxDrop = Math.max(
          50,
          Math.round((nextRawLo - b.rawLo) / 25) * 25
        );
        breaks.push({
          h0: hi,
          h1: Math.floor(nextRawLo),
          y0: y1,
          y1: y1 + breakVisGap,
          yMid: y1 + breakVisGap * 0.5,
          dropLabel: `// ${approxDrop}m 落差`
        });
        yCursor += breakVisGap;
      }
    }

    const elevToY = (h) => {
      if (!Number.isFinite(h)) return 0;
      if (h <= bands[0].lo) {
        const b0 = bands[0];
        const slope = (b0.y1 - b0.y0) / Math.max(1, b0.hi - b0.lo);
        return b0.y0 + (h - b0.lo) * slope;
      }
      for (let i = 0; i < bands.length; i++) {
        const b = bands[i];
        if (h <= b.hi || i === bands.length - 1) {
          const t = (h - b.lo) / Math.max(1e-3, b.hi - b.lo);
          return b.y0 + t * (b.y1 - b.y0);
        }
        const nb = bands[i + 1];
        if (h < nb.lo) {
          const gt = (h - b.hi) / Math.max(1e-3, nb.lo - b.hi);
          return lerp(b.y1, nb.y0, clamp(gt, 0, 1));
        }
      }
      return bands[bands.length - 1].y1;
    };

    const bandOfElev = (h) => {
      for (let i = 0; i < bands.length; i++) {
        if (h <= bands[i].hi + 20 || i === bands.length - 1) return i;
      }
      return 0;
    };

    return {
      bands,
      breaks,
      gridY: bands[0].y0,
      topY: bands[bands.length - 1].y1,
      elevToY,
      bandOfElev
    };
  }

  // -------------------------------------------------------------------------
  // 2. 基于 knots 真实折线表解析每个容器截面收放曲线与归一化尺寸
  // -------------------------------------------------------------------------
  function buildVesselProfiles(containers, doors, visibleMask) {
    const isVis = (i) => !visibleMask || Boolean(visibleMask[i]);
    let visibleCount = 0;
    let hasWorldCoords = false;
    for (let i = 0; i < containers.length; i++) {
      if (isVis(i)) {
        visibleCount++;
        if (Number.isFinite(containers[i].x_m) && Number.isFinite(containers[i].z_m)) {
          hasWorldCoords = true;
        }
      }
    }
    const largeGeoMode = hasWorldCoords && (visibleCount > 24 || containers.length > 24);
    const densityScale = largeGeoMode
      ? clamp(Math.sqrt(16.0 / Math.max(6, visibleCount)), 0.24, 0.86)
      : 1.0;

    const doorDeg = new Array(containers.length).fill(0);
    const adjList = containers.map(() => []);
    for (const d of doors) {
      if (d.a >= 0 && d.a < containers.length && isVis(d.a)) {
        doorDeg[d.a]++;
        if (d.b >= 0 && d.b < containers.length && isVis(d.b)) {
          doorDeg[d.b]++;
          adjList[d.a].push(d.b);
          adjList[d.b].push(d.a);
        }
      }
    }

    const rawProfiles = containers.map((c) => {
      const knots = Array.isArray(c.knots) && c.knots.length >= 2
        ? c.knots
        : [[0, c.bed_m, Math.max(1, c.rain_area_m2 || 100)], [Math.max(1, c.capacity_m3 || 100), Math.max(c.bed_m + 1, c.top_head_m), Math.max(1, c.rain_area_m2 || 100)]];
      const n = knots.length;
      const areas = new Array(n).fill(1);

      for (let k = 1; k < n; k++) {
        if (knots[k][2] > 0) {
          areas[k] = knots[k][2];
        } else {
          const dv = Math.max(1e-6, knots[k][0] - knots[k - 1][0]);
          const dh = Math.max(1e-4, knots[k][1] - knots[k - 1][1]);
          areas[k] = dv / dh;
        }
      }

      if (knots[0][2] > 0) {
        areas[0] = knots[0][2];
      } else {
        let m = 1;
        while (m < n - 1 && knots[m][1] - knots[0][1] < 1e-4) m++;
        const segMean = Math.max(1e-6, knots[m][0] - knots[0][0]) / Math.max(1e-4, knots[m][1] - knots[0][1]);
        const totalH = Math.max(1e-3, knots[n - 1][1] - knots[0][1]);
        if (knots[m][2] > 0 && knots[m][1] - knots[0][1] < totalH * 0.02) {
          areas[0] = knots[m][2];
        } else {
          areas[0] = Math.min(areas[m], segMean);
        }
      }

      let maxArea = 1e-4;
      for (const a of areas) {
        if (a > maxArea) maxArea = a;
      }

      const knotRatios = knots.map((pt, k) => ({
        vol: pt[0],
        head: pt[1],
        area: areas[k],
        ratio: clamp(Math.sqrt(areas[k] / maxArea), 0.48, 1.0)
      }));

      // 提取视觉可见折点环（过滤紧贴底面 <7% 高度的薄水膜折点，避免折线重叠）
      const totalH = Math.max(1e-3, knots[n - 1][1] - knots[0][1]);
      const visRings = [knotRatios[0]];
      for (let k = 1; k < n - 1; k++) {
        const prevRing = visRings[visRings.length - 1];
        const distPrev = (knotRatios[k].head - prevRing.head) / totalH;
        const distTop = (knotRatios[n - 1].head - knotRatios[k].head) / totalH;
        if (distPrev >= 0.12 && distTop >= 0.12) {
          visRings.push(knotRatios[k]);
        }
      }
      visRings.push(knotRatios[n - 1]);

      const ratioAtHead = (h) => {
        if (h <= knotRatios[0].head) return knotRatios[0].ratio;
        const last = knotRatios[knotRatios.length - 1];
        if (h >= last.head) return last.ratio;
        for (let k = 0; k < knotRatios.length - 1; k++) {
          const a = knotRatios[k], b = knotRatios[k + 1];
          if (h >= a.head && h <= b.head) {
            const t = (h - a.head) / Math.max(1e-5, b.head - a.head);
            return lerp(a.ratio, b.ratio, t);
          }
        }
        return last.ratio;
      };

      return {
        maxArea,
        sqrtMax: Math.sqrt(maxArea),
        knotRatios,
        visRings,
        ratioAtHead
      };
    });

    const refSqrts = rawProfiles
      .filter((_, i) => isVis(i) && !containers[i].is_movable && doorDeg[i] > 0)
      .map((p) => p.sqrtMax)
      .sort((a, b) => a - b);
    const medianSqrt = refSqrts.length > 0
      ? refSqrts[Math.floor(refSqrts.length * 0.5)]
      : Math.max(1, rawProfiles[0] ? rawProfiles[0].sqrtMax : 10);

    return rawProfiles.map((p, i) => {
      const c = containers[i];
      const norm = clamp(2.42 * Math.pow(p.sqrtMax / Math.max(1e-3, medianSqrt), 0.24), 1.02, 3.75);

      let maxNeighborArea = p.maxArea;
      for (const nb of adjList[i]) {
        if (rawProfiles[nb].maxArea > maxNeighborArea) {
          maxNeighborArea = rawProfiles[nb].maxArea;
        }
      }
      const isNarrowChannel = !c.is_movable && doorDeg[i] >= 1 && p.maxArea < maxNeighborArea * 0.30;
      let tw = isNarrowChannel ? norm * 1.16 : (c.is_movable ? Math.min(1.22, norm) : norm * 1.08);
      let td = isNarrowChannel ? norm * 0.78 : (c.is_movable ? Math.min(1.22, norm) : norm * 0.90);

      const wMeters = (Number.isFinite(c.width_m) && c.width_m > 0)
        ? c.width_m
        : Math.sqrt(Math.max(1, p.maxArea) * 0.05);
      const segWidth = clamp(
        (0.24 + Math.pow(wMeters, 0.36) * 0.15) * Math.max(0.68, densityScale * 1.45),
        0.24,
        0.90
      );

      if (largeGeoMode) {
        if (c.has_segment) {
          tw = segWidth;
          td = segWidth;
        } else {
          tw = Math.max(0.32, norm * densityScale * 1.20);
          td = Math.max(0.28, norm * densityScale * 1.08);
        }
      }

      return {
        maxArea: p.maxArea,
        tw,
        td,
        segWidth,
        bw: tw * p.knotRatios[0].ratio,
        bd: td * p.knotRatios[0].ratio,
        isNarrowChannel: largeGeoMode ? Boolean(c.has_segment) : isNarrowChannel,
        knotRatios: p.knotRatios,
        visRings: p.visRings,
        ratioAtHead: p.ratioAtHead
      };
    });
  }

  // -------------------------------------------------------------------------
  // 3. 纯拓扑 + 高程分层通用自动 (x, z) 平面布局算法（预留真实世界 x_m, z_m 直通入口）
  // -------------------------------------------------------------------------
  function computeAutoLayout(scene, profiles, visibleMask) {
    const containers = scene.containers || [];
    const doors = scene.doors || [];
    const pumps = scene.pumps || [];
    const N = containers.length;
    const coords = new Array(N);
    const isVis = (i) => !visibleMask || Boolean(visibleMask[i]);

    if (N === 0) {
      return { coords: [], bounds: { minX: -8, maxX: 8, minZ: -6, maxZ: 6 }, subsurface: [] };
    }

    // 识别纯地下下渗目标容器（无接触门、无泵连接、非移动容器、有上游容器 seep_target 指向它）
    const doorDeg = new Array(N).fill(0);
    const pumpDeg = new Array(N).fill(0);
    const seepParents = Array.from({ length: N }, () => []);

    for (const d of doors) {
      if (d.a >= 0 && d.a < N) doorDeg[d.a]++;
      if (d.b >= 0 && d.b < N) doorDeg[d.b]++;
    }
    for (const p of pumps) {
      if (p.pump_src >= 0 && p.pump_src < N) pumpDeg[p.pump_src]++;
      if (p.pump_dst >= 0 && p.pump_dst < N) pumpDeg[p.pump_dst]++;
    }
    for (let i = 0; i < N; i++) {
      const st = containers[i].seep_target;
      if (st >= 0 && st < N && st !== i) {
        seepParents[st].push(i);
      }
    }

    const isSubsurface = containers.map((c, i) =>
      doorDeg[i] === 0 && pumpDeg[i] === 0 && !c.is_movable && seepParents[i].length > 0
    );

    // 入口 A：场景自带平面空间坐标 (x_m, z_m)，按当前可见连通分组等比居中映射（同步映射长条起止端点 x0_m..z1_m）
    const visSurface = containers.filter((_, i) => isVis(i) && !isSubsurface[i]);
    const withWorldXZ = visSurface.filter((c) => Number.isFinite(c.x_m) && Number.isFinite(c.z_m));
    if (withWorldXZ.length > 0 && withWorldXZ.length >= visSurface.length) {
      let minXm = Infinity, maxXm = -Infinity, minZm = Infinity, maxZm = -Infinity;
      for (const c of withWorldXZ) {
        if (c.x_m < minXm) minXm = c.x_m;
        if (c.x_m > maxXm) maxXm = c.x_m;
        if (c.z_m < minZm) minZm = c.z_m;
        if (c.z_m > maxZm) maxZm = c.z_m;
        if (c.has_segment && Number.isFinite(c.x0_m) && Number.isFinite(c.z0_m) &&
            Number.isFinite(c.x1_m) && Number.isFinite(c.z1_m)) {
          minXm = Math.min(minXm, c.x0_m, c.x1_m);
          maxXm = Math.max(maxXm, c.x0_m, c.x1_m);
          minZm = Math.min(minZm, c.z0_m, c.z1_m);
          maxZm = Math.max(maxZm, c.z0_m, c.z1_m);
        }
      }
      const cxm = (minXm + maxXm) * 0.5;
      const czm = (minZm + maxZm) * 0.5;
      const spanM = Math.max(200.0, maxXm - minXm, (maxZm - minZm) * 1.35);
      const scaleM = 19.5 / spanM;
      const rawSegs = new Array(N).fill(null);
      for (let i = 0; i < N; i++) {
        const ci = containers[i];
        if (!isSubsurface[i] && Number.isFinite(ci.x_m) && Number.isFinite(ci.z_m)) {
          coords[i] = {
            x: (ci.x_m - cxm) * scaleM,
            z: (ci.z_m - czm) * scaleM
          };
          if (ci.has_segment && Number.isFinite(ci.x0_m) && Number.isFinite(ci.z0_m) &&
              Number.isFinite(ci.x1_m) && Number.isFinite(ci.z1_m)) {
            rawSegs[i] = {
              p0: { x: (ci.x0_m - cxm) * scaleM, z: (ci.z0_m - czm) * scaleM },
              p1: { x: (ci.x1_m - cxm) * scaleM, z: (ci.z1_m - czm) * scaleM }
            };
          }
        } else if (!isSubsurface[i]) {
          coords[i] = { x: 0, z: 0 };
        }
      }
      placeSubsurfaceBeneathParents(containers, profiles, isSubsurface, seepParents, coords);
      return finalizeLayoutBounds(coords, profiles, isSubsurface, seepParents, visibleMask, rawSegs);
    }

    // 入口 B：纯拓扑与标高通用自动布局
    const surfaceNodes = [];
    for (let i = 0; i < N; i++) {
      if (!isSubsurface[i]) surfaceNodes.push(i);
    }

    const undirected = Array.from({ length: N }, () => new Set());
    for (const d of doors) {
      if (d.a >= 0 && d.b >= 0 && !isSubsurface[d.a] && !isSubsurface[d.b]) {
        undirected[d.a].add(d.b);
        undirected[d.b].add(d.a);
      }
    }
    for (const p of pumps) {
      if (p.pump_src >= 0 && p.pump_dst >= 0 && !isSubsurface[p.pump_src] && !isSubsurface[p.pump_dst]) {
        undirected[p.pump_src].add(p.pump_dst);
        undirected[p.pump_dst].add(p.pump_src);
      }
    }

    const visited = new Array(N).fill(false);
    const comps = [];
    for (const u of surfaceNodes) {
      if (visited[u]) continue;
      const comp = [];
      const q = [u];
      visited[u] = true;
      while (q.length > 0) {
        const cur = q.shift();
        comp.push(cur);
        for (const nb of undirected[cur]) {
          if (!visited[nb]) {
            visited[nb] = true;
            q.push(nb);
          }
        }
      }
      comps.push(comp);
    }

    comps.sort((a, b) => {
      if (b.length !== a.length) return b.length - a.length;
      const maxA = Math.max(...a.map((i) => containers[i].top_head_m));
      const maxB = Math.max(...b.map((i) => containers[i].top_head_m));
      return maxB - maxA;
    });

    // 主连通子图布局
    layoutMainComponent(comps[0], containers, doors, profiles, coords);

    // 若存在独立辅助连通分量（如独立封闭移动容器、独立小坡面测试单元），按标高由后向前排在左翼洁净通道
    if (comps.length > 1) {
      let mainMinX = Infinity;
      for (const u of comps[0]) {
        mainMinX = Math.min(mainMinX, coords[u].x - profiles[u].tw * 0.5);
      }
      const flankX = Math.min(-8.8, mainMinX - 2.3);
      const auxComps = comps.slice(1).sort((a, b) => {
        const bedA = Math.max(...a.map((i) => containers[i].bed_m));
        const bedB = Math.max(...b.map((i) => containers[i].bed_m));
        return bedB - bedA;
      });

      const totalAuxNodes = auxComps.reduce((s, c) => s + c.length, 0);
      let zCursor = totalAuxNodes <= 3 ? -2.4 : -4.5;
      for (const comp of auxComps) {
        const sorted = comp.slice().sort((a, b) => containers[b].bed_m - containers[a].bed_m);
        if (sorted.length === 1) {
          coords[sorted[0]] = { x: flankX, z: zCursor };
          zCursor += Math.max(3.6, profiles[sorted[0]].td + 2.4);
        } else {
          const baseZ = Math.max(zCursor, 3.6);
          sorted.forEach((u, idx) => {
            coords[u] = {
              x: flankX + idx * 2.2,
              z: baseZ + idx * 0.9
            };
          });
          zCursor = baseZ + 3.2;
        }
      }
    }

    // 地下下渗容器自动对齐到对应地表父容器正下方
    placeSubsurfaceBeneathParents(containers, profiles, isSubsurface, seepParents, coords);

    return finalizeLayoutBounds(coords, profiles, isSubsurface, seepParents);
  }

  function layoutMainComponent(comp, containers, doors, profiles, coords) {
    if (!comp || comp.length === 0) return;
    if (comp.length === 1) {
      coords[comp[0]] = { x: 0, z: 0 };
      return;
    }
    if (comp.length === 2) {
      const sorted = comp.slice().sort((a, b) => containers[b].bed_m - containers[a].bed_m);
      coords[sorted[0]] = { x: -4.3, z: -0.7 };
      coords[sorted[1]] = { x: 4.3, z: 0.7 };
      return;
    }

    const inComp = new Set(comp);
    const compDoors = doors.filter((d) => inComp.has(d.a) && inComp.has(d.b));

    // 1. 将近同标高双向连通容器（two_way 且底高差 <= 10m）聚为同行水平伙伴簇
    const parentUF = new Map();
    for (const u of comp) parentUF.set(u, u);
    const findUF = (x) => {
      let r = x;
      while (parentUF.get(r) !== r) r = parentUF.get(r);
      let cur = x;
      while (cur !== r) {
        const nxt = parentUF.get(cur);
        parentUF.set(cur, r);
        cur = nxt;
      }
      return r;
    };
    const unionUF = (a, b) => {
      const ra = findUF(a), rb = findUF(b);
      if (ra !== rb) parentUF.set(rb, ra);
    };

    const twoWayAdj = new Map();
    for (const u of comp) twoWayAdj.set(u, []);
    for (const d of compDoors) {
      if (d.two_way && Math.abs(containers[d.a].bed_m - containers[d.b].bed_m) <= 10.0) {
        unionUF(d.a, d.b);
        twoWayAdj.get(d.a).push(d.b);
        twoWayAdj.get(d.b).push(d.a);
      }
    }

    const clusterMap = new Map();
    for (const u of comp) {
      const r = findUF(u);
      if (!clusterMap.has(r)) clusterMap.set(r, []);
      clusterMap.get(r).push(u);
    }

    // 对每个双向伙伴簇内部按链顺序排好左 -> 右顺序
    for (const [r, members] of clusterMap.entries()) {
      if (members.length <= 1) continue;
      // 优先让拥有下游单向出流的枢纽节点排在左侧（靠近核心流路）
      const outWeight = (u) => compDoors
        .filter((d) => !d.two_way && d.a === u && findUF(d.b) !== r)
        .reduce((s, d) => s + Math.max(1, d.default_conductance || d.conductance || 1), 0);
      const endpoints = members.filter((u) => (twoWayAdj.get(u) || []).length <= 1);
      endpoints.sort((a, b) => (outWeight(b) - outWeight(a)) || (profiles[b].maxArea - profiles[a].maxArea));
      const start = endpoints[0] !== undefined ? endpoints[0] : members[0];
      const ordered = [];
      const seen = new Set([start]);
      const q = [start];
      while (q.length > 0) {
        const cur = q.shift();
        ordered.push(cur);
        for (const nb of twoWayAdj.get(cur) || []) {
          if (!seen.has(nb)) {
            seen.add(nb);
            q.push(nb);
          }
        }
      }
      for (const m of members) {
        if (!seen.has(m)) ordered.push(m);
      }
      clusterMap.set(r, ordered);
    }

    // 2. 构建簇间有向图（高 -> 低）
    const clusterIds = Array.from(clusterMap.keys());
    const cOut = new Map();
    const cIn = new Map();
    const pairCond = new Map();
    for (const cid of clusterIds) {
      cOut.set(cid, new Set());
      cIn.set(cid, new Set());
    }

    const clusterBed = (cid) => {
      const ms = clusterMap.get(cid);
      return ms.reduce((s, u) => s + containers[u].bed_m, 0) / ms.length;
    };

    for (const d of compDoors) {
      const ca = findUF(d.a), cb = findUF(d.b);
      if (ca === cb) continue;
      let from = ca, to = cb;
      if (d.two_way && containers[d.b].bed_m > containers[d.a].bed_m + 0.5) {
        from = cb;
        to = ca;
      } else if (!d.two_way && clusterBed(ca) < clusterBed(cb) - 15.0) {
        from = cb;
        to = ca;
      }
      cOut.get(from).add(to);
      cIn.get(to).add(from);
      const key = `${from}->${to}`;
      const kVal = Math.max(0.5, d.default_conductance || d.conductance || 1.0);
      pairCond.set(key, (pairCond.get(key) || 0) + kVal);
    }

    // 识别侧向末端支槽（仅 1 个上游簇、0 个下游容器簇，但上游簇还有其它下游支路）与高位单源头（汇入多节点平水簇）
    const rightSatellites = new Map(); // parentCid -> [satCid...]
    const leftHeadwaters = new Map();  // targetCid -> [srcCid...]
    const attached = new Set();

    for (const cid of clusterIds) {
      const members = clusterMap.get(cid);
      if (members.length !== 1) continue;
      const ins = Array.from(cIn.get(cid));
      const outs = Array.from(cOut.get(cid));
      if (ins.length === 1 && outs.length === 0) {
        const p = ins[0];
        if (cOut.get(p).size >= 2) {
          if (!rightSatellites.has(p)) rightSatellites.set(p, []);
          rightSatellites.get(p).push(cid);
          attached.add(cid);
        }
      } else if (ins.length === 0 && outs.length === 1) {
        const t = outs[0];
        if ((clusterMap.get(t) || []).length >= 2) {
          if (!leftHeadwaters.has(t)) leftHeadwaters.set(t, []);
          leftHeadwaters.get(t).push(cid);
          attached.add(cid);
        }
      }
    }

    // 3. 对核心 DAG 簇做最长路径拓扑分层（高程由后 -Z 向前 +Z 递进）
    const coreCids = clusterIds
      .filter((cid) => !attached.has(cid))
      .sort((a, b) => clusterBed(b) - clusterBed(a));

    const rank = new Map();
    for (const cid of coreCids) rank.set(cid, 0);
    for (let pass = 0; pass < coreCids.length; pass++) {
      let updated = false;
      for (const u of coreCids) {
        const ru = rank.get(u);
        for (const v of cOut.get(u)) {
          if (attached.has(v)) continue;
          if (clusterBed(u) >= clusterBed(v) - 2.0 && rank.get(v) < ru + 1) {
            rank.set(v, ru + 1);
            updated = true;
          }
        }
      }
      if (!updated) break;
    }

    let maxRank = 0;
    for (const r of rank.values()) {
      if (r > maxRank) maxRank = r;
    }

    // 追踪最大导水能力核心流路，其余低导水旁路分列左翼 (-X)
    const trunkSet = new Set();
    if (coreCids.length > 0) {
      const topCids = coreCids.filter((c) => rank.get(c) === 0);
      topCids.sort((a, b) => (clusterMap.get(b).length - clusterMap.get(a).length) || (clusterBed(b) - clusterBed(a)));
      let cur = topCids[0] !== undefined ? topCids[0] : coreCids[0];
      trunkSet.add(cur);
      const guard = new Set([cur]);
      while (cur !== undefined) {
        let bestNext = undefined;
        let bestScore = -1;
        for (const v of cOut.get(cur)) {
          if (attached.has(v) || guard.has(v)) continue;
          const score = (pairCond.get(`${cur}->${v}`) || 0) + (cOut.get(v).size > 0 ? 5.0 : 0);
          if (score > bestScore) {
            bestScore = score;
            bestNext = v;
          }
        }
        if (bestNext === undefined) break;
        trunkSet.add(bestNext);
        guard.add(bestNext);
        cur = bestNext;
      }
    }

    const layers = Array.from({ length: maxRank + 1 }, () => []);
    for (const cid of coreCids) {
      layers[rank.get(cid)].push(cid);
    }

    const zSpan = clamp(maxRank * 2.45, 7.2, 11.8);
    const zStart = -zSpan * 0.5;
    const zStep = maxRank > 0 ? zSpan / maxRank : 0;

    for (let r = 0; r <= maxRank; r++) {
      const rowCids = layers[r];
      if (rowCids.length === 0) continue;
      const rowZ = zStart + r * zStep;
      const rFrac = maxRank > 0 ? r / maxRank : 0.5;
      // 核心流路平滑自左向右推进，确保全景与正侧剖视（看高程）各阶梯容器自然展开不重叠
      const trunkSpan = maxRank <= 5 ? 3.2 : 1.8;
      const trunkCenterX = lerp(-trunkSpan, trunkSpan * 0.65, rFrac);

      rowCids.sort((a, b) => {
        const ta = trunkSet.has(a) ? 1 : 0;
        const tb = trunkSet.has(b) ? 1 : 0;
        return ta - tb; // 非核心旁路排左侧 (-X)，核心流路居中偏右
      });

      let nonTrunkIdx = 0;
      for (const cid of rowCids) {
        const members = clusterMap.get(cid);
        const isTrunk = trunkSet.has(cid);
        const baseX = isTrunk ? trunkCenterX : (trunkCenterX - 5.8 - nonTrunkIdx * 3.8);
        if (!isTrunk) nonTrunkIdx++;

        // 先放置左侧高位源头（若有）
        const heads = leftHeadwaters.get(cid) || [];
        let leftCursorX = baseX - profiles[members[0]].tw * 0.5;
        for (const hCid of heads) {
          const hu = clusterMap.get(hCid)[0];
          const gap = 2.1 + profiles[hu].tw * 0.5;
          coords[hu] = { x: leftCursorX - gap, z: rowZ - 0.15 };
          leftCursorX = coords[hu].x - profiles[hu].tw * 0.5;
        }

        // 放置当前簇内节点（单个或水平双向伙伴串）
        let cursorX = baseX;
        for (let mIdx = 0; mIdx < members.length; mIdx++) {
          const u = members[mIdx];
          if (mIdx > 0) {
            const prev = members[mIdx - 1];
            cursorX += (profiles[prev].tw + profiles[u].tw) * 0.5 + 1.45;
          }
          coords[u] = { x: cursorX, z: rowZ };
        }

        // 放置右侧横向分流支槽卫星（若有）
        const sats = rightSatellites.get(cid) || [];
        for (const sCid of sats) {
          const su = clusterMap.get(sCid)[0];
          const prevRight = cursorX + profiles[members[members.length - 1]].tw * 0.5;
          cursorX = prevRight + profiles[su].tw * 0.5 + 2.15;
          coords[su] = { x: cursorX, z: rowZ };
        }
      }
    }

    // 4. 同层横向防碰撞微调（仅排斥同一行近同 Z 容器，绝不把上下游相邻层推成折线锯齿）
    for (let iter = 0; iter < 12; iter++) {
      for (let i = 0; i < comp.length; i++) {
        for (let j = i + 1; j < comp.length; j++) {
          const u = comp[i], v = comp[j];
          const pu = coords[u], pv = coords[v];
          if (!pu || !pv) continue;
          const minDx = (profiles[u].tw + profiles[v].tw) * 0.5 + 1.35;
          const dx = pv.x - pu.x;
          const dz = pv.z - pu.z;
          if (Math.abs(dz) < 0.65 && Math.abs(dx) < minDx) {
            const pushX = (minDx - Math.abs(dx)) * 0.52;
            if (dx >= 0) {
              pu.x -= pushX;
              pv.x += pushX;
            } else {
              pu.x += pushX;
              pv.x -= pushX;
            }
          }
        }
      }
    }
  }

  function placeSubsurfaceBeneathParents(containers, profiles, isSubsurface, seepParents, coords) {
    for (let i = 0; i < containers.length; i++) {
      if (!isSubsurface[i]) continue;
      const parents = seepParents[i].filter((p) => Boolean(coords[p]));
      if (parents.length === 0) {
        coords[i] = { x: 0, z: 0 };
        continue;
      }
      // 选面积/容量最大的主渗流父容器，严格置于其正下方同一 (x, z)
      parents.sort((a, b) => profiles[b].maxArea - profiles[a].maxArea);
      const primary = parents[0];
      coords[i] = { x: coords[primary].x, z: coords[primary].z };
    }
  }

  function finalizeLayoutBounds(coords, profiles, isSubsurface, seepParents, visibleMask, rawSegs) {
    const isVis = (i) => !visibleMask || Boolean(visibleMask[i]);
    let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
    for (let i = 0; i < coords.length; i++) {
      if (!isVis(i)) continue;
      const p = coords[i];
      if (!p) continue;
      const hw = profiles[i].tw * 0.5;
      const hd = profiles[i].td * 0.5;
      minX = Math.min(minX, p.x - hw);
      maxX = Math.max(maxX, p.x + hw);
      minZ = Math.min(minZ, p.z - hd);
      maxZ = Math.max(maxZ, p.z + hd);
      if (rawSegs && rawSegs[i]) {
        const rs = rawSegs[i];
        minX = Math.min(minX, rs.p0.x - hw, rs.p1.x - hw);
        maxX = Math.max(maxX, rs.p0.x + hw, rs.p1.x + hw);
        minZ = Math.min(minZ, rs.p0.z - hd, rs.p1.z - hd);
        maxZ = Math.max(maxZ, rs.p0.z + hd, rs.p1.z + hd);
      }
    }
    if (!Number.isFinite(minX)) {
      minX = -8; maxX = 8; minZ = -6; maxZ = 6;
    }

    // 居中归一化到舒适沙盘视野范围
    const cx = (minX + maxX) * 0.5;
    const cz = (minZ + maxZ) * 0.5;
    const spanX = Math.max(8.0, maxX - minX);
    const spanZ = Math.max(6.0, maxZ - minZ);
    const fit = Math.min(1.0, 21.5 / spanX, 14.5 / spanZ);

    const segEndpoints = new Array(coords.length).fill(null);
    minX = Infinity; maxX = -Infinity; minZ = Infinity; maxZ = -Infinity;
    for (let i = 0; i < coords.length; i++) {
      if (!coords[i]) coords[i] = { x: 0, z: 0 };
      coords[i].x = (coords[i].x - cx) * fit;
      coords[i].z = (coords[i].z - cz) * fit;

      if (rawSegs && rawSegs[i]) {
        const p0 = { x: (rawSegs[i].p0.x - cx) * fit, z: (rawSegs[i].p0.z - cz) * fit };
        const p1 = { x: (rawSegs[i].p1.x - cx) * fit, z: (rawSegs[i].p1.z - cz) * fit };
        const dx = p1.x - p0.x;
        const dz = p1.z - p0.z;
        const segLen = Math.hypot(dx, dz);
        if (segLen > 0.14) {
          const ux = dx / segLen;
          const uz = dz / segLen;
          const nx = -uz;
          const nz = ux;
          const inset = Math.min(0.12, segLen * 0.10);
          const wVis = clamp((profiles[i].segWidth || 0.36) * fit, 0.24, 0.90);
          segEndpoints[i] = {
            p0,
            p1,
            q0: { x: p0.x + ux * inset, z: p0.z + uz * inset },
            q1: { x: p1.x - ux * inset, z: p1.z - uz * inset },
            ux,
            uz,
            nx,
            nz,
            segLen,
            wVis
          };
        }
      }

      if (!isVis(i)) continue;
      const hw = profiles[i].tw * 0.5;
      const hd = profiles[i].td * 0.5;
      minX = Math.min(minX, coords[i].x - hw);
      maxX = Math.max(maxX, coords[i].x + hw);
      minZ = Math.min(minZ, coords[i].z - hd);
      maxZ = Math.max(maxZ, coords[i].z + hd);
      if (segEndpoints[i]) {
        const se = segEndpoints[i];
        minX = Math.min(minX, se.p0.x - se.wVis, se.p1.x - se.wVis);
        maxX = Math.max(maxX, se.p0.x + se.wVis, se.p1.x + se.wVis);
        minZ = Math.min(minZ, se.p0.z - se.wVis, se.p1.z - se.wVis);
        maxZ = Math.max(maxZ, se.p0.z + se.wVis, se.p1.z + se.wVis);
      }
    }

    return {
      coords,
      segEndpoints,
      isSubsurface,
      seepParents,
      bounds: {
        minX: Math.floor(minX - 1.4),
        maxX: Math.ceil(maxX + 1.6),
        minZ: Math.floor(minZ - 1.4),
        maxZ: Math.ceil(maxZ + 1.8)
      }
    };
  }

  // -------------------------------------------------------------------------
  // 4. V4 纯抽象通用 3D 容器沙盘视图主类
  // -------------------------------------------------------------------------
  class Container3DView {
    constructor(canvas, onSelect) {
      this.canvas = canvas;
      this.ctx = canvas.getContext("2d");
      this.onSelect = onSelect;
      this.scene = null;
      this.selection = { type: "container", idx: 0 };
      this.hover = null;
      this.showLabels = true;
      this.activeCamId = "overview";
      this.componentFilter = null;

      this.cam = { yaw: -0.58, pitch: 0.42, zoom: 1.0, tx: 0, ty: 4.2, tz: 0, panX: 0, panY: 0 };
      this.camGoal = Object.assign({}, this.cam);
      this.drag = null;
      this.pickZones = [];
      this.flowPhase = 0;
      this.ringPhase = 0;
      this.lastTick = performance.now();
      this.visible = true;

      this._cachedKey = "";
      this._cachedModel = null;

      this._bindEvents();
      this._loop = this._loop.bind(this);
      requestAnimationFrame(this._loop);
    }

    setVisible(vis) {
      this.visible = vis;
      if (vis) this.render();
    }

    setComponentFilter(componentId, instant) {
      const next = (componentId === null || componentId === undefined || componentId === "" || componentId === "all")
        ? null
        : Number(componentId);
      const norm = (next !== null && Number.isInteger(next) && next >= 0) ? next : null;
      if (this.componentFilter === norm) return;
      this.componentFilter = norm;
      this._cachedKey = "";
      this._ensureModel(this.scene);
      const keepMode = (this.activeCamId === "side" || this.activeCamId === "top") ? this.activeCamId : "overview";
      this.applyCameraPreset(keepMode, Boolean(instant));
      this.render();
    }

    _ensureModel(scene) {
      if (!scene) {
        this._cachedKey = "";
        this._cachedModel = null;
        return null;
      }
      const allC = scene.containers || [];
      const allD = scene.doors || [];
      const hasMultiComps = Array.isArray(scene.components) && scene.components.length > 1 && allC.length > 24;
      let effComp = (hasMultiComps && this.componentFilter !== null) ? this.componentFilter : null;
      if (effComp !== null && !allC.some((c) => c.component_id === effComp)) {
        effComp = null;
        this.componentFilter = null;
      }

      const key = `${scene.schema_hash || allC.length}:c=${effComp === null ? "all" : effComp}:n=${allC.length}`;
      if (this._cachedKey !== key || !this._cachedModel) {
        const visibleContainerMask = allC.map((c) => !c.retired && (effComp === null || c.component_id === effComp));
        const visibleDoorMask = allD.map((d) =>
          d.a >= 0 && d.a < allC.length && visibleContainerMask[d.a] &&
          (d.b < 0 || (d.b < allC.length && visibleContainerMask[d.b]))
        );
        const visContainers = allC.filter((_, i) => visibleContainerMask[i]);
        const visDoors = allD.filter((_, e) => visibleDoorMask[e]);
        const hasWorldXZ = Boolean(
          visContainers.length > 0 &&
          visContainers.every((c) => Number.isFinite(c.x_m) && Number.isFinite(c.z_m))
        );
        const elev = buildElevationMapper(visContainers, visDoors);
        const profiles = buildVesselProfiles(allC, allD, visibleContainerMask);
        const layout = computeAutoLayout(scene, profiles, visibleContainerMask);
        this._cachedKey = key;
        this._cachedModel = {
          elev,
          profiles,
          layout,
          visibleContainerMask,
          visibleDoorMask,
          visibleCount: visContainers.length,
          hasWorldXZ
        };
      }
      return this._cachedModel;
    }

    setScene(scene) {
      const prevBase = this.scene ? (this.scene.base_schema_hash || this.scene.schema_hash) : null;
      const curBase = scene ? (scene.base_schema_hash || scene.schema_hash) : null;
      const hasMultiComps = Boolean(
        scene &&
        Array.isArray(scene.components) &&
        scene.components.length > 1 &&
        Array.isArray(scene.containers) &&
        scene.containers.length > 24
      );
      if (!hasMultiComps) {
        this.componentFilter = null;
      }
      this.scene = scene;
      this._ensureModel(scene);
      if (curBase && curBase !== prevBase) {
        this.applyCameraPreset("overview", true);
      }
      if (this.visible) this.render();
    }

    updateScene(scene) {
      if (!scene) return;
      const prevHash = this.scene ? this.scene.schema_hash : null;
      this.scene = scene;
      if (prevHash !== scene.schema_hash) {
        this._ensureModel(scene);
      }
      if (this.visible) this.render();
    }

    setSelection(sel) {
      this.selection = sel;
      if (this.visible) this.render();
    }

    toggleLabels() {
      this.showLabels = !this.showLabels;
      this.render();
      return this.showLabels;
    }

    _isContainerAlarm(c, model) {
      if (!c || !c.threshold_active) return false;
      if (model && model.hasWorldXZ) {
        return Boolean(c.wakes_from_dry);
      }
      return true;
    }

    _closestPtOnSegXZ(px, pz, ax, az, bx, bz) {
      const dx = bx - ax;
      const dz = bz - az;
      const l2 = dx * dx + dz * dz;
      const t = l2 > 1e-8 ? clamp(((px - ax) * dx + (pz - az) * dz) / l2, 0, 1) : 0;
      return { x: ax + t * dx, z: az + t * dz, t };
    }

    _facingAnchorPair3D(model, idxA, idxB) {
      const coords = model.layout.coords;
      const segs = model.layout.segEndpoints || [];
      const profs = model.profiles;
      const cA = coords[idxA] || { x: 0, z: 0 };
      const cB = coords[idxB] || { x: 0, z: 0 };
      const sA = segs[idxA];
      const sB = segs[idxB];

      let aPt = { x: cA.x, z: cA.z };
      let bPt = { x: cB.x, z: cB.z };

      if (sA && sB) {
        // 比较两端点及线段最近投影，精确捕捉首尾对接缝或支槽中段汇口
        const candidates = [];
        for (const ea of [sA.q0, sA.q1]) {
          const cb = this._closestPtOnSegXZ(ea.x, ea.z, sB.q0.x, sB.q0.z, sB.q1.x, sB.q1.z);
          candidates.push({ a: ea, b: cb, d: Math.hypot(cb.x - ea.x, cb.z - ea.z) });
        }
        for (const eb of [sB.q0, sB.q1]) {
          const ca = this._closestPtOnSegXZ(eb.x, eb.z, sA.q0.x, sA.q0.z, sA.q1.x, sA.q1.z);
          candidates.push({ a: ca, b: eb, d: Math.hypot(eb.x - ca.x, eb.z - ca.z) });
        }
        candidates.sort((u, v) => u.d - v.d);
        aPt = { x: candidates[0].a.x, z: candidates[0].a.z };
        bPt = { x: candidates[0].b.x, z: candidates[0].b.z };
      } else if (sA && !sB) {
        const ca = this._closestPtOnSegXZ(cB.x, cB.z, sA.q0.x, sA.q0.z, sA.q1.x, sA.q1.z);
        const dx = cB.x - ca.x, dz = cB.z - ca.z;
        const dist = Math.max(1e-4, Math.hypot(dx, dz));
        const vx = dx / dist, vz = dz / dist;
        const offA = (ca.t > 0.06 && ca.t < 0.94) ? sA.wVis * 0.48 : 0.0;
        const offB = Math.min(profs[idxB].tw, profs[idxB].td) * 0.45;
        aPt = { x: ca.x + vx * Math.min(offA, dist * 0.35), z: ca.z + vz * Math.min(offA, dist * 0.35) };
        bPt = { x: cB.x - vx * Math.min(offB, dist * 0.42), z: cB.z - vz * Math.min(offB, dist * 0.42) };
      } else if (!sA && sB) {
        const cb = this._closestPtOnSegXZ(cA.x, cA.z, sB.q0.x, sB.q0.z, sB.q1.x, sB.q1.z);
        const dx = cb.x - cA.x, dz = cb.z - cA.z;
        const dist = Math.max(1e-4, Math.hypot(dx, dz));
        const vx = dx / dist, vz = dz / dist;
        const offA = Math.min(profs[idxA].tw, profs[idxA].td) * 0.45;
        const offB = (cb.t > 0.06 && cb.t < 0.94) ? sB.wVis * 0.48 : 0.0;
        aPt = { x: cA.x + vx * Math.min(offA, dist * 0.42), z: cA.z + vz * Math.min(offA, dist * 0.42) };
        bPt = { x: cb.x - vx * Math.min(offB, dist * 0.35), z: cb.z - vz * Math.min(offB, dist * 0.35) };
      } else {
        const dx = cB.x - cA.x, dz = cB.z - cA.z;
        const dist = Math.max(1e-4, Math.hypot(dx, dz));
        const vx = dx / dist, vz = dz / dist;
        const offA = Math.min(profs[idxA].tw, profs[idxA].td) * 0.44;
        const offB = Math.min(profs[idxB].tw, profs[idxB].td) * 0.44;
        aPt = { x: cA.x + vx * Math.min(offA, dist * 0.40), z: cA.z + vz * Math.min(offA, dist * 0.40) };
        bPt = { x: cB.x - vx * Math.min(offB, dist * 0.40), z: cB.z - vz * Math.min(offB, dist * 0.40) };
      }

      let ux = bPt.x - aPt.x;
      let uz = bPt.z - aPt.z;
      const uLen = Math.hypot(ux, uz);
      if (uLen > 1e-4) {
        ux /= uLen;
        uz /= uLen;
      } else if (sA) {
        ux = sA.ux;
        uz = sA.uz;
      } else {
        ux = 1;
        uz = 0;
      }
      return {
        aPt,
        bPt,
        mid: { x: (aPt.x + bPt.x) * 0.5, z: (aPt.z + bPt.z) * 0.5 },
        ux,
        uz,
        px: -uz,
        pz: ux
      };
    }

    _doorAnchor3D(model, doorIdx) {
      const sc = this.scene;
      if (!sc || !sc.doors[doorIdx]) return { x: 0, y: 3, z: 0 };
      const d = sc.doors[doorIdx];
      if (model.hasWorldXZ) {
        if (d.b >= 0 && sc.containers[d.b]) {
          const pair = this._facingAnchorPair3D(model, d.a, d.b);
          return {
            x: pair.mid.x,
            y: model.elev.elevToY(d.sill_m),
            z: pair.mid.z
          };
        }
        const sA = model.layout.segEndpoints && model.layout.segEndpoints[d.a];
        const pEnd = sA ? sA.q1 : (model.layout.coords[d.a] || { x: 0, z: 0 });
        return {
          x: pEnd.x,
          y: model.elev.elevToY(d.sill_m),
          z: pEnd.z
        };
      }
      const coords = model.layout.coords;
      const pa = coords[d.a] || { x: 0, z: 0 };
      const pb = (d.b >= 0 && coords[d.b]) ? coords[d.b] : { x: pa.x, z: pa.z + 2.0 };
      return {
        x: lerp(pa.x, pb.x, 0.45),
        y: model.elev.elevToY(d.sill_m),
        z: lerp(pa.z, pb.z, 0.45)
      };
    }

    _containerAnchor3D(model, cIdx) {
      const sc = this.scene;
      if (!sc || !sc.containers[cIdx]) return { x: 0, y: 3, z: 0 };
      const c = sc.containers[cIdx];
      const p = model.layout.coords[cIdx] || { x: 0, z: 0 };
      return {
        x: p.x,
        y: model.elev.elevToY((c.bed_m + c.top_head_m) * 0.5),
        z: p.z
      };
    }

    getCameraPresets() {
      const model = this._ensureModel(this.scene);
      const midY = model ? model.elev.topY * 0.46 : 4.4;
      return [
        { id: "overview", label: "全景视角", yaw: -0.56, pitch: 0.42, zoom: 1.0, tx: 0, ty: midY, tz: 0.1 },
        { id: "focus", label: "聚焦选中", yaw: -0.52, pitch: 0.42, zoom: 1.5, tx: 0, ty: midY, tz: 0 },
        { id: "side", label: "正侧剖视（看高程）", yaw: -0.24, pitch: 0.04, zoom: 0.95, tx: -0.3, ty: midY, tz: 0 },
        { id: "top", label: "正俯视", yaw: 0.0, pitch: 1.24, zoom: 0.94, tx: 0, ty: midY, tz: 0.1 }
      ];
    }

    applyCameraPreset(camId, instant) {
      if (camId === "focus") {
        this.focusSelected(instant);
        return;
      }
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

    focusSelected(instant) {
      const model = this._ensureModel(this.scene);
      if (!this.scene || !this.selection || !model) return;
      let pt = null;
      if (this.selection.type === "container" && this.scene.containers[this.selection.idx]) {
        pt = this._containerAnchor3D(model, this.selection.idx);
      } else if (this.selection.type === "door" && this.scene.doors[this.selection.idx]) {
        pt = this._doorAnchor3D(model, this.selection.idx);
      }
      if (!pt) {
        this.applyCameraPreset("overview", instant);
        return;
      }
      this.activeCamId = "focus";
      this.camGoal = {
        yaw: this.camGoal.yaw,
        pitch: clamp(this.camGoal.pitch, 0.24, 0.64),
        zoom: model.hasWorldXZ ? 1.88 : 1.46,
        tx: pt.x,
        ty: pt.y + 0.18,
        tz: pt.z,
        panX: 0,
        panY: 0
      };
      if (instant) {
        this.cam = Object.assign({}, this.camGoal);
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
            this.camGoal.pitch = clamp(this.camGoal.pitch + dy * 0.0055, -0.05, 1.38);
            this.cam.yaw = this.camGoal.yaw;
            this.cam.pitch = this.camGoal.pitch;
            this.activeCamId = "";
            this.render();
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
        this.camGoal.zoom = clamp(this.camGoal.zoom * factor, 0.52, 2.6);
      }, { passive: false });
    }

    _hitTest(mx, my) {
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
          this.cam[k] += d * Math.min(1, dt * 11.5);
          moving = true;
        } else {
          this.cam[k] = this.camGoal[k];
        }
      }

      let hasActiveFlow = false;
      if (this.scene) {
        if (this.scene.flux && this.scene.flux.surface_in_mm_hr >= 1.2) hasActiveFlow = true;
        if (!hasActiveFlow && Array.isArray(this.scene.containers)) {
          if (this.scene.containers.some((c) => Math.abs(c.point_source_m3s || 0) > 1e-6)) hasActiveFlow = true;
        }
        if (this.scene.doors) {
          for (const d of this.scene.doors) {
            if (Math.abs(d.flow_m3s) > 0.05 || d.waterfall_inflight_m3 > 0.02) {
              hasActiveFlow = true;
              break;
            }
          }
        }
        if (this.scene.pumps) {
          for (const p of this.scene.pumps) {
            if (p.drive_flow_m3s > 1e-4) {
              this.ringPhase += dt * (1.2 + Math.min(4.5, p.drive_flow_m3s * 3.0));
              hasActiveFlow = true;
            }
          }
        }
      }

      if (hasActiveFlow) {
        this.flowPhase = (this.flowPhase + dt * 0.68) % 1.0;
      }

      if (this.visible && (moving || hasActiveFlow)) {
        const visCnt = (this._cachedModel && this._cachedModel.visibleCount) || 0;
        const idleDense = !moving && visCnt > 45;
        if (!idleDense || !this._lastIdleDraw || (now - this._lastIdleDraw) >= 55) {
          this._lastIdleDraw = now;
          this.render();
        }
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

    // -----------------------------------------------------------------------
    // 核心渲染管线
    // -----------------------------------------------------------------------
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

      // 1. 清爽浅青白工程空间背景（仅保留极淡雨丝/暖燥氛围提示，零云海、零地形）
      this._drawEngineeringBackdrop(ctx, W, H);

      const model = this._ensureModel(this.scene);
      if (!this.scene || !model) {
        ctx.restore();
        return;
      }

      const cam = this.cam;
      const cy = Math.cos(cam.yaw), sy = Math.sin(cam.yaw);
      const cp = Math.cos(cam.pitch), sp = Math.sin(cam.pitch);
      const fovDist = 56.0;
      const baseScale = Math.min(W, H) * 0.0315 * cam.zoom;
      const ox = W * 0.505 + cam.panX;
      const oy = H * 0.515 + cam.panY;

      const proj = (x, y, z) => {
        const dx = x - cam.tx;
        const dy = y - cam.ty;
        const dz = z - cam.tz;
        const x1 = dx * cy - dz * sy;
        const z1 = dx * sy + dz * cy;
        const y2 = dy * cp - z1 * sp;
        const z2 = dy * sp + z1 * cp;
        const persp = fovDist / Math.max(8.0, fovDist - z2);
        return {
          x: ox + x1 * baseScale * persp,
          y: oy - y2 * baseScale * persp,
          x1, y2, z2, persp
        };
      };

      const camSpaceDist = (x, y, z) => {
        const p = proj(x, y, z);
        const dzCam = fovDist - p.z2;
        return Math.sqrt(p.x1 * p.x1 + p.y2 * p.y2 + dzCam * dzCam);
      };

      const isFrontFace = (nx, ny, nz, mx, my, mz) => {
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

      // 2. 底部标高基准网格 + 左侧竖向自动标高标尺轴（含跨岛大落差断裂带）
      const rulerInfo = this._drawDatumGridAndElevationRuler(ctx, proj, model, W);

      // 3. 收集全部 3D 透明折线槽体、液柱、下渗束、门槛堰板与跌落出口水柱，按相机空间深度严格排序
      const drawItems = [];
      const ribbons = [];
      const pumpOverlays = [];
      const tags = [];

      const vesselBoundsY = this._computeVesselVisualY(model);

      // 3A. 容器玻璃槽体与内部液柱
      for (let i = 0; i < this.scene.containers.length; i++) {
        if (model.visibleContainerMask && !model.visibleContainerMask[i]) continue;
        this._emitVessel3D(i, model, vesselBoundsY[i], proj, camSpaceDist, isFrontFace, drawItems);
      }

      // 3B. 垂向虚线渗流束（seep_target >= 0）
      this._emitSeepageBundles(model, vesselBoundsY, proj, camSpaceDist, drawItems);

      // 3C. 接触边界门槛堰板、悬空流带与离岛跌落透明水柱
      this._emitDoorsAndRibbons(model, vesselBoundsY, proj, camSpaceDist, drawItems, ribbons);

      // 3D. 机械取能/回抽抽象组件（通道取能环 + 琥珀虚线回流管 + 重力势能标尺柱）
      this._emitPumpEnergyLoops(model, vesselBoundsY, proj, camSpaceDist, isFrontFace, drawItems, pumpOverlays, tags);

      // 远 -> 近画家排序绘制
      drawItems.sort((a, b) => a.sortKey - b.sortKey);
      for (const it of drawItems) {
        ctx.save();
        if (it.type === "poly") {
          ctx.beginPath();
          ctx.moveTo(it.p[0].x, it.p[0].y);
          for (let k = 1; k < it.p.length; k++) ctx.lineTo(it.p[k].x, it.p[k].y);
          ctx.closePath();
          if (it.fill) {
            ctx.fillStyle = it.fill;
            ctx.fill();
          }
          if (it.stroke) {
            if (it.dash) ctx.setLineDash(it.dash);
            ctx.strokeStyle = it.stroke;
            ctx.lineWidth = it.lw || 1.0;
            ctx.stroke();
          }
          if (it.pickTarget) {
            this.pickZones.push({
              kind: "poly",
              pts: it.p.map((q) => ({ x: q.x, y: q.y })),
              target: it.pickTarget
            });
          }
        } else if (it.type === "line") {
          ctx.strokeStyle = it.stroke;
          ctx.lineWidth = it.lw || 1.2;
          if (it.dash) {
            ctx.setLineDash(it.dash);
            if (it.dashOffset) ctx.lineDashOffset = it.dashOffset;
          }
          ctx.beginPath();
          ctx.moveTo(it.a.x, it.a.y);
          ctx.lineTo(it.b.x, it.b.y);
          ctx.stroke();
        }
        ctx.restore();
      }

      // 4. 绘制空间悬空有向流带（含流动光点与双向倒流反转）
      for (const rb of ribbons) {
        this._drawFlowRibbon(ctx, proj, rb);
      }

      // 5. 绘制通道取能双同心环与琥珀色虚线回流管
      for (const po of pumpOverlays) {
        this._drawPumpOverlay(ctx, proj, po);
      }

      // 6. 自动筛选关键与当前选中标注并执行防重叠排布
      if (this.showLabels) {
        this._collectSalientTags(model, vesselBoundsY, tags);
        this._drawAntiOverlapLabels(ctx, proj, tags, W, H, rulerInfo);
      }

      ctx.restore();
    }

    _drawEngineeringBackdrop(ctx, W, H) {
      const f = this.scene ? this.scene.flux : null;
      const rain = f ? f.surface_in_mm_hr : 0;
      const evap = f ? f.surface_loss_mm_day : 3;
      const mode = f ? f.mode : "source_series";

      const isStorm = mode === "high_flux_24h" || rain >= 14.0;
      const isDrought = !isStorm && (mode === "dry_loss_30d" || (rain < 0.08 && evap >= 7.5));

      const bg = ctx.createLinearGradient(0, 0, 0, H);
      if (isStorm) {
        bg.addColorStop(0, "#dfeefa");
        bg.addColorStop(0.55, "#edf5f9");
        bg.addColorStop(1, "#dce9f1");
      } else if (isDrought) {
        bg.addColorStop(0, "#ebf3f5");
        bg.addColorStop(0.55, "#f5f8f7");
        bg.addColorStop(1, "#e7eff2");
      } else {
        bg.addColorStop(0, "#e5f1f6");
        bg.addColorStop(0.55, "#f1f7fa");
        bg.addColorStop(1, "#e3eef4");
      }
      ctx.fillStyle = bg;
      ctx.fillRect(0, 0, W, H);

      // 极淡暖燥氛围顶光（仅在干旱高蒸发时提示，不画任何云朵）
      if (isDrought) {
        const glow = ctx.createRadialGradient(W * 0.72, H * 0.12, 12, W * 0.72, H * 0.12, W * 0.36);
        glow.addColorStop(0, "rgba(245, 194, 108, 0.13)");
        glow.addColorStop(1, "rgba(245, 194, 108, 0)");
        ctx.fillStyle = glow;
        ctx.fillRect(0, 0, W, H);
      }

      // 极淡斜向工程雨丝提示
      if (rain >= 0.8) {
        const count = Math.min(68, Math.round(22 + rain * 0.75));
        const shift = (this.flowPhase * H * 0.6) % (H * 0.65);
        ctx.save();
        ctx.strokeStyle = isStorm ? "rgba(16, 122, 152, 0.13)" : "rgba(18, 128, 156, 0.08)";
        ctx.lineWidth = 1.0;
        for (let i = 0; i < count; i++) {
          const rx = ((i * 131 + 37) % (W + 80)) - 20;
          const ry = (((i * 79) % (H * 0.65)) + shift) % (H * 0.68);
          ctx.beginPath();
          ctx.moveTo(rx, ry);
          ctx.lineTo(rx - 6, ry + 22);
          ctx.stroke();
        }
        ctx.restore();
      }
    }

    _drawDatumGridAndElevationRuler(ctx, proj, model, W) {
      const { elev, layout } = model;
      const bnd = layout.bounds;
      const gridY = elev.gridY;
      const gx0 = Math.floor(bnd.minX / 2) * 2;
      const gx1 = Math.ceil(bnd.maxX / 2) * 2;
      const gz0 = Math.floor(bnd.minZ / 2) * 2;
      const gz1 = Math.ceil(bnd.maxZ / 2) * 2;

      ctx.save();
      ctx.strokeStyle = "rgba(20, 92, 120, 0.10)";
      ctx.lineWidth = 1;
      for (let gx = gx0; gx <= gx1; gx += 2) {
        const a = proj(gx, gridY, gz0);
        const b = proj(gx, gridY, gz1);
        ctx.beginPath();
        ctx.moveTo(a.x, a.y);
        ctx.lineTo(b.x, b.y);
        ctx.stroke();
      }
      for (let gz = gz0; gz <= gz1; gz += 2) {
        const a = proj(gx0, gridY, gz);
        const b = proj(gx1, gridY, gz);
        ctx.beginPath();
        ctx.moveTo(a.x, a.y);
        ctx.lineTo(b.x, b.y);
        ctx.stroke();
      }

      // 左侧竖向自动标高标尺轴
      const axisX = gx0 - 0.8;
      const axisZ = gz0;
      let rulerMaxScreenX = 0;

      ctx.font = '600 10.5px Consolas,"Microsoft YaHei UI",monospace';
      ctx.textAlign = "right";

      for (let bi = 0; bi < elev.bands.length; bi++) {
        const band = elev.bands[bi];
        const pBot = proj(axisX, band.y0, axisZ);
        const pTop = proj(axisX, band.y1, axisZ);
        rulerMaxScreenX = Math.max(rulerMaxScreenX, pBot.x, pTop.x);

        ctx.strokeStyle = "rgba(16, 94, 122, 0.38)";
        ctx.lineWidth = 1.6;
        ctx.beginPath();
        ctx.moveTo(pBot.x, pBot.y);
        ctx.lineTo(pTop.x, pTop.y);
        ctx.stroke();

        for (const hm of band.ticks) {
          const yh = elev.elevToY(hm);
          const pt = proj(axisX, yh, axisZ);
          const tickEnd = proj(axisX + 0.55, yh, axisZ);

          ctx.strokeStyle = "rgba(16, 94, 122, 0.38)";
          ctx.lineWidth = 1.3;
          ctx.beginPath();
          ctx.moveTo(pt.x, pt.y);
          ctx.lineTo(tickEnd.x, tickEnd.y);
          ctx.stroke();

          // 背板水平等高虚线参考线
          const backEnd = proj(gx1, yh, axisZ);
          ctx.save();
          ctx.strokeStyle = "rgba(18, 92, 120, 0.068)";
          ctx.lineWidth = 1.0;
          ctx.setLineDash([4, 4]);
          ctx.beginPath();
          ctx.moveTo(pt.x, pt.y);
          ctx.lineTo(backEnd.x, backEnd.y);
          ctx.stroke();
          ctx.restore();

          ctx.fillStyle = "#486b7d";
          ctx.fillText(`${hm}m`, pt.x - 7, pt.y + 3.5);
        }
      }

      // 大跨度高差断裂带标识（如 // 500m 落差）
      for (const brk of elev.breaks) {
        const p0 = proj(axisX, brk.y0, axisZ);
        const p1 = proj(axisX, brk.y1, axisZ);
        const pMid = proj(axisX, brk.yMid, axisZ);
        const wallMidEnd = proj(gx1, brk.yMid, axisZ);

        // 断裂虚线轴段
        ctx.save();
        ctx.strokeStyle = "rgba(201, 122, 22, 0.55)";
        ctx.lineWidth = 1.4;
        ctx.setLineDash([3, 3]);
        ctx.beginPath();
        ctx.moveTo(p0.x, p0.y);
        ctx.lineTo(p1.x, p1.y);
        ctx.stroke();

        // 背板断裂波段提示线
        ctx.strokeStyle = "rgba(201, 122, 22, 0.16)";
        ctx.setLineDash([6, 5]);
        ctx.beginPath();
        ctx.moveTo(pMid.x, pMid.y);
        ctx.lineTo(wallMidEnd.x, wallMidEnd.y);
        ctx.stroke();
        ctx.restore();

        // 双斜杠断裂记号 //
        ctx.strokeStyle = "#c97a16";
        ctx.lineWidth = 1.8;
        for (const dy of [-3.5, 3.5]) {
          ctx.beginPath();
          ctx.moveTo(pMid.x - 6, pMid.y + dy + 3);
          ctx.lineTo(pMid.x + 6, pMid.y + dy - 3);
          ctx.stroke();
        }

        // 落差胶囊签
        ctx.save();
        ctx.font = '650 10.5px Consolas,"Microsoft YaHei UI",monospace';
        const tw = ctx.measureText(brk.dropLabel).width + 12;
        const bx = Math.max(8, pMid.x - tw - 8);
        const by = pMid.y - 10;
        ctx.fillStyle = "rgba(255, 248, 235, 0.94)";
        ctx.strokeStyle = "rgba(201, 122, 22, 0.48)";
        ctx.lineWidth = 1.1;
        ctx.beginPath();
        ctx.roundRect(bx, by, tw, 20, 6);
        ctx.fill();
        ctx.stroke();
        ctx.fillStyle = "#9c5808";
        ctx.textAlign = "center";
        ctx.fillText(brk.dropLabel, bx + tw * 0.5, by + 13.5);
        ctx.restore();
      }

      const axTop = proj(axisX, elev.topY, axisZ);
      ctx.fillStyle = "#0c7c91";
      ctx.font = '700 11px "Microsoft YaHei UI",sans-serif';
      ctx.textAlign = "right";
      ctx.fillText("标高(m)", axTop.x + 4, axTop.y - 10);

      ctx.restore();
      return {
        maxX: Math.min(W * 0.34, rulerMaxScreenX + 6),
        headX: axTop.x - 18,
        headY: axTop.y - 14,
        headW: 62,
        headH: 26
      };
    }

    _computeVesselVisualY(model) {
      const containers = this.scene.containers;
      const { elev, layout } = model;
      const boundsY = new Array(containers.length);

      // 先计算所有地表容器真实标高 Y
      for (let i = 0; i < containers.length; i++) {
        if (layout.isSubsurface[i]) continue;
        const c = containers[i];
        const y0 = elev.elevToY(c.bed_m);
        const rawTop = elev.elevToY(c.top_head_m);
        const minH = c.has_segment ? 0.42 : 0.36;
        // 保证极浅薄壁容器或大高差山坡上的长条容器底标高精确，同时顶框留出可读玻璃厚度
        const yTop = Math.max(rawTop, y0 + minH);
        const rawFrac = clamp((c.head_m - c.bed_m) / Math.max(1e-4, c.top_head_m - c.bed_m), 0, 1);
        let visFrac = rawFrac;
        if (rawTop < y0 + minH && c.has_segment && c.volume_m3 > 1e-6) {
          visFrac = clamp(Math.max(rawFrac, Math.pow(clamp(c.fill_ratio || 0, 0, 1), 0.72) * 0.78), 0.16, 0.96);
        }
        const yHead = (rawTop >= y0 + minH) ? elev.elevToY(c.head_m) : lerp(y0, yTop, visFrac);
        const tf = c.has_threshold
          ? clamp((c.threshold_head_m - c.bed_m) / Math.max(1e-4, c.top_head_m - c.bed_m), 0, 1)
          : 0;
        const yThresh = (rawTop >= y0 + minH) ? elev.elevToY(c.threshold_head_m) : lerp(y0, yTop, tf);
        boundsY[i] = { y0, yTop, yHead, yThresh, scaleModified: rawTop < y0 + minH };
      }

      // 再计算正下方地下土层容器：底标高精确对齐，顶盖不超过父容器底面（留出清晰垂向渗流束间隙）
      for (let i = 0; i < containers.length; i++) {
        if (!layout.isSubsurface[i]) continue;
        const c = containers[i];
        const parents = layout.seepParents[i].filter((p) => Boolean(boundsY[p]));
        let ceilingY = Infinity;
        for (const p of parents) {
          ceilingY = Math.min(ceilingY, boundsY[p].y0 - 0.24);
        }
        let y0 = elev.elevToY(c.bed_m);
        let yTop = elev.elevToY(c.top_head_m);
        let modified = false;
        if (yTop > ceilingY) {
          yTop = ceilingY;
          modified = true;
        }
        if (yTop < y0 + 0.28) {
          y0 = Math.min(y0, yTop - 0.28);
          yTop = y0 + 0.28;
          modified = true;
        }
        const frac = clamp((c.head_m - c.bed_m) / Math.max(1e-4, c.top_head_m - c.bed_m), 0, 1);
        const yHead = modified ? lerp(y0, yTop, frac) : elev.elevToY(c.head_m);
        const tf = c.has_threshold
          ? clamp((c.threshold_head_m - c.bed_m) / Math.max(1e-4, c.top_head_m - c.bed_m), 0, 1)
          : 0;
        const yThresh = modified ? lerp(y0, yTop, tf) : elev.elevToY(c.threshold_head_m);
        boundsY[i] = { y0, yTop, yHead, yThresh, scaleModified: modified };
      }

      return boundsY;
    }

    _emitVessel3D(idx, model, vy, proj, camSpaceDist, isFrontFace, drawItems) {
      const c = this.scene.containers[idx];
      const prof = model.profiles[idx];
      const pos = model.layout.coords[idx];
      if (!c || !prof || !pos || !vy) return;

      const target = { type: "container", idx };
      const sel = this._isSelected(target);
      const hov = this._isHovered(target);
      const alarm = this._isContainerAlarm(c, model);
      const dormant = Boolean(c.dormant);
      const hasLid = c.evap_factor <= 1e-6 && !model.layout.isSubsurface[idx];
      const seg = (c.has_segment && model.layout.segEndpoints) ? model.layout.segEndpoints[idx] : null;

      const gx = seg ? (seg.q0.x + seg.q1.x) * 0.5 : pos.x;
      const gz = seg ? (seg.q0.z + seg.q1.z) * 0.5 : pos.z;
      const gridY = model.elev.gridY;
      const y0 = vy.y0, yTop = vy.yTop;
      const baseKey = -camSpaceDist(gx, (y0 + yTop) * 0.5, gz);

      const mapElevInVessel = (h) => {
        if (!vy.scaleModified) return model.elev.elevToY(h);
        const f = clamp((h - c.bed_m) / Math.max(1e-4, c.top_head_m - c.bed_m), 0, 1);
        return lerp(y0, yTop, f);
      };

      const makeRing = (yVal, ratio, shrink) => {
        const s = shrink || 1.0;
        if (seg) {
          const hw = seg.wVis * 0.5 * ratio * s;
          const endShrink = (1.0 - s) * Math.min(0.05, seg.segLen * 0.12);
          const x0 = seg.q0.x + seg.ux * endShrink;
          const z0 = seg.q0.z + seg.uz * endShrink;
          const x1 = seg.q1.x - seg.ux * endShrink;
          const z1 = seg.q1.z - seg.uz * endShrink;
          return [
            [x0 - seg.nx * hw, yVal, z0 - seg.nz * hw],
            [x1 - seg.nx * hw, yVal, z1 - seg.nz * hw],
            [x1 + seg.nx * hw, yVal, z1 + seg.nz * hw],
            [x0 + seg.nx * hw, yVal, z0 + seg.nz * hw]
          ];
        }
        const rx = prof.tw * 0.5 * ratio * s;
        const rz = prof.td * 0.5 * ratio * s;
        return [
          [gx - rx, yVal, gz - rz],
          [gx + rx, yVal, gz - rz],
          [gx + rx, yVal, gz + rz],
          [gx - rx, yVal, gz + rz]
        ];
      };

      const isDenseAll = (model.visibleCount || 0) > 45 && !sel && !hov;

      // 1. 底到基准网格的淡虚线垂柱与投影底框（非地下土层且密集全景时省略长条容器底柱以大幅减负）
      if (!model.layout.isSubsurface[idx] && !(isDenseAll && c.has_segment)) {
        const bRatio = prof.visRings[0].ratio;
        const projRing = makeRing(gridY, bRatio, 1.0);
        drawItems.push({
          type: "poly",
          p: projRing.map((pt) => proj(pt[0], pt[1], pt[2])),
          fill: alarm ? "rgba(217, 72, 59, 0.065)" : (sel ? "rgba(217, 130, 24, 0.07)" : "rgba(14, 112, 140, 0.048)"),
          stroke: alarm ? "rgba(217, 72, 59, 0.18)" : "rgba(18, 92, 120, 0.11)",
          lw: 0.75,
          sortKey: -camSpaceDist(gx, gridY, gz) - 3.0
        });

        if (y0 > gridY + 0.08) {
          drawItems.push({
            type: "line",
            a: proj(gx, gridY, gz),
            b: proj(gx, y0, gz),
            stroke: dormant ? "rgba(122, 146, 160, 0.24)" : "rgba(14, 120, 148, 0.24)",
            lw: 1.15,
            dash: [3, 3],
            sortKey: -camSpaceDist(gx, (gridY + y0) * 0.5, gz) - 1.2
          });
        }
      }

      // 2. 构建多折点玻璃环序列（密集全景下未选中的容器折叠为单段玻璃槽，消除重复切面开销）
      const activeVisRings = (isDenseAll && prof.visRings.length > 2)
        ? [prof.visRings[0], prof.visRings[prof.visRings.length - 1]]
        : prof.visRings;
      const glassRings = activeVisRings.map((vr, rIdx) => {
        const yVal = rIdx === 0 ? y0 : (rIdx === activeVisRings.length - 1 ? yTop : mapElevInVessel(vr.head));
        return makeRing(yVal, vr.ratio, 1.0);
      });

      const frameCol = sel
        ? "#d98218"
        : (hov ? "#0ea5c0" : (alarm ? "rgba(217, 72, 59, 0.78)" : (dormant ? "rgba(128, 150, 164, 0.46)" : "rgba(14, 122, 148, 0.44)")));
      const baseFill = dormant
        ? "rgba(210, 222, 228, 0.36)"
        : (alarm ? "rgba(255, 224, 218, 0.52)" : "rgba(210, 236, 245, 0.48)");
      const glassFillBack = dormant ? "rgba(226, 236, 240, 0.18)" : "rgba(228, 246, 252, 0.24)";
      const glassFillFront = dormant ? "rgba(232, 240, 244, 0.12)" : "rgba(236, 249, 253, 0.15)";

      // 槽底玻璃板
      drawItems.push({
        type: "poly",
        p: glassRings[0].map((pt) => proj(pt[0], pt[1], pt[2])),
        fill: baseFill,
        stroke: frameCol,
        lw: sel ? 1.8 : 1.0,
        sortKey: baseKey - 0.32,
        pickTarget: target
      });

      const sideNormals = seg
        ? [
          [-seg.nx, 0, -seg.nz],
          [seg.ux, 0, seg.uz],
          [seg.nx, 0, seg.nz],
          [-seg.ux, 0, -seg.uz]
        ]
        : [
          [0, 0, -1],
          [1, 0, 0],
          [0, 0, 1],
          [-1, 0, 0]
        ];

      // 逐折线段绘制四面半透明玻璃槽壁（背向面在液柱前绘制，正向面在液柱后绘制）
      for (let seg = 0; seg < glassRings.length - 1; seg++) {
        const rLo = glassRings[seg];
        const rHi = glassRings[seg + 1];
        for (let f = 0; f < 4; f++) {
          const nf = (f + 1) % 4;
          const quad = [rLo[f], rLo[nf], rHi[nf], rHi[f]];
          const mx = (quad[0][0] + quad[1][0] + quad[2][0] + quad[3][0]) * 0.25;
          const my = (quad[0][1] + quad[1][1] + quad[2][1] + quad[3][1]) * 0.25;
          const mz = (quad[0][2] + quad[1][2] + quad[2][2] + quad[3][2]) * 0.25;
          const nrm = sideNormals[f];
          const front = isFrontFace(nrm[0], nrm[1], nrm[2], mx, my, mz);

          drawItems.push({
            type: "poly",
            p: quad.map((pt) => proj(pt[0], pt[1], pt[2])),
            fill: front ? glassFillFront : glassFillBack,
            stroke: frameCol,
            lw: sel ? 1.25 : 0.82,
            dash: dormant && seg === glassRings.length - 2 ? [4, 3] : null,
            sortKey: baseKey + (front ? 0.20 : -0.22) + seg * 0.004,
            pickTarget: target
          });
        }

        // 中间折点浅色水平折痕环，直观展现分段容积折线形态
        if (seg > 0) {
          for (let f = 0; f < 4; f++) {
            const nf = (f + 1) % 4;
            drawItems.push({
              type: "line",
              a: proj(rLo[f][0], rLo[f][1], rLo[f][2]),
              b: proj(rLo[nf][0], rLo[nf][1], rLo[nf][2]),
              stroke: alarm ? "rgba(217, 72, 59, 0.24)" : "rgba(14, 122, 148, 0.20)",
              lw: 0.75,
              dash: [2, 3],
              sortKey: baseKey + 0.21
            });
          }
        }
      }

      // 3. 内部实时碧蓝/告警液柱（严格跟随折线表插值截面）
      const hasWater = c.volume_m3 > 1e-6 && vy.yHead > y0 + 0.015;
      if (hasWater) {
        const wRings = [{ y: y0 + 0.012, ratio: activeVisRings[0].ratio }];
        if (!isDenseAll) {
          for (let k = 1; k < prof.visRings.length - 1; k++) {
            const rk = prof.visRings[k];
            if (rk.head < c.head_m - 1e-4) {
              const yk = mapElevInVessel(rk.head);
              if (yk > y0 + 0.02 && yk < vy.yHead - 0.01) {
                wRings.push({ y: yk, ratio: rk.ratio });
              }
            }
          }
        }
        wRings.push({ y: Math.min(yTop - 0.01, vy.yHead), ratio: prof.ratioAtHead(c.head_m) });

        const liqTop = alarm ? "rgba(235, 102, 86, 0.76)" : "rgba(28, 186, 214, 0.78)";
        const liqSideLight = alarm ? "rgba(208, 78, 64, 0.58)" : "rgba(18, 150, 180, 0.56)";
        const liqSideShade = alarm ? "rgba(184, 62, 50, 0.64)" : "rgba(12, 122, 152, 0.62)";
        const liqEdge = alarm ? "rgba(255, 228, 220, 0.94)" : "rgba(222, 253, 255, 0.94)";

        for (let seg = 0; seg < wRings.length - 1; seg++) {
          const rA = makeRing(wRings[seg].y, wRings[seg].ratio, 0.955);
          const rB = makeRing(wRings[seg + 1].y, wRings[seg + 1].ratio, 0.955);
          for (let f = 0; f < 4; f++) {
            const nf = (f + 1) % 4;
            const quad = [rA[f], rA[nf], rB[nf], rB[f]];
            const mx = (quad[0][0] + quad[1][0] + quad[2][0] + quad[3][0]) * 0.25;
            const my = (quad[0][1] + quad[1][1] + quad[2][1] + quad[3][1]) * 0.25;
            const mz = (quad[0][2] + quad[1][2] + quad[2][2] + quad[3][2]) * 0.25;
            const nrm = sideNormals[f];
            const front = isFrontFace(nrm[0], nrm[1], nrm[2], mx, my, mz);
            drawItems.push({
              type: "poly",
              p: quad.map((pt) => proj(pt[0], pt[1], pt[2])),
              fill: f % 2 === 0 ? liqSideLight : liqSideShade,
              stroke: null,
              lw: 0,
              sortKey: baseKey + (front ? 0.04 : -0.06) + seg * 0.003,
              pickTarget: target
            });
          }
        }

        const topWaterRing = makeRing(wRings[wRings.length - 1].y, wRings[wRings.length - 1].ratio, 0.955);
        drawItems.push({
          type: "poly",
          p: topWaterRing.map((pt) => proj(pt[0], pt[1], pt[2])),
          fill: liqTop,
          stroke: liqEdge,
          lw: 1.35,
          sortKey: baseKey + 0.11,
          pickTarget: target
        });
      }

      // 4. 阈值警戒水平红环（has_threshold）
      if (c.has_threshold) {
        const thRatio = prof.ratioAtHead(c.threshold_head_m);
        const rTh = makeRing(clamp(vy.yThresh, y0 + 0.03, yTop - 0.02), thRatio, 0.99);
        for (let f = 0; f < 4; f++) {
          const nf = (f + 1) % 4;
          drawItems.push({
            type: "line",
            a: proj(rTh[f][0], rTh[f][1], rTh[f][2]),
            b: proj(rTh[nf][0], rTh[nf][1], rTh[nf][2]),
            stroke: "#d9483b",
            lw: alarm ? 1.8 : 1.4,
            dash: [4, 3],
            sortKey: baseKey + 0.25
          });
        }
      }

      // 5. 顶口边框或封闭零蒸发半透明盖板
      const topRing = glassRings[glassRings.length - 1];
      if (hasLid) {
        drawItems.push({
          type: "poly",
          p: topRing.map((pt) => proj(pt[0], pt[1], pt[2])),
          fill: "rgba(116, 156, 176, 0.62)",
          stroke: sel ? "#d98218" : "#0c8599",
          lw: sel ? 2.1 : 1.5,
          sortKey: baseKey + 0.29,
          pickTarget: target
        });
        const capInner = makeRing(yTop + 0.02, prof.visRings[prof.visRings.length - 1].ratio, 0.36);
        drawItems.push({
          type: "poly",
          p: capInner.map((pt) => proj(pt[0], pt[1], pt[2])),
          fill: "rgba(235, 247, 252, 0.78)",
          stroke: "#0c8599",
          lw: 1.1,
          sortKey: baseKey + 0.31,
          pickTarget: target
        });
      } else {
        for (let f = 0; f < 4; f++) {
          const nf = (f + 1) % 4;
          drawItems.push({
            type: "line",
            a: proj(topRing[f][0], topRing[f][1], topRing[f][2]),
            b: proj(topRing[nf][0], topRing[nf][1], topRing[nf][2]),
            stroke: frameCol,
            lw: sel ? 2.1 : (hov ? 1.6 : 1.08),
            dash: dormant ? [4, 3] : null,
            sortKey: baseKey + 0.28
          });
        }
      }
    }

    _emitSeepageBundles(model, vesselBoundsY, proj, camSpaceDist, drawItems) {
      const containers = this.scene.containers;
      const coords = model.layout.coords;

      for (let i = 0; i < containers.length; i++) {
        if (model.visibleContainerMask && !model.visibleContainerMask[i]) continue;
        const c = containers[i];
        if (c.seep_target < 0 || c.seep_target >= containers.length || c.seep_rate_ms <= 0) continue;
        if (model.visibleContainerMask && !model.visibleContainerMask[c.seep_target]) continue;
        const dst = c.seep_target;
        const pSrc = coords[i], pDst = coords[dst];
        const vySrc = vesselBoundsY[i], vyDst = vesselBoundsY[dst];
        if (!pSrc || !pDst || !vySrc || !vyDst) continue;

        const active = c.volume_m3 > 1e-4;
        const isAlarmSrc = this._isContainerAlarm(c, model);
        const col = isAlarmSrc
          ? (active ? "rgba(217, 72, 59, 0.62)" : "rgba(217, 72, 59, 0.28)")
          : (active ? "rgba(12, 133, 153, 0.58)" : "rgba(120, 148, 162, 0.30)");

        const offsets = Math.hypot(pSrc.x - pDst.x, pSrc.z - pDst.z) < 0.25
          ? [[-0.26, 0], [0, 0], [0.26, 0]]
          : [[0, 0]];

        const sk = -camSpaceDist((pSrc.x + pDst.x) * 0.5, (vySrc.y0 + vyDst.yTop) * 0.5, (pSrc.z + pDst.z) * 0.5) + 0.12;
        for (const [ox, oz] of offsets) {
          drawItems.push({
            type: "line",
            a: proj(pSrc.x + ox, vySrc.y0, pSrc.z + oz),
            b: proj(pDst.x + ox * 0.6, vyDst.yTop, pDst.z + oz * 0.6),
            stroke: col,
            lw: active ? 1.45 : 1.05,
            dash: [3, 3],
            dashOffset: active ? -this.flowPhase * 18 : 0,
            sortKey: sk
          });
        }
      }
    }

    _emitDoorsAndRibbons(model, vesselBoundsY, proj, camSpaceDist, drawItems, ribbons) {
      const containers = this.scene.containers;
      const doors = this.scene.doors;
      const coords = model.layout.coords;
      const profiles = model.profiles;
      const elev = model.elev;

      // 统计并联接触门以便横向错开排布，确保每道并联边界堰板和流带清晰独立
      const pairGroups = new Map();
      for (const d of doors) {
        if (model.visibleDoorMask && !model.visibleDoorMask[d.idx]) continue;
        const key = d.b >= 0 ? `${Math.min(d.a, d.b)}:${Math.max(d.a, d.b)}` : `exit:${d.a}:${d.idx}`;
        if (!pairGroups.has(key)) pairGroups.set(key, []);
        pairGroups.get(key).push(d);
      }
      for (const grp of pairGroups.values()) {
        if (grp.length > 1) {
          // 让带测试桩的主挡水边界居中
          grp.sort((a, b) => (a.sill_m - b.sill_m));
          const stubIdx = grp.findIndex((x) => x.has_stub);
          if (stubIdx >= 0 && stubIdx !== Math.floor(grp.length / 2)) {
            const mid = Math.floor(grp.length / 2);
            const tmp = grp[mid];
            grp[mid] = grp[stubIdx];
            grp[stubIdx] = tmp;
          }
        }
      }

      const parallelSlot = new Map();
      for (const grp of pairGroups.values()) {
        grp.forEach((d, idx) => {
          parallelSlot.set(d.idx, { slot: idx - (grp.length - 1) * 0.5, count: grp.length });
        });
      }

      const denseMode = (model.visibleCount || containers.length) > 36;
      for (const d of doors) {
        if (model.visibleDoorMask && !model.visibleDoorMask[d.idx]) continue;
        const cA = containers[d.a];
        const pA = coords[d.a];
        const vyA = vesselBoundsY[d.a];
        if (!cA || !pA || !vyA) continue;

        const target = { type: "door", idx: d.idx };
        const sel = this._isSelected(target);
        const hov = this._isHovered(target);
        const broken = d.has_stub && (d.breached || d.eroding || d.sill_m < d.init_sill_m - 0.05);
        const closed = d.conductance <= 1e-6;

        // 情况 A：外部无边出口（b == -1）
        if (d.b < 0) {
          const segA = (model.hasWorldXZ && model.layout.segEndpoints) ? model.layout.segEndpoints[d.a] : null;
          let dirX = 0, dirZ = 1, lipX = 0, lipZ = 0, hw = 0.52;
          if (segA) {
            dirX = segA.ux;
            dirZ = segA.uz;
            lipX = segA.q1.x + dirX * 0.14;
            lipZ = segA.q1.z + dirZ * 0.14;
            hw = clamp(segA.wVis * 0.62, 0.18, 0.48);
          } else if (model.hasWorldXZ) {
            const rLen = Math.hypot(pA.x, pA.z);
            dirX = rLen > 1e-3 ? pA.x / rLen : 0;
            dirZ = rLen > 1e-3 ? pA.z / rLen : 1;
            lipX = pA.x + dirX * (profiles[d.a].tw * 0.5 + 0.14);
            lipZ = pA.z + dirZ * (profiles[d.a].td * 0.5 + 0.14);
            hw = clamp(profiles[d.a].tw * 0.36, 0.20, 0.50);
          } else {
            const goRight = pA.x > model.layout.bounds.maxX - 3.6 && Math.abs(pA.z) < 3.2;
            dirX = goRight ? 1 : 0;
            dirZ = goRight ? 0 : 1;
            lipX = pA.x + dirX * (profiles[d.a].tw * 0.5 + 0.16);
            lipZ = pA.z + dirZ * (profiles[d.a].td * 0.5 + 0.16);
          }
          const perpX = -dirZ, perpZ = dirX;
          const yBase = vyA.y0;
          const ySill = clamp(elev.elevToY(d.sill_m), yBase + 0.12, vyA.yTop);

          // 出口门槛堰板
          const platePts = [
            [lipX - perpX * hw, yBase, lipZ - perpZ * hw],
            [lipX + perpX * hw, yBase, lipZ + perpZ * hw],
            [lipX + perpX * hw, ySill, lipZ + perpZ * hw],
            [lipX - perpX * hw, ySill, lipZ - perpZ * hw]
          ];
          drawItems.push({
            type: "poly",
            p: platePts.map((pt) => proj(pt[0], pt[1], pt[2])),
            fill: closed ? "rgba(140, 162, 174, 0.30)" : "rgba(217, 130, 24, 0.28)",
            stroke: sel ? "#d98218" : (closed ? "#7e96a4" : "#c97a16"),
            lw: sel ? 2.0 : 1.2,
            dash: closed ? [3, 2] : null,
            sortKey: -camSpaceDist(lipX, (yBase + ySill) * 0.5, lipZ) + 0.34,
            pickTarget: target
          });

          // 垂向透明跌落水柱（随 waterfall_inflight_m3 与实时流量动态缩放，归零自动消失）
          const activeDrop = d.waterfall_inflight_m3 > 1e-3 || d.flow_m3s > 1e-3;
          if (activeDrop) {
            const maxStr = model.hasWorldXZ ? 0.36 : 0.72;
            const strength = clamp(
              Math.log10(1 + d.waterfall_inflight_m3 * 0.08 + d.flow_m3s * 0.45) * (model.hasWorldXZ ? 0.30 : 0.52),
              0.14,
              maxStr
            );
            const yOut = Math.max(ySill, Math.min(vyA.yHead, vyA.yTop));
            const yDrop = elev.gridY - (model.hasWorldXZ ? 0.65 : 1.15);
            const colX = lipX + dirX * 0.18;
            const colZ = lipZ + dirZ * 0.18;
            const botX = colX + dirX * 0.20;
            const botZ = colZ + dirZ * 0.20;

            const outerCol = [
              [colX - perpX * strength, yOut, colZ - perpZ * strength],
              [colX + perpX * strength, yOut, colZ + perpZ * strength],
              [botX + perpX * strength * 0.72, yDrop, botZ + perpZ * strength * 0.72],
              [botX - perpX * strength * 0.72, yDrop, botZ - perpZ * strength * 0.72]
            ];
            const sk = -camSpaceDist(colX, (yOut + yDrop) * 0.5, colZ) + 0.40;
            drawItems.push({
              type: "poly",
              p: outerCol.map((pt) => proj(pt[0], pt[1], pt[2])),
              fill: "rgba(26, 188, 218, 0.52)",
              stroke: sel ? "#d98218" : "rgba(255, 255, 255, 0.82)",
              lw: sel ? 1.8 : 1.15,
              sortKey: sk,
              pickTarget: target
            });

            drawItems.push({
              type: "line",
              a: proj(colX, yOut - 0.05, colZ),
              b: proj(botX, yDrop + 0.08, botZ),
              stroke: "rgba(240, 253, 255, 0.85)",
              lw: Math.max(1.4, strength * 3.2),
              dash: [5, 5],
              dashOffset: -this.flowPhase * 30,
              sortKey: sk + 0.02
            });
          }
          continue;
        }

        // 情况 B：容器间接触边界（a <-> b）
        const cB = containers[d.b];
        const pB = coords[d.b];
        const vyB = vesselBoundsY[d.b];
        if (!cB || !pB || !vyB) continue;

        if (model.hasWorldXZ) {
          const pair = this._facingAnchorPair3D(model, d.a, d.b);
          const slotInfo = parallelSlot.get(d.idx) || { slot: 0, count: 1 };
          const latShift = slotInfo.slot * 0.36;
          const wx = pair.mid.x + pair.px * latShift;
          const wz = pair.mid.z + pair.pz * latShift;
          const yBase = Math.min(vyA.y0, vyB.y0);
          const sillModified = Math.abs(d.sill_m - d.default_sill_m) > 0.02;
          const ySill = clamp(
            Math.max(yBase + 0.14, elev.elevToY(d.sill_m)),
            yBase + 0.14,
            Math.max(vyA.yTop, vyB.yTop) + 0.05
          );
          const segA = model.layout.segEndpoints && model.layout.segEndpoints[d.a];
          const segB = model.layout.segEndpoints && model.layout.segEndpoints[d.b];
          const refW = segA ? segA.wVis : (segB ? segB.wVis : Math.min(profiles[d.a].tw, profiles[d.b].tw));
          const plateHalfW = clamp(refW * 0.58, 0.16, 0.48);

          if (!d.is_bypass) {
            const showWeirPlate = !denseMode || sel || hov || sillModified ||
              cB.wakes_from_dry || cA.wakes_from_dry || Math.abs(d.flow_m3s) > 0.05;
            if (showWeirPlate) {
              const plateFill = sel
                ? "rgba(217, 130, 24, 0.46)"
                : (sillModified ? "rgba(217, 72, 59, 0.36)" : "rgba(217, 130, 24, 0.24)");
              const plateStroke = sel ? "#d98218" : (hov ? "#0ea5c0" : (sillModified ? "#d9483b" : "#c97a16"));
              const sillPts = [
                [wx - pair.px * plateHalfW, yBase, wz - pair.pz * plateHalfW],
                [wx + pair.px * plateHalfW, yBase, wz + pair.pz * plateHalfW],
                [wx + pair.px * plateHalfW, ySill, wz + pair.pz * plateHalfW],
                [wx - pair.px * plateHalfW, ySill, wz - pair.pz * plateHalfW]
              ];
              drawItems.push({
                type: "poly",
                p: sillPts.map((pt) => proj(pt[0], pt[1], pt[2])),
                fill: plateFill,
                stroke: plateStroke,
                lw: (sel || sillModified) ? 1.8 : 1.05,
                dash: closed ? [3, 2] : null,
                sortKey: -camSpaceDist(wx, (yBase + ySill) * 0.5, wz) + 0.36,
                pickTarget: target
              });
            }
          }

          const q = d.flow_m3s;
          const backflow = d.two_way && q < -1e-4;
          const fromPt = backflow ? pair.bPt : pair.aPt;
          const toPt = backflow ? pair.aPt : pair.bPt;
          const vySrc = backflow ? vyB : vyA;
          const vyDst = backflow ? vyA : vyB;
          const dstC = backflow ? cA : cB;

          const start3 = [
            fromPt.x + pair.px * latShift * 0.7,
            clamp(Math.max(ySill, vySrc.yHead), vySrc.y0 + 0.08, vySrc.yTop),
            fromPt.z + pair.pz * latShift * 0.7
          ];
          const end3 = [
            toPt.x + pair.px * latShift * 0.7,
            clamp(Math.max(vyDst.yHead, vyDst.y0 + 0.10), vyDst.y0 + 0.08, vyDst.yTop),
            toPt.z + pair.pz * latShift * 0.7
          ];

          ribbons.push({
            door: d,
            target,
            start3,
            weir3: [wx, d.is_bypass ? Math.max(start3[1], end3[1]) + 0.35 : Math.max(ySill, Math.min(vySrc.yHead, vySrc.yTop)), wz],
            end3,
            absQ: Math.abs(q),
            backflow,
            closed,
            broken: this._isContainerAlarm(dstC, model) && Math.abs(q) > 0.05,
            crossBandDrop: false,
            sel
          });
          continue;
        }

        const dx = pB.x - pA.x;
        const dz = pB.z - pA.z;
        const len = Math.max(1e-3, Math.hypot(dx, dz));
        const ux = dx / len, uz = dz / len;
        const px = -uz, pz = ux;

        const slotInfo = parallelSlot.get(d.idx) || { slot: 0, count: 1 };
        const latShift = slotInfo.slot * 0.82;

        // 堰板安放在上游容器出流侧（约 42% 间距处）
        const wx = lerp(pA.x, pB.x, 0.42) + px * latShift;
        const wz = lerp(pA.z, pB.z, 0.42) + pz * latShift;
        const floorM = d.has_stub && d.base_sill_m > 0
          ? Math.min(cA.bed_m, d.base_sill_m)
          : (d.two_way ? Math.max(cA.bed_m, cB.bed_m) : cA.bed_m);
        const yBase = elev.elevToY(floorM);
        const ySill = Math.max(yBase + 0.14, elev.elevToY(d.sill_m));
        const plateHalfW = d.has_stub ? (slotInfo.count > 1 ? 0.58 : 1.05) : (slotInfo.count > 1 ? 0.34 : 0.56);
        const skPlate = -camSpaceDist(wx, (yBase + ySill) * 0.5, wz) + 0.36;

        if (broken && d.init_sill_m > d.sill_m + 0.04) {
          const yOrig = Math.max(ySill + 0.12, elev.elevToY(d.init_sill_m));
          const ghostPts = [
            [wx - px * plateHalfW, yBase, wz - pz * plateHalfW],
            [wx + px * plateHalfW, yBase, wz + pz * plateHalfW],
            [wx + px * plateHalfW, yOrig, wz + pz * plateHalfW],
            [wx - px * plateHalfW, yOrig, wz - pz * plateHalfW]
          ];
          drawItems.push({
            type: "poly",
            p: ghostPts.map((pt) => proj(pt[0], pt[1], pt[2])),
            fill: "rgba(217, 72, 59, 0.10)",
            stroke: "rgba(217, 72, 59, 0.55)",
            lw: 1.15,
            dash: [4, 3],
            sortKey: skPlate - 0.02,
            pickTarget: target
          });
        }

        const plateFill = broken
          ? "rgba(217, 72, 59, 0.42)"
          : (sel ? "rgba(217, 130, 24, 0.40)" : (d.has_stub ? "rgba(217, 130, 24, 0.28)" : (closed ? "rgba(140, 162, 174, 0.26)" : "rgba(217, 130, 24, 0.20)")));
        const plateStroke = sel
          ? "#d98218"
          : (hov ? "#0ea5c0" : (broken ? "#d9483b" : (closed ? "#7e96a4" : "#c97a16")));

        const sillPts = [
          [wx - px * plateHalfW, yBase, wz - pz * plateHalfW],
          [wx + px * plateHalfW, yBase, wz + pz * plateHalfW],
          [wx + px * plateHalfW, ySill, wz + pz * plateHalfW],
          [wx - px * plateHalfW, ySill, wz - pz * plateHalfW]
        ];
        drawItems.push({
          type: "poly",
          p: sillPts.map((pt) => proj(pt[0], pt[1], pt[2])),
          fill: plateFill,
          stroke: plateStroke,
          lw: (sel || broken) ? 1.85 : 1.15,
          dash: closed ? [3, 2] : null,
          sortKey: skPlate,
          pickTarget: target
        });

        const q = d.flow_m3s;
        const backflow = d.two_way && q < -1e-4;
        const srcIdx = backflow ? d.b : d.a;
        const dstIdx = backflow ? d.a : d.b;
        const pSrc = coords[srcIdx], pDst = coords[dstIdx];
        const vySrc = vesselBoundsY[srcIdx], vyDst = vesselBoundsY[dstIdx];
        const profSrc = profiles[srcIdx], profDst = profiles[dstIdx];
        const fDirX = backflow ? -ux : ux;
        const fDirZ = backflow ? -uz : uz;

        const rOut = Math.min(profSrc.tw, profSrc.td) * 0.44;
        const rIn = Math.min(profDst.tw, profDst.td) * 0.44;
        const start3 = [
          pSrc.x + fDirX * rOut + px * latShift * 0.72,
          clamp(Math.max(ySill, vySrc.yHead), vySrc.y0 + 0.08, vySrc.yTop),
          pSrc.z + fDirZ * rOut + pz * latShift * 0.72
        ];
        const end3 = [
          pDst.x - fDirX * rIn + px * latShift * 0.72,
          clamp(Math.max(vyDst.yHead, vyDst.y0 + 0.12), vyDst.y0 + 0.08, vyDst.yTop),
          pDst.z - fDirZ * rIn + pz * latShift * 0.72
        ];

        const crossBandDrop = Math.abs(containers[srcIdx].bed_m - containers[dstIdx].bed_m) > 85.0;
        const dstAlarm = this._isContainerAlarm(containers[dstIdx], model);

        ribbons.push({
          door: d,
          target,
          start3,
          weir3: [wx, Math.max(ySill, Math.min(vySrc.yHead, vySrc.yTop)), wz],
          end3,
          absQ: Math.abs(q),
          backflow,
          closed,
          broken: broken || (dstAlarm && Math.abs(q) > 0.05),
          crossBandDrop,
          sel
        });
      }
    }

    _emitPumpEnergyLoops(model, vesselBoundsY, proj, camSpaceDist, isFrontFace, drawItems, pumpOverlays, tags) {
      const pumps = this.scene.pumps || [];
      if (pumps.length === 0) return;

      const coords = model.layout.coords;
      const profiles = model.profiles;
      const elev = model.elev;

      for (const pump of pumps) {
        const dDoor = this.scene.doors[pump.drive_door];
        const pSrc = coords[pump.pump_src];
        const pDst = coords[pump.pump_dst];
        const vySrc = vesselBoundsY[pump.pump_src];
        const vyDst = vesselBoundsY[pump.pump_dst];
        if (!dDoor || !pSrc || !pDst || !vySrc || !vyDst) continue;

        const pa = coords[dDoor.a], pb = coords[dDoor.b];
        const vya = vesselBoundsY[dDoor.a], vyb = vesselBoundsY[dDoor.b];
        if (!pa || !pb || !vya || !vyb) continue;

        // 驱动流道中点上的抽象「通道取能环」锚点
        const ring3 = [
          lerp(pa.x, pb.x, 0.52),
          lerp(Math.max(elev.elevToY(dDoor.sill_m), vya.yHead), vyb.yHead, 0.48) + 0.25,
          lerp(pa.z, pb.z, 0.52)
        ];

        // 琥珀色虚线回流管三维弧线控制点（绕到后侧，不遮挡正面驱动流带）
        const backZ = Math.min(pSrc.z, pDst.z) - 2.1;
        const retStart3 = [pSrc.x, clamp(vySrc.yHead, vySrc.y0 + 0.1, vySrc.yTop), pSrc.z - profiles[pump.pump_src].td * 0.42];
        const retCtrl3 = [lerp(pSrc.x, pDst.x, 0.5), Math.max(vySrc.yTop, vyDst.yTop) + 1.05, backZ];
        const retEnd3 = [pDst.x, vyDst.yTop - 0.05, pDst.z - profiles[pump.pump_dst].td * 0.42];

        pumpOverlays.push({
          pump,
          doorTarget: { type: "door", idx: dDoor.idx },
          ring3,
          retStart3,
          retCtrl3,
          retEnd3
        });

        tags.push({
          pt: ring3,
          target: { type: "door", idx: dDoor.idx },
          title: `通道取能环 (η=${Math.round(pump.lift_ratio * 100)}%)`,
          sub: `取能流 ${pump.drive_flow_m3s.toFixed(2)} → 回流 ${pump.pump_flow_m3s.toFixed(2)} m³/s`,
          theme: this._tagTheme({ type: "door", idx: dDoor.idx }, false, pump.drive_flow_m3s <= 1e-4),
          priority: 100
        });
      }

      // 右后侧通用「重力势能标尺柱」（直观核验单调耗散 η < 1）
      const ledger = this.scene.ledger;
      if (ledger && ledger.initial_energy_mj > 0) {
        const bnd = model.layout.bounds;
        const px = bnd.maxX - 0.8;
        const pz = bnd.minZ + 0.8;
        const yBot = elev.gridY;
        const yMax = elev.gridY + Math.min(6.2, elev.topY * 0.72);
        const eRatio = clamp(ledger.potential_energy_mj / ledger.initial_energy_mj, 0.0, 1.0);
        const yFill = lerp(yBot, yMax, eRatio);
        const rx = 0.46, rz = 0.40;
        const sk = -camSpaceDist(px, (yBot + yMax) * 0.5, pz);

        const ring = (yVal, s) => [
          [px - rx * s, yVal, pz - rz * s],
          [px + rx * s, yVal, pz - rz * s],
          [px + rx * s, yVal, pz + rz * s],
          [px - rx * s, yVal, pz + rz * s]
        ];
        const r0 = ring(yBot, 1.0);
        const r1 = ring(yMax, 1.0);
        const sideNormals = [[0, 0, -1], [1, 0, 0], [0, 0, 1], [-1, 0, 0]];

        for (let f = 0; f < 4; f++) {
          const nf = (f + 1) % 4;
          const quad = [r0[f], r0[nf], r1[nf], r1[f]];
          const front = isFrontFace(sideNormals[f][0], 0, sideNormals[f][2], px, (yBot + yMax) * 0.5, pz);
          drawItems.push({
            type: "poly",
            p: quad.map((pt) => proj(pt[0], pt[1], pt[2])),
            fill: "rgba(255, 248, 232, 0.22)",
            stroke: "rgba(201, 122, 22, 0.42)",
            lw: 0.9,
            sortKey: sk + (front ? 0.18 : -0.18)
          });
        }

        if (eRatio > 0.005) {
          const rf0 = ring(yBot + 0.02, 0.92);
          const rf1 = ring(yFill, 0.92);
          for (let f = 0; f < 4; f++) {
            const nf = (f + 1) % 4;
            drawItems.push({
              type: "poly",
              p: [rf0[f], rf0[nf], rf1[nf], rf1[f]].map((pt) => proj(pt[0], pt[1], pt[2])),
              fill: f % 2 === 0 ? "rgba(224, 142, 32, 0.65)" : "rgba(196, 118, 18, 0.70)",
              stroke: null,
              sortKey: sk + 0.02
            });
          }
          drawItems.push({
            type: "poly",
            p: rf1.map((pt) => proj(pt[0], pt[1], pt[2])),
            fill: "rgba(242, 168, 52, 0.86)",
            stroke: "rgba(255, 246, 225, 0.95)",
            lw: 1.2,
            sortKey: sk + 0.08
          });
        }

        tags.push({
          pt: [px, yMax + 0.15, pz],
          target: null,
          title: "势能标尺柱（单调耗散）",
          sub: `${ledger.potential_energy_mj.toFixed(2)} MJ (${Math.round(eRatio * 100)}%)`,
          theme: "normal",
          priority: 85
        });
      }
    }

    _drawFlowRibbon(ctx, proj, rb) {
      const a = proj(rb.start3[0], rb.start3[1], rb.start3[2]);
      const w = proj(rb.weir3[0], rb.weir3[1], rb.weir3[2]);
      const b = proj(rb.end3[0], rb.end3[1], rb.end3[2]);

      const active = !rb.closed && rb.absQ > 1e-4;
      const isBypass = Boolean(rb.door.is_bypass);
      const cpx = rb.crossBandDrop ? lerp(a.x, b.x, 0.32) : (w.x * 0.6 + (a.x + b.x) * 0.2);
      const cpy = rb.crossBandDrop
        ? lerp(a.y, b.y, 0.22)
        : (isBypass ? (Math.min(a.y, b.y) - 16) : (Math.min(a.y, w.y) - (active ? 6 : 3)));

      let col = "#0c92ab";
      if (rb.sel) col = "#d98218";
      else if (rb.broken) col = "#d9483b";
      else if (isBypass) col = active ? "#3b5bdb" : "rgba(92, 114, 168, 0.52)";
      else if (rb.backflow) col = "#086e87";
      else if (!active) col = "rgba(138, 162, 176, 0.42)";

      const lw = !active
        ? 1.3
        : clamp((isBypass ? 1.8 : 2.1) + Math.log10(1 + rb.absQ) * (rb.crossBandDrop ? 1.55 : 1.05), 1.9, 5.4);

      ctx.save();
      if (active && !isBypass) {
        ctx.strokeStyle = "rgba(255, 255, 255, 0.80)";
        ctx.lineWidth = lw + 2.2;
        ctx.lineCap = "round";
        ctx.beginPath();
        ctx.moveTo(a.x, a.y);
        ctx.quadraticCurveTo(cpx, cpy, b.x, b.y);
        ctx.stroke();
      } else if (isBypass) {
        ctx.setLineDash([6, 4]);
      } else {
        ctx.setLineDash([5, 4]);
      }

      ctx.strokeStyle = col;
      ctx.lineWidth = lw;
      ctx.lineCap = "round";
      ctx.beginPath();
      ctx.moveTo(a.x, a.y);
      ctx.quadraticCurveTo(cpx, cpy, b.x, b.y);
      ctx.stroke();
      ctx.setLineDash([]);

      // 实时流动光点（流速越快光点越亮）
      if (active) {
        const dotCount = rb.crossBandDrop ? 4 : 2;
        for (let k = 0; k < dotCount; k++) {
          const t = (this.flowPhase + k / dotCount) % 1.0;
          const omt = 1 - t;
          const qx = omt * omt * a.x + 2 * omt * t * cpx + t * t * b.x;
          const qy = omt * omt * a.y + 2 * omt * t * cpy + t * t * b.y;
          ctx.fillStyle = rb.broken ? "#ffe6e2" : "#e6fcff";
          ctx.strokeStyle = col;
          ctx.lineWidth = 1.1;
          ctx.beginPath();
          ctx.arc(qx, qy, clamp(lw * 0.48, 1.8, 3.0), 0, Math.PI * 2);
          ctx.fill();
          ctx.stroke();
        }
      }

      // 末端有向箭头
      if (active || rb.sel || rb.door.has_stub) {
        const ang = Math.atan2(b.y - cpy, b.x - cpx);
        const headLen = active ? 8.8 : 6.8;
        ctx.fillStyle = col;
        ctx.beginPath();
        ctx.moveTo(b.x, b.y);
        ctx.lineTo(b.x - headLen * Math.cos(ang - 0.40), b.y - headLen * Math.sin(ang - 0.40));
        ctx.lineTo(b.x - headLen * Math.cos(ang + 0.40), b.y - headLen * Math.sin(ang + 0.40));
        ctx.closePath();
        ctx.fill();
      }
      ctx.restore();

      // 流带中点可点击拾取对应接触门
      const midX = 0.25 * a.x + 0.5 * cpx + 0.25 * b.x;
      const midY = 0.25 * a.y + 0.5 * cpy + 0.25 * b.y;
      this.pickZones.push({
        kind: "rect",
        x: midX - 11,
        y: midY - 11,
        w: 22,
        h: 22,
        target: rb.target
      });
    }

    _drawPumpOverlay(ctx, proj, po) {
      const { pump, doorTarget, ring3, retStart3, retCtrl3, retEnd3 } = po;
      const active = pump.pump_flow_m3s > 1e-4;

      // 1. 琥珀色虚线回流管 + 动态回流脉冲点
      const s = proj(retStart3[0], retStart3[1], retStart3[2]);
      const c = proj(retCtrl3[0], retCtrl3[1], retCtrl3[2]);
      const e = proj(retEnd3[0], retEnd3[1], retEnd3[2]);

      ctx.save();
      ctx.strokeStyle = active ? "#c97a16" : "rgba(140, 158, 168, 0.55)";
      ctx.lineWidth = active ? 2.6 : 1.7;
      ctx.setLineDash([7, 5]);
      if (active) ctx.lineDashOffset = -this.flowPhase * 28;
      ctx.beginPath();
      ctx.moveTo(s.x, s.y);
      ctx.quadraticCurveTo(c.x, c.y, e.x, e.y);
      ctx.stroke();
      ctx.setLineDash([]);

      if (active) {
        for (let k = 0; k < 2; k++) {
          const t = (this.flowPhase + k * 0.5) % 1.0;
          const omt = 1 - t;
          const qx = omt * omt * s.x + 2 * omt * t * c.x + t * t * e.x;
          const qy = omt * omt * s.y + 2 * omt * t * c.y + t * t * e.y;
          ctx.fillStyle = "#fff6e3";
          ctx.strokeStyle = "#c97a16";
          ctx.lineWidth = 1.3;
          ctx.beginPath();
          ctx.arc(qx, qy, 2.8, 0, Math.PI * 2);
          ctx.fill();
          ctx.stroke();
        }
      }

      const ang = Math.atan2(e.y - c.y, e.x - c.x);
      ctx.fillStyle = active ? "#c97a16" : "rgba(140, 158, 168, 0.7)";
      ctx.beginPath();
      ctx.moveTo(e.x, e.y);
      ctx.lineTo(e.x - 8.5 * Math.cos(ang - 0.4), e.y - 8.5 * Math.sin(ang - 0.4));
      ctx.lineTo(e.x - 8.5 * Math.cos(ang + 0.4), e.y - 8.5 * Math.sin(ang + 0.4));
      ctx.closePath();
      ctx.fill();

      // 2. 抽象「通道取能环（双同心环）」
      const rp = proj(ring3[0], ring3[1], ring3[2]);
      const rOuter = clamp(18 * rp.persp * this.cam.zoom, 13, 28);
      const rInner = rOuter * 0.62;
      const sel = this._isSelected(doorTarget);

      ctx.shadowColor = "rgba(12, 133, 153, 0.18)";
      ctx.shadowBlur = 10;
      ctx.fillStyle = "rgba(255, 255, 255, 0.86)";
      ctx.strokeStyle = sel ? "#d98218" : (active ? "#0c8599" : "#8ba1ae");
      ctx.lineWidth = sel ? 2.4 : 2.0;
      ctx.beginPath();
      ctx.arc(rp.x, rp.y, rOuter, 0, Math.PI * 2);
      ctx.fill();
      ctx.stroke();
      ctx.shadowColor = "transparent";

      // 内层旋转相位虚线环（代表取能增阻与功率输出）
      ctx.save();
      ctx.translate(rp.x, rp.y);
      ctx.rotate(this.ringPhase);
      ctx.strokeStyle = active ? "#c97a16" : "#9ab0bc";
      ctx.lineWidth = 2.0;
      ctx.setLineDash([5, 4]);
      ctx.beginPath();
      ctx.arc(0, 0, rInner, 0, Math.PI * 2);
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.restore();

      ctx.fillStyle = active ? "#0c8599" : "#8ba1ae";
      ctx.beginPath();
      ctx.arc(rp.x, rp.y, 3.6, 0, Math.PI * 2);
      ctx.fill();
      ctx.restore();

      this.pickZones.push({
        kind: "rect",
        x: rp.x - rOuter,
        y: rp.y - rOuter,
        w: rOuter * 2,
        h: rOuter * 2,
        target: doorTarget
      });
    }

    _tagTheme(target, isRed, isDormant) {
      if (this._isSelected(target)) return "gold";
      if (isRed) return "red";
      if (isDormant) return "dormant";
      return "normal";
    }

    // -----------------------------------------------------------------------
    // 纯数据驱动显著性标注自动筛选与径向防重叠排布
    // -----------------------------------------------------------------------
    _collectSalientTags(model, vesselBoundsY, tags) {
      const containers = this.scene.containers;
      const doors = this.scene.doors;
      const coords = model.layout.coords;
      const isSub = model.layout.isSubsurface;
      const visC = model.visibleContainerMask;
      const visD = model.visibleDoorMask;
      const largeMode = (model.visibleCount || containers.length) > 24;
      const addedKeys = new Set(tags.map((t) => t.target ? `${t.target.type}:${t.target.idx}` : ""));

      // 1. 关键接触边界标注：带测试桩边界、跨高程带瀑布门、最主要的离岛跌落出口、以及当前选中/悬停门
      let primaryExitDoor = null;
      for (const d of doors) {
        if (visD && !visD[d.idx]) continue;
        if (d.b < 0) {
          if (!primaryExitDoor ||
              d.waterfall_inflight_m3 > primaryExitDoor.waterfall_inflight_m3 + 0.1 ||
              (d.default_conductance || d.conductance) > (primaryExitDoor.default_conductance || primaryExitDoor.conductance) && d.conductance > 0) {
            // 优先选活跃或主河道常开跌落口
            if (!primaryExitDoor || d.flow_m3s > 0.01 || d.waterfall_inflight_m3 > 0.01 || primaryExitDoor.conductance <= 0) {
              primaryExitDoor = d;
            }
          }
        }
      }

      for (const d of doors) {
        if (visD && !visD[d.idx]) continue;
        const target = { type: "door", idx: d.idx };
        const tKey = `door:${d.idx}`;
        if (addedKeys.has(tKey)) continue;

        const isSelOrHov = this._isSelected(target) || this._isHovered(target);
        const isCrossBand = !largeMode && d.b >= 0 && Math.abs(containers[d.a].bed_m - containers[d.b].bed_m) > 85.0;
        const isPrimaryExit = !largeMode && primaryExitDoor && primaryExitDoor.idx === d.idx;
        const isActiveWakeDoor = largeMode && d.b >= 0 && containers[d.b] && containers[d.b].wakes_from_dry &&
          (Math.abs(d.flow_m3s) > 0.05 || Math.abs(d.sill_m - d.default_sill_m) > 0.05);

        if (!d.has_stub && !isCrossBand && !isPrimaryExit && !isActiveWakeDoor && !isSelOrHov) continue;

        if (d.b < 0) {
          const anchor = this._doorAnchor3D(model, d.idx);
          const pt = [anchor.x, Math.max(model.elev.gridY - 0.3, anchor.y - 0.2), anchor.z];
          const sub = d.feeds_waterfall
            ? `空中在途 ${d.waterfall_inflight_m3.toFixed(1)} m³`
            : `门槛 ${d.sill_m.toFixed(1)}m · ${d.flow_m3s.toFixed(1)} m³/s`;
          tags.push({
            pt,
            target,
            title: d.name,
            sub,
            theme: this._tagTheme(target, false, d.conductance <= 1e-6 && d.waterfall_inflight_m3 <= 1e-3),
            priority: isSelOrHov ? 120 : 75
          });
          addedKeys.add(tKey);
        } else {
          const anchor = this._doorAnchor3D(model, d.idx);
          const broken = d.has_stub && (d.breached || d.eroding || d.sill_m < d.init_sill_m - 0.05);
          const yMid = isCrossBand
            ? lerp(vesselBoundsY[d.a].y0, vesselBoundsY[d.b].yTop, 0.5)
            : anchor.y;
          const pt = [anchor.x, yMid, anchor.z];

          let title = d.name;
          let sub = `门槛 ${d.sill_m.toFixed(1)}m · ${d.flow_m3s.toFixed(1)} m³/s`;
          if (d.has_stub) {
            if (broken) {
              title = `⚠ ${d.name}（测试桩失稳）`;
              sub = `门槛 ${d.init_sill_m.toFixed(0)}m→${d.sill_m.toFixed(1)}m · ${d.flow_m3s.toFixed(1)} m³/s`;
            } else if (d.stub_mode === "rigid") {
              title = `${d.name}（刚性）`;
            } else {
              title = `${d.name}（测试桩）`;
            }
          } else if (isCrossBand) {
            sub = `实时倾泻 ${d.flow_m3s.toFixed(1)} m³/s`;
          }

          tags.push({
            pt,
            target,
            title,
            sub,
            theme: this._tagTheme(target, broken, d.conductance <= 1e-6 && Math.abs(d.flow_m3s) <= 1e-4),
            priority: isSelOrHov ? 120 : (broken ? 105 : 88)
          });
          addedKeys.add(tKey);
        }
      }

      // 2. 容器显著性评分自动挑选（纯几何面积/唤醒状态驱动，零业务类型硬编码）
      const candidates = [];
      for (let i = 0; i < containers.length; i++) {
        if (visC && !visC[i]) continue;
        const c = containers[i];
        const target = { type: "container", idx: i };
        const isSelOrHov = this._isSelected(target) || this._isHovered(target);

        if (isSub[i] && !isSelOrHov) continue;

        if (largeMode) {
          const alarm = this._isContainerAlarm(c, model);
          if (!isSelOrHov && !alarm && c.has_segment && (model.visibleCount || 0) > 42) continue;
          if (!isSelOrHov && !alarm && c.dormant) continue;

          let score = Math.log10(10 + model.profiles[i].maxArea) * 18;
          if (isSelOrHov) score += 800;
          if (alarm) score += 420;
          if (!c.has_segment) score += 75;
          candidates.push({ idx: i, score, isSelOrHov });
          continue;
        }

        const inDoors = doors.filter((d) => d.b === i);
        const outDoors = doors.filter((d) => d.a === i && d.b >= 0);
        const isMinorSerialStep = !isSelOrHov && !c.has_threshold && !c.is_movable && c.rain_zone === 0 &&
          inDoors.length === 1 && outDoors.length === 1 && model.profiles[i].isNarrowChannel;
        if (isMinorSerialStep) continue;

        let score = Math.log10(10 + model.profiles[i].maxArea) * 14;
        if (isSelOrHov) score += 500;
        if (c.threshold_active) score += 170;
        else if (c.has_threshold && model.profiles[i].maxArea >= 500) score += 48;
        if (c.rain_zone > 0) score += 70;
        if (c.is_movable) score += 68;
        if (c.seep_target >= 0 && isSub[c.seep_target] && model.profiles[i].maxArea >= 500) score += 32;

        candidates.push({ idx: i, score, isSelOrHov });
      }

      candidates.sort((a, b) => b.score - a.score);
      const maxContainerTags = Math.min(largeMode ? 7 : 8, candidates.length);

      for (let k = 0; k < candidates.length; k++) {
        const cand = candidates[k];
        if (k >= maxContainerTags && !cand.isSelOrHov) continue;
        const i = cand.idx;
        const c = containers[i];
        const target = { type: "container", idx: i };
        const pos = coords[i];
        const vy = vesselBoundsY[i];
        const alarm = this._isContainerAlarm(c, model);

        const backflowDoor = doors.find((d) => d.two_way && (d.a === i || d.b === i) && d.flow_m3s < -0.05);

        let title = c.name;
        if (!model.hasWorldXZ) {
          if (alarm) {
            title = `★ ${c.name}（越线）`;
          } else if (backflowDoor && c.rain_zone > 0) {
            title = `${c.name}（倒流中 ⇄）`;
          } else if (c.rain_zone > 0) {
            title = `${c.name}（独立通量区）`;
          } else if (c.dormant && !c.is_movable) {
            title = `${c.name}（休眠）`;
          }
        }

        let sub = `${c.head_m.toFixed(c.has_threshold ? 2 : 1)} m · ${fmtVolShort(c.volume_m3)}`;
        if (Math.abs(c.point_source_m3s || 0) > 1e-6) {
          const ps = Number(c.point_source_m3s);
          sub += ` · ${ps > 0 ? "+" : ""}${ps.toFixed(1)} m³/s`;
        }
        if (c.is_movable) {
          sub = `${c.evap_factor <= 1e-6 ? "带盖零蒸发" : "敞口"} · ${fmtVolShort(c.volume_m3)}`;
        } else if (!alarm && c.seep_target >= 0 && isSub[c.seep_target] && !c.dormant) {
          sub = `${c.head_m.toFixed(1)} m · 垂向下渗`;
        } else if (c.dormant) {
          const inDoor = doors.find((d) => d.b === i);
          if (inDoor && inDoor.conductance <= 1e-6) {
            sub = "开度 0 · 空槽";
          } else {
            sub = `${c.bed_m.toFixed(1)} m · 休眠`;
          }
        }

        tags.push({
          pt: [pos.x, vy.yTop, pos.z],
          target,
          title,
          sub,
          theme: this._tagTheme(target, alarm, c.dormant),
          priority: cand.score
        });
      }
    }

    _drawAntiOverlapLabels(ctx, proj, tags, W, H, rulerInfo) {
      if (tags.length === 0) return;

      const projected = tags.map((t) => {
        const anchor = proj(t.pt[0], t.pt[1], t.pt[2]);
        ctx.font = '650 11.5px "Microsoft YaHei UI",sans-serif';
        const w1 = ctx.measureText(t.title).width;
        ctx.font = '600 10.5px Consolas,"Microsoft YaHei UI",monospace';
        const w2 = t.sub ? ctx.measureText(t.sub).width : 0;
        const bw = Math.max(w1, w2) + 20;
        const bh = t.sub ? 36 : 23;
        return { tag: t, ax: anchor.x, ay: anchor.y, bw, bh };
      });

      // 计算锚点屏幕重心，按径向外推初始标签方位（自动适配全景视角、正侧剖视与任意 360° 旋转角）
      let cx = 0, cy = 0;
      for (const p of projected) {
        cx += p.ax;
        cy += p.ay;
      }
      cx /= projected.length;
      cy /= projected.length;

      const minX = Math.max(20, (rulerInfo ? rulerInfo.maxX : 0) + 14);
      const maxX = W - 18;
      const largeLabels = Boolean(this.scene && this.scene.containers && this.scene.containers.length > 24);
      const minY = largeLabels ? 128 : 96;
      const maxY = largeLabels ? H - 178 : H - 158;

      const boxes = projected.map((p) => {
        let vx = p.ax - cx;
        let vy = p.ay - cy;
        const vLen = Math.hypot(vx, vy);
        if (vLen < 12) {
          vx = p.ax >= W * 0.5 ? 1 : -1;
          vy = -0.8;
        } else {
          vx /= vLen;
          vy /= vLen;
        }
        const tx = clamp(
          p.ax + vx * (p.bw * 0.42 + 34),
          minX + p.bw * 0.5,
          Math.max(minX + p.bw * 0.5, maxX - p.bw * 0.5)
        );
        const ty = clamp(
          p.ay + vy * 34 - 16,
          minY + p.bh * 0.5,
          Math.max(minY + p.bh * 0.5, maxY - p.bh * 0.5)
        );
        return {
          tag: p.tag,
          ax: p.ax,
          ay: p.ay,
          tx,
          ty,
          x: tx,
          y: ty,
          bw: p.bw,
          bh: p.bh
        };
      });

      // 多轮迭代排斥：既避开相邻标签框，也避开其它对象的锚点圆点
      for (let iter = 0; iter < 84; iter++) {
        for (let i = 0; i < boxes.length; i++) {
          for (let j = i + 1; j < boxes.length; j++) {
            const a = boxes[i], b = boxes[j];
            const overlapX = (a.bw + b.bw) * 0.5 + 10 - Math.abs(a.x - b.x);
            const overlapY = (a.bh + b.bh) * 0.5 + 10 - Math.abs(a.y - b.y);
            if (overlapX > 0 && overlapY > 0) {
              if (overlapX < overlapY * 1.25) {
                const dir = a.x === b.x ? (i % 2 === 0 ? -1 : 1) : (a.x < b.x ? -1 : 1);
                const push = overlapX * 0.54 * dir;
                a.x += push;
                b.x -= push;
              } else {
                const dir = a.y === b.y ? (i % 2 === 0 ? -1 : 1) : (a.y < b.y ? -1 : 1);
                const push = overlapY * 0.54 * dir;
                a.y += push;
                b.y -= push;
              }
            }
          }

          // 轻度推离其它锚点并柔性回拉向理想外推点
          const bi = boxes[i];
          for (let j = 0; j < boxes.length; j++) {
            if (i === j) continue;
            const aj = boxes[j];
            const dx = bi.x - aj.ax;
            const dy = bi.y - aj.ay;
            if (Math.abs(dx) < bi.bw * 0.5 + 8 && Math.abs(dy) < bi.bh * 0.5 + 8) {
              bi.y += (dy >= 0 ? 1 : -1) * 3.5;
            }
          }
          // 避开标高标尺轴顶部「标高(m)」字样区域
          if (rulerInfo && rulerInfo.headW) {
            const ox = (bi.bw + rulerInfo.headW) * 0.5 + 8 - Math.abs(bi.x - rulerInfo.headX);
            const oy = (bi.bh + rulerInfo.headH) * 0.5 + 6 - Math.abs(bi.y - rulerInfo.headY);
            if (ox > 0 && oy > 0) {
              bi.x += ox * 0.55;
            }
          }
          bi.x = lerp(bi.x, bi.tx, 0.04);
          bi.y = lerp(bi.y, bi.ty, 0.04);
          bi.x = clamp(bi.x, minX + bi.bw * 0.5, Math.max(minX + bi.bw * 0.5, maxX - bi.bw * 0.5));
          bi.y = clamp(bi.y, minY + bi.bh * 0.5, Math.max(minY + bi.bh * 0.5, maxY - bi.bh * 0.5));
        }
      }

      // 末轮无回拉硬排斥：彻底杜绝拥挤侧视角度下标签两两压盖
      for (let iter = 0; iter < 24; iter++) {
        let moved = false;
        for (let i = 0; i < boxes.length; i++) {
          for (let j = i + 1; j < boxes.length; j++) {
            const a = boxes[i], b = boxes[j];
            const overlapX = (a.bw + b.bw) * 0.5 + 6 - Math.abs(a.x - b.x);
            const overlapY = (a.bh + b.bh) * 0.5 + 6 - Math.abs(a.y - b.y);
            if (overlapX > 0 && overlapY > 0) {
              moved = true;
              if (overlapX < overlapY * 1.45) {
                const dir = a.x === b.x ? (i % 2 === 0 ? -1 : 1) : (a.x < b.x ? -1 : 1);
                a.x = clamp(a.x + overlapX * 0.56 * dir, minX + a.bw * 0.5, Math.max(minX + a.bw * 0.5, maxX - a.bw * 0.5));
                b.x = clamp(b.x - overlapX * 0.56 * dir, minX + b.bw * 0.5, Math.max(minX + b.bw * 0.5, maxX - b.bw * 0.5));
              } else {
                const dir = a.y === b.y ? (i % 2 === 0 ? -1 : 1) : (a.y < b.y ? -1 : 1);
                a.y = clamp(a.y + overlapY * 0.56 * dir, minY + a.bh * 0.5, Math.max(minY + a.bh * 0.5, maxY - a.bh * 0.5));
                b.y = clamp(b.y - overlapY * 0.56 * dir, minY + b.bh * 0.5, Math.max(minY + b.bh * 0.5, maxY - b.bh * 0.5));
              }
            }
          }
        }
        if (!moved) break;
      }

      // 绘制引线与悬浮玻璃标牌
      for (const b of boxes) {
        const theme = b.tag.theme;
        const bx = b.x - b.bw * 0.5;
        const by = b.y - b.bh * 0.5;
        const lx = clamp(b.ax, bx, bx + b.bw);
        const ly = clamp(b.ay, by, by + b.bh);
        const lineCol = theme === "red"
          ? "#d9483b"
          : (theme === "gold" ? "#d98218" : (theme === "dormant" ? "#7e96a4" : "#0c8599"));

        ctx.save();
        ctx.strokeStyle = lineCol;
        ctx.lineWidth = 1.3;
        ctx.beginPath();
        ctx.moveTo(b.ax, b.ay);
        ctx.lineTo(lx, ly);
        ctx.stroke();

        ctx.fillStyle = "#ffffff";
        ctx.strokeStyle = lineCol;
        ctx.lineWidth = 1.8;
        ctx.beginPath();
        ctx.arc(b.ax, b.ay, 3.2, 0, Math.PI * 2);
        ctx.fill();
        ctx.stroke();

        ctx.shadowColor = "rgba(17, 57, 78, 0.11)";
        ctx.shadowBlur = 10;
        ctx.shadowOffsetY = 3;
        ctx.fillStyle = theme === "red"
          ? "rgba(255, 244, 242, 0.95)"
          : (theme === "gold"
            ? "rgba(255, 250, 238, 0.97)"
            : (theme === "dormant" ? "rgba(244, 248, 250, 0.92)" : "rgba(255, 255, 255, 0.94)"));
        ctx.strokeStyle = theme === "red"
          ? "rgba(217, 72, 59, 0.62)"
          : (theme === "gold"
            ? "#e09226"
            : (theme === "dormant" ? "rgba(126, 150, 164, 0.42)" : "rgba(12, 133, 153, 0.32)"));
        ctx.lineWidth = (theme === "gold" || theme === "red") ? 1.6 : 1.08;
        ctx.beginPath();
        ctx.roundRect(bx, by, b.bw, b.bh, 8);
        ctx.fill();
        ctx.stroke();
        ctx.shadowColor = "transparent";

        ctx.textAlign = "center";
        ctx.font = '650 11.5px "Microsoft YaHei UI",sans-serif';
        ctx.fillStyle = theme === "red"
          ? "#b83428"
          : (theme === "gold" ? "#9c5608" : (theme === "dormant" ? "#5d7685" : "#103040"));
        ctx.fillText(b.tag.title, b.x, by + 15);

        if (b.tag.sub) {
          ctx.font = '600 10.5px Consolas,"Microsoft YaHei UI",monospace';
          ctx.fillStyle = theme === "red" ? "#c94638" : (theme === "dormant" ? "#7a92a1" : "#0b7b90");
          ctx.fillText(b.tag.sub, b.x, by + 29.5);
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
