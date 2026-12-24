// 纯容器液态水独立调试台 · 前端状态与交互编排控制器
// 严格遵守 CSP default-src 'self'：零内联 style 属性、零外部 CDN、全量读取后端权威模型。
(function () {
  "use strict";

  const SEC_HOUR = 3600;
  const SEC_DAY = 86400;
  const SEC_YEAR = 365 * SEC_DAY;

  const SPEED_LABELS = {
    10: "10秒/秒",
    600: "10分钟/秒",
    3600: "1小时/秒",
    21600: "6小时/秒",
    86400: "1天/秒",
    1296000: "15天/秒"
  };

  function el(id) {
    return document.getElementById(id);
  }

  function makeEl(tag, cls, text) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined && text !== null) node.textContent = String(text);
    return node;
  }

  function clearEl(node) {
    while (node.firstChild) node.removeChild(node.firstChild);
  }

  function fmtSimClock(sec, compact, presetOverride) {
    const sc = (typeof activeScene === "function") ? activeScene() : null;
    const p = presetOverride || (sc && sc.preset) || null;
    const yearDays = (p && p.calendar_year_days > 0) ? p.calendar_year_days : 365;
    const secPerYear = yearDays * SEC_DAY;
    const openOffset = (p && p.is_real_island)
      ? ((p.opening_day || 0) * SEC_DAY + (p.opening_seconds || 0))
      : 0;

    if (!Number.isFinite(sec) || sec < 0) {
      return compact ? "第0年 · 0天 00:00" : "第 0 年 · 第 0 天 00:00";
    }
    const totalSec = Math.floor(sec + openOffset + 1e-6);
    const year = Math.floor(totalSec / secPerYear);
    const remYear = totalSec - year * secPerYear;
    const day = Math.floor(remYear / SEC_DAY);
    const remDay = remYear - day * SEC_DAY;
    const hh = String(Math.floor(remDay / 3600)).padStart(2, "0");
    const mm = String(Math.floor((remDay % 3600) / 60)).padStart(2, "0");
    const ss = remDay % 60;
    if (compact) {
      return `第${year}年 · ${day}天 ${hh}:${mm}`;
    }
    if (ss > 0 && sec < 7 * SEC_DAY) {
      return `第 ${year} 年 · 第 ${day} 天 ${hh}:${mm}:${String(ss).padStart(2, "0")}`;
    }
    return `第 ${year} 年 · 第 ${day} 天 ${hh}:${mm}`;
  }

  function fmtVolume(v) {
    const av = Math.abs(v);
    if (av >= 1e8) return { num: (v / 1e8).toFixed(2), unit: "亿m³" };
    if (av >= 1e4) return { num: (v / 1e4).toFixed(2), unit: "万m³" };
    if (av >= 10) return { num: Math.round(v).toLocaleString("en-US"), unit: "m³" };
    if (av >= 0.2) return { num: v.toFixed(2), unit: "m³" };
    if (av >= 1e-5) return { num: (v * 1000).toFixed(2), unit: "L" };
    return { num: "0", unit: "m³" };
  }

  function fmtVolText(v, tight) {
    const f = fmtVolume(v);
    return tight ? `${f.num}${f.unit}` : `${f.num} ${f.unit}`;
  }

  function fmtDiffVolume(diffM3) {
    const ml = Math.abs(diffM3) * 1e6;
    if (ml < 0.005) return "0.00 毫升";
    if (ml < 1000) return `${ml < 1 ? ml.toFixed(2) : ml.toFixed(1)} 毫升`;
    const l = ml / 1000;
    if (l < 1000) return `${l.toFixed(2)} 升`;
    return `${Math.abs(diffM3).toFixed(3)} m³`;
  }

  const state = {
    schema: null,
    jobs: [],
    currentJob: null,
    liveScene: null,
    previewSeq: null,
    previewScene: null,
    selectedPreset: "basin-net-stub",
    selectedBasin: null,
    viewMode: "3d",
    activeTab: "detail",
    selection: { type: "container", idx: 7 },
    playing: false,
    playRate: 86400,
    busy: false,
    traces: new Map() // jobId -> [{t_s, volumes: [...], flows: [...]}]
  };

  let view3d = null;
  let view2d = null;
  let toastTimer = null;

  function activeScene() {
    return state.previewSeq !== null && state.previewScene ? state.previewScene : state.liveScene;
  }

  function isWritable() {
    return Boolean(
      state.currentJob &&
      !state.currentJob.readonly &&
      state.previewSeq === null &&
      !state.busy
    );
  }

  function showError(msg) {
    const box = el("errorToast");
    el("errorToastText").textContent = msg;
    box.classList.remove("is-hidden");
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => box.classList.add("is-hidden"), 4800);
  }

  async function apiGet(path) {
    const res = await fetch("/api" + path, { headers: { "Accept": "application/json" } });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `请求失败 (${res.status})`);
    return data;
  }

  async function apiPost(body) {
    const res = await fetch("/api/jobs", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body)
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `操作被拒绝 (${res.status})`);
    return data;
  }

  function setBusy(flag, label) {
    state.busy = flag;
    const chip = el("taskBusyChip");
    chip.classList.toggle("is-hidden", !flag);
    if (label) el("taskBusyText").textContent = label;
    updateControlStates();
  }

  async function waitJobSettled(job, label) {
    setBusy(true, label || "求解推进中…");
    try {
      let cur = job;
      while (cur.status === "running") {
        await new Promise((r) => setTimeout(r, 120));
        cur = await apiGet("/jobs/" + cur.id);
      }
      state.currentJob = cur;
      if (cur.status === "failed" && cur.error) {
        showError(cur.error);
      }
      state.selectedPreset = cur.source;
      state.previewSeq = null;
      state.previewScene = null;
      if (cur.grid_seq) {
        const sc = await apiGet("/jobs/" + cur.id + "/map");
        state.liveScene = sc;
        recordTraceSample(cur.id, sc);
        ensureValidSelection(sc);
      }
      state.jobs = await apiGet("/jobs");
      state.busy = false;
      renderAll();
      return cur;
    } finally {
      setBusy(false);
    }
  }

  function recordTraceSample(jobId, sc) {
    if (!sc || !sc.containers) return;
    if (!state.traces.has(jobId)) state.traces.set(jobId, []);
    const arr = state.traces.get(jobId);
    // 若发生了重置或回档（当前时间小于最后采样时刻），裁掉未来残留轨迹
    while (arr.length > 0 && arr[arr.length - 1].t_s > sc.elapsed_s + 1e-6) {
      arr.pop();
    }
    if (arr.length > 0 && Math.abs(arr[arr.length - 1].t_s - sc.elapsed_s) < 1e-6) {
      arr[arr.length - 1] = {
        t_s: sc.elapsed_s,
        volumes: sc.containers.map((c) => c.volume_m3),
        flows: sc.doors.map((d) => d.flow_m3s)
      };
    } else {
      arr.push({
        t_s: sc.elapsed_s,
        volumes: sc.containers.map((c) => c.volume_m3),
        flows: sc.doors.map((d) => d.flow_m3s)
      });
      if (arr.length > 160) arr.shift();
    }
  }

  function defaultSelectionForScene(sc, basinFilter) {
    if (!sc || !Array.isArray(sc.containers) || sc.containers.length === 0) {
      return { type: "container", idx: 0 };
    }
    if (sc.preset && sc.preset.is_real_island) {
      if (basinFilter !== null && basinFilter !== undefined) {
        const inBasin = sc.containers.filter((c) => c.basin_id === basinFilter);
        const wokenFp = inBasin.find((c) => c.kind === "floodplain" && !c.dormant);
        if (wokenFp) return { type: "container", idx: wokenFp.idx };
        const lake = inBasin.find((c) => c.kind === "lake");
        if (lake) return { type: "container", idx: lake.idx };
        const stem = inBasin.find((c) => c.is_main_stem);
        if (stem) return { type: "container", idx: stem.idx };
        if (inBasin.length > 0) return { type: "container", idx: inBasin[0].idx };
      }
      const fpC = sc.preset.default_floodplain_container;
      if (fpC >= 0 && sc.containers[fpC] && !sc.containers[fpC].dormant) {
        return { type: "container", idx: fpC };
      }
      const fpD = sc.preset.default_floodplain_door;
      if (fpD >= 0 && sc.doors[fpD]) {
        return { type: "door", idx: fpD };
      }
      return { type: "container", idx: 0 };
    }
    const rl = sc.preset.roles;
    const defIdx = (rl.lowland_container >= 0 && sc.containers[rl.lowland_container] && sc.containers[rl.lowland_container].threshold_active)
      ? rl.lowland_container
      : (rl.reservoir_container >= 0 ? rl.reservoir_container : 0);
    return { type: "container", idx: defIdx };
  }

  function ensureValidSelection(sc) {
    if (!sc) return;
    const bf = (Array.isArray(sc.basins) && sc.basins.length > 1) ? state.selectedBasin : null;
    if (state.selection.type === "container") {
      const c = sc.containers[state.selection.idx];
      if (!c || (bf !== null && c.basin_id !== bf)) {
        state.selection = defaultSelectionForScene(sc, bf);
      }
    } else if (state.selection.type === "door") {
      const d = sc.doors[state.selection.idx];
      if (!d || (bf !== null && d.basin_id !== bf)) {
        state.selection = defaultSelectionForScene(sc, bf);
      }
    }
  }

  async function openJob(jobId) {
    stopPlayback();
    setBusy(true, "加载实验…");
    try {
      let job = await apiGet("/jobs/" + jobId);
      if (job.status === "running") {
        await waitJobSettled(job, "等待任务完成…");
        return;
      }
      state.currentJob = job;
      state.selectedPreset = job.source;
      state.previewSeq = null;
      state.previewScene = null;
      if (job.grid_seq) {
        const sc = await apiGet("/jobs/" + job.id + "/map");
        state.liveScene = sc;
        if (!(Array.isArray(sc.basins) && sc.basins.length > 1)) {
          state.selectedBasin = null;
        }
        recordTraceSample(job.id, sc);
        state.selection = defaultSelectionForScene(sc, state.selectedBasin);
      }
      state.jobs = await apiGet("/jobs");
      state.busy = false;
      renderAll();
    } catch (err) {
      showError(err.message);
    } finally {
      setBusy(false);
    }
  }

  async function createNewExperiment(presetKey, mode) {
    stopPlayback();
    closeAllMenus();
    try {
      const created = await apiPost({ source: presetKey || state.selectedPreset, mode: mode || "edit" });
      await waitJobSettled(created, mode === "compare" ? "正在执行双轨对账…" : "正在创建实验…");
      if (mode === "compare") {
        switchTab("compare");
      }
    } catch (err) {
      showError(err.message);
    }
  }

  async function runAction(action, value, busyText) {
    if (!state.currentJob) return null;
    if (state.previewSeq !== null && action !== "fork" && action !== "replay") {
      state.previewSeq = null;
      state.previewScene = null;
    }
    try {
      const latest = await apiGet("/jobs/" + state.currentJob.id);
      state.currentJob = latest;
      const body = { id: latest.id, rev: latest.rev, action };
      if (value !== undefined) body.value = value;
      const submitted = await apiPost(body);
      return await waitJobSettled(submitted, busyText || "执行操作…");
    } catch (err) {
      showError(err.message);
      return null;
    }
  }

  async function previewSnapshot(seq) {
    if (!state.currentJob) return;
    stopPlayback();
    try {
      const sc = await apiGet(`/jobs/${state.currentJob.id}/map/${seq}`);
      state.previewSeq = seq;
      state.previewScene = sc;
      ensureValidSelection(sc);
      renderAll();
    } catch (err) {
      showError(err.message);
    }
  }

  function exitPreview() {
    state.previewSeq = null;
    state.previewScene = null;
    renderAll();
  }

  // 连续播放循环（本地平滑节拍推进，随时立即暂停）
  let playLoopActive = false;
  function startPlayback() {
    if (!isWritable() || state.playing) return;
    state.playing = true;
    updateControlStates();
    if (!playLoopActive) {
      playLoopActive = true;
      playbackStepLoop();
    }
  }

  function stopPlayback() {
    state.playing = false;
    updateControlStates();
  }

  async function playbackStepLoop() {
    while (state.playing) {
      if (!state.currentJob || state.currentJob.readonly || state.previewSeq !== null) {
        state.playing = false;
        break;
      }
      const sc = activeScene();
      const horizon = sc ? sc.preset.horizon_s : SEC_YEAR * 10;
      if (sc && sc.elapsed_s >= horizon - 0.5) {
        state.playing = false;
        break;
      }
      const dt = Math.max(1.0, state.playRate * 0.25);
      const res = await runAction("advance", dt, "连续播放中…");
      if (!res || res.status === "failed") {
        state.playing = false;
        break;
      }
      await new Promise((r) => setTimeout(r, 90));
    }
    playLoopActive = false;
    updateControlStates();
  }

  // 视图与标签切换
  function switchView(mode) {
    state.viewMode = mode;
    const is3d = mode === "3d";
    el("btnView3d").classList.toggle("active", is3d);
    el("btnView2d").classList.toggle("active", !is3d);
    el("scene3d").classList.toggle("is-hidden", !is3d);
    el("topo2d").classList.toggle("is-hidden", is3d);
    el("camBar").classList.toggle("is-hidden", !is3d);
    el("legend3d").classList.toggle("is-hidden", !is3d);
    view3d.setVisible(is3d);
    view2d.setVisible(!is3d);
  }

  function switchTab(tab) {
    state.activeTab = tab;
    el("tabDetail").classList.toggle("active", tab === "detail");
    el("tabCompare").classList.toggle("active", tab === "compare");
    el("tabHistory").classList.toggle("active", tab === "history");
    el("paneDetail").classList.toggle("is-hidden", tab !== "detail");
    el("paneCompare").classList.toggle("is-hidden", tab !== "compare");
    el("paneHistory").classList.toggle("is-hidden", tab !== "history");
  }

  function selectTarget(target) {
    if (!target) return;
    state.selection = target;
    view3d.setSelection(target);
    view2d.setSelection(target);
    renderDetailPane();
  }

  function closeAllMenus() {
    document.querySelectorAll(".dropdown-menu").forEach((m) => m.classList.add("is-hidden"));
  }

  function applyBasinFilter(basinId, instantCam) {
    const sc = activeScene();
    const hasBasins = Boolean(sc && Array.isArray(sc.basins) && sc.basins.length > 1);
    let next = null;
    if (hasBasins && basinId !== null && basinId !== undefined && basinId !== "" && basinId !== "all") {
      const parsed = Number(basinId);
      if (Number.isInteger(parsed) && parsed >= 0 && parsed < sc.basins.length) {
        next = parsed;
      }
    }
    state.selectedBasin = next;
    view3d.setBasinFilter(next, Boolean(instantCam));
    view2d.setBasinFilter(next);
    if (sc) {
      ensureValidSelection(sc);
      view3d.setSelection(state.selection);
      view2d.setSelection(state.selection);
    }
    renderBasinBar(sc);
    renderCameraBar();
    renderDetailPane();
  }

  // -------------------------------------------------------------------------
  // 渲染各 UI 区块
  // -------------------------------------------------------------------------
  function renderAll() {
    const sc = activeScene();
    const hasBasins = Boolean(sc && Array.isArray(sc.basins) && sc.basins.length > 1);
    if (!hasBasins) state.selectedBasin = null;
    view3d.setBasinFilter(state.selectedBasin, true);
    view2d.setBasinFilter(state.selectedBasin);
    view3d.setScene(sc);
    view3d.setSelection(state.selection);
    view2d.setScene(sc);
    view2d.setSelection(state.selection);

    renderHeader(sc);
    renderBasinBar(sc);
    renderCameraBar();
    renderWeatherBar(sc);
    renderQuickBoundaryBar(sc);
    renderTimelineAndMilestones(sc);
    renderDetailPane();
    renderComparePane();
    renderHistoryPane();
    updateControlStates();
  }

  function renderHeader(sc) {
    const sources = (state.schema && state.schema.sources) || {};
    const curSrc = sources[state.selectedPreset];
    el("curPresetTitle").textContent = curSrc ? curSrc.title : (sc ? sc.preset.title : state.selectedPreset);

    // 填充工况选择下拉菜单
    const pMenu = el("presetMenu");
    clearEl(pMenu);
    for (const [key, info] of Object.entries(sources)) {
      const item = makeEl("button", "menu-item" + (key === state.selectedPreset ? " active" : ""));
      item.type = "button";
      item.appendChild(makeEl("b", "", info.title));
      item.appendChild(makeEl("small", "", info.summary));
      item.addEventListener("click", () => {
        state.selectedPreset = key;
        createNewExperiment(key, "edit");
      });
      pMenu.appendChild(item);
    }

    // 历史预览 / 只读记录提示横幅
    const hb = el("historyBanner");
    const backBtn = el("btnBackLive");
    if (state.previewSeq !== null && sc) {
      hb.classList.remove("is-hidden");
      backBtn.classList.remove("is-hidden");
      el("historyBannerText").textContent = `历史快照 #${state.previewSeq} 预览中（${fmtSimClock(sc.elapsed_s, true)}）`;
    } else if (state.currentJob && state.currentJob.readonly) {
      hb.classList.remove("is-hidden");
      backBtn.classList.add("is-hidden");
      el("historyBannerText").textContent = "只读记录 · 点「重跑副本」可新建可编辑副本";
    } else {
      hb.classList.add("is-hidden");
    }

    // 右上水文状态胶囊
    const chip = el("hydroStatusChip");
    const txt = el("hydroStatusText");
    chip.className = "alarm-chip ok";
    if (!sc) {
      txt.textContent = "等待加载实验…";
      return;
    }

    const breachedDoors = sc.doors.filter((d) => d.has_stub && (d.breached || d.eroding));
    const alarmContainers = sc.containers.filter((c) => c.threshold_active);
    const wokenFloodplains = sc.containers.filter((c) => c.kind === "floodplain" && (c.threshold_active || c.volume_m3 > 1.0));
    if (sc.preset && sc.preset.is_real_island) {
      if (wokenFloodplains.length > 0) {
        chip.className = "alarm-chip amber";
        txt.textContent = `${wokenFloodplains[0].name}已入水唤醒 (${wokenFloodplains.length}处)`;
      } else {
        const spillLakes = sc.containers.filter((c) => c.kind === "lake" && c.threshold_active).length;
        txt.textContent = `19 流域运行平稳 · ${spillLakes} 湖溢流 · 守恒正常`;
      }
      return;
    }
    if (breachedDoors.length > 0 && alarmContainers.length > 0) {
      chip.className = "alarm-chip";
      txt.textContent = "边界突发失稳（测试桩）· 低洼盆地越线";
    } else if (breachedDoors.length > 0) {
      chip.className = "alarm-chip";
      txt.textContent = `${breachedDoors[0].name}突发失稳（外部测试桩）`;
    } else if (alarmContainers.length > 0) {
      chip.className = "alarm-chip amber";
      txt.textContent = `${alarmContainers[0].name}水位越线激活`;
    } else if (sc.preset.id === "pump-loop") {
      const ratio = sc.ledger.initial_energy_mj > 0
        ? Math.round((sc.ledger.potential_energy_mj / sc.ledger.initial_energy_mj) * 100) : 100;
      txt.textContent = `势能单调耗散 (${ratio}%) · 零永动机`;
    } else {
      txt.textContent = "水网运行平稳 · 质量守恒正常";
    }
  }

  function renderBasinBar(sc) {
    const bar = el("basinBar");
    if (!bar) return;
    clearEl(bar);
    if (!sc || !Array.isArray(sc.basins) || sc.basins.length <= 1) {
      bar.classList.add("is-hidden");
      return;
    }
    bar.classList.remove("is-hidden");

    bar.appendChild(makeEl("span", "basin-prefix", "流域"));

    const addPill = (label, bid) => {
      const active = state.selectedBasin === bid;
      const btn = makeEl("button", "mini " + (active ? "soft-water" : "ghost"), label);
      btn.type = "button";
      btn.addEventListener("click", () => applyBasinFilter(bid, false));
      bar.appendChild(btn);
    };

    addPill("全岛总览", null);
    const quickCount = Math.min(3, sc.basins.length);
    for (let i = 0; i < quickCount; i++) {
      const b = sc.basins[i];
      addPill(b.name, b.basin_id);
    }

    const sel = makeEl("select", "basin-select");
    sel.setAttribute("aria-label", "选择独立流域");
    const optAll = document.createElement("option");
    optAll.value = "all";
    optAll.textContent = `全岛 ${sc.basins.length} 流域总览 (${sc.containers.length}容器)`;
    if (state.selectedBasin === null) optAll.selected = true;
    sel.appendChild(optAll);

    for (const b of sc.basins) {
      const opt = document.createElement("option");
      opt.value = String(b.basin_id);
      opt.textContent = `${b.name} (${b.catchment_area_km2.toFixed(1)} km² · ${b.container_count}容器)`;
      if (state.selectedBasin === b.basin_id) opt.selected = true;
      sel.appendChild(opt);
    }
    sel.addEventListener("change", () => {
      applyBasinFilter(sel.value === "all" ? null : Number(sel.value), false);
    });
    bar.appendChild(sel);
  }

  function renderCameraBar() {
    const bar = el("camBar");
    clearEl(bar);
    const presets = view3d.getCameraPresets();
    for (const p of presets) {
      const btn = makeEl("button", view3d.activeCamId === p.id ? "active" : "", p.label);
      btn.type = "button";
      btn.addEventListener("click", () => {
        view3d.applyCameraPreset(p.id, false);
        renderCameraBar();
      });
      bar.appendChild(btn);
    }
    const toggleBtn = makeEl("button", "cam-label-toggle", view3d.showLabels ? "隐藏标注" : "显示标注");
    toggleBtn.type = "button";
    toggleBtn.addEventListener("click", () => {
      view3d.toggleLabels();
      renderCameraBar();
    });
    bar.appendChild(toggleBtn);
  }

  function renderWeatherBar(sc) {
    const tag = el("weatherReadout");
    if (!sc || !sc.weather) return;
    const w = sc.weather;
    const mode = w.mode;
    const isStorm = mode === "storm_24h" || w.rain_mm_hr >= 14.0;
    const isDrought = !isStorm && (mode === "drought_30d" || (w.rain_mm_hr < 0.08 && w.evap_mm_day >= 7.5));

    tag.className = "weather-tag" + (isStorm ? " storm" : (isDrought ? " drought" : ""));
    if (isStorm) {
      tag.textContent = `🌧 强降雨输入 · ${w.rain_mm_hr.toFixed(1)} mm/h`;
    } else if (isDrought) {
      tag.textContent = `☀ 低雨高蒸 · 蒸发 ${w.evap_mm_day.toFixed(1)} mm/d`;
    } else if (sc.preset && sc.preset.is_real_island) {
      tag.textContent = `⛅ 实岛水历 · 雨 ${w.rain_mm_hr.toFixed(1)} / 产流 ${w.zone1_rain_mm_hr.toFixed(2)} mm/h`;
    } else if (Math.abs(w.zone1_rain_mm_hr - w.rain_mm_hr) > 1.0) {
      tag.textContent = `🌦 分区降雨 · 主区 ${w.rain_mm_hr.toFixed(1)} / 姐妹湖 ${w.zone1_rain_mm_hr.toFixed(1)} mm/h`;
    } else {
      tag.textContent = `⛅ 自然天气 · 降雨 ${w.rain_mm_hr.toFixed(1)} mm/h`;
    }

    el("btnWeatherStorm").className = "mini " + (mode === "storm_24h" ? "soft-water" : "ghost");
    el("btnWeatherDrought").className = "mini " + (mode === "drought_30d" ? "soft-amber" : "ghost");
    el("btnWeatherNatural").className = "mini " + (mode === "natural" ? "soft-water" : "ghost");
  }

  function renderQuickBoundaryBar(sc) {
    const bar = el("quickBoundaryBar");
    clearEl(bar);
    if (!sc) return;
    const rl = sc.preset.roles;
    const writable = isWritable();

    const addBtn = (cls, text, onClick, allowReadonly) => {
      const b = makeEl("button", "mini " + cls, text);
      b.type = "button";
      b.disabled = allowReadonly ? Boolean(state.busy) : !writable;
      if (allowReadonly) b.dataset.allowReadonly = "1";
      b.addEventListener("click", onClick);
      bar.appendChild(b);
      return b;
    };

    // 0. 实岛主干漫滩岸坎唤醒与恢复快捷操作（纯水文术语）
    if (sc.preset.is_real_island && sc.preset.default_floodplain_door >= 0 && sc.doors[sc.preset.default_floodplain_door]) {
      const fpDoor = sc.doors[sc.preset.default_floodplain_door];
      const loweredVal = Number(Math.max(fpDoor.min_sill_m, fpDoor.default_sill_m - 1.2).toFixed(4));
      const isLowered = fpDoor.sill_m < fpDoor.default_sill_m - 0.05;

      addBtn("ghost", "聚焦主河漫滩口", () => {
        if (state.selectedBasin !== null && state.selectedBasin !== fpDoor.basin_id) {
          applyBasinFilter(fpDoor.basin_id, false);
        }
        selectTarget({ type: "door", idx: fpDoor.idx });
        if (state.viewMode === "3d") {
          view3d.applyCameraPreset("floodplain", false);
          renderCameraBar();
        }
      }, true);

      addBtn(
        isLowered ? "soft-amber" : "soft-water",
        isLowered ? `漫滩岸坎已拉低 (${fpDoor.sill_m.toFixed(1)}m)` : "拉低漫滩岸坎（唤醒测试）",
        () => {
          selectTarget({ type: "door", idx: fpDoor.idx });
          runAction("set_door_sill", { door_idx: fpDoor.idx, sill_m: loweredVal }, "拉低主河漫滩岸坎高程…");
        }
      );

      const restoreBtn = addBtn(
        "ghost",
        "恢复天然岸坎",
        () => {
          selectTarget({ type: "door", idx: fpDoor.idx });
          runAction("set_door_sill", { door_idx: fpDoor.idx, sill_m: fpDoor.default_sill_m }, "恢复天然漫滩岸坎高程…");
        }
      );
      if (!isLowered) restoreBtn.disabled = true;
    }

    // 1. 主挡水边界测试桩切换
    if (rl.main_boundary_door >= 0 && sc.doors[rl.main_boundary_door]) {
      const md = sc.doors[rl.main_boundary_door];
      const isRigid = md.stub_mode === "rigid";
      addBtn(
        isRigid ? "soft-water" : "danger",
        isRigid ? `${md.name}：启用冲刷桩` : `${md.name}：改为刚性`,
        () => runAction("set_boundary_stub", {
          door_idx: md.idx,
          mode: isRigid ? "erodible" : "rigid"
        }, "切换外部边界响应桩…")
      );
    }

    // 2. 侧向分流槽开关
    if (rl.bypass_door >= 0 && sc.doors[rl.bypass_door]) {
      const bd = sc.doors[rl.bypass_door];
      const opened = bd.conductance > 0.1;
      addBtn(
        opened ? "soft-water" : "ghost",
        opened ? "关闭侧分流槽" : "开启侧分流槽",
        () => runAction("set_door_conductance", {
          door_idx: bd.idx,
          conductance: opened ? 0.0 : rl.bypass_open_conductance
        }, "调节侧向分流槽…")
      );
    }

    // 3. 支流取水口开度下拉菜单
    if (rl.tributary_door >= 0 && sc.doors[rl.tributary_door]) {
      const td = sc.doors[rl.tributary_door];
      const wrap = makeEl("div", "dropdown-wrap");
      const btn = makeEl("button", "mini ghost", `支流开度 ${td.conductance.toFixed(2)} ▾`);
      btn.type = "button";
      btn.disabled = !writable;
      const menu = makeEl("div", "dropdown-menu align-right is-hidden");
      const levels = [
        { label: "关闭支流 (0.00)", val: 0.0 },
        { label: "初始标准 (0.35)", val: 0.35 },
        { label: "扩宽引流 (1.20)", val: 1.2 },
        { label: "大开度引流 (3.00)", val: 3.0 }
      ];
      for (const lv of levels) {
        const it = makeEl("button", "menu-item-compact" + (Math.abs(td.conductance - lv.val) < 0.02 ? " active" : ""), lv.label);
        it.type = "button";
        it.addEventListener("click", () => {
          closeAllMenus();
          runAction("set_door_conductance", { door_idx: td.idx, conductance: lv.val }, "调节支流开度…");
        });
        menu.appendChild(it);
      }
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const wasHidden = menu.classList.contains("is-hidden");
        closeAllMenus();
        if (wasHidden) menu.classList.remove("is-hidden");
      });
      wrap.appendChild(btn);
      wrap.appendChild(menu);
      bar.appendChild(wrap);
    }

    // 4. 跨岛瀑布口调流（双浮空岛工况）
    if (rl.inter_island_door >= 0 && sc.doors[rl.inter_island_door]) {
      const wfDoor = sc.doors[rl.inter_island_door];
      const opened = wfDoor.conductance > 0.5;
      addBtn(
        opened ? "ghost" : "soft-amber",
        opened ? "关跨岛瀑布口" : "开跨岛瀑布口",
        () => runAction("set_door_conductance", {
          door_idx: wfDoor.idx,
          conductance: opened ? 0.0 : rl.inter_island_open_conductance
        }, "调节跨岛瀑布口…")
      );
    }

    // 5. 离岛悬崖出口开关
    if (rl.cliff_door >= 0 && sc.doors[rl.cliff_door]) {
      const cd = sc.doors[rl.cliff_door];
      const opened = cd.conductance > 0.1;
      addBtn(
        opened ? "ghost" : "soft-amber",
        opened ? "关悬崖出口" : "开悬崖出口",
        () => runAction("set_door_conductance", {
          door_idx: cd.idx,
          conductance: opened ? 0.0 : rl.cliff_open_conductance
        }, "调节悬崖出口…")
      );
    }

    // 6. 回抽闭环专属快捷操作
    if (rl.has_pump_loop && rl.drive_door >= 0) {
      const dd = sc.doors[rl.drive_door];
      const opened = dd.conductance > 1e-4;
      addBtn(
        opened ? "ghost" : "soft-amber",
        opened ? "关闭落水槽" : "开启落水槽 (0.20)",
        () => runAction("set_door_conductance", {
          door_idx: dd.idx,
          conductance: opened ? 0.0 : rl.drive_open_conductance
        }, "切换落水槽…")
      );
      addBtn("soft-water", "高塔补水 +100 m³",
        () => runAction("inject_container", { container_idx: 0, volume_m3: 100.0 }, "向高位塔盆注水…")
      );
    }

    // 7. 封闭移动容器 & 注水下拉菜单
    const opWrap = makeEl("div", "dropdown-wrap");
    const opBtn = makeEl("button", "mini ghost", rl.has_bucket_ops ? "移动容器 / 注水 ▾" : "快捷注水 ▾");
    opBtn.type = "button";
    opBtn.disabled = !writable;
    const opMenu = makeEl("div", "dropdown-menu align-right is-hidden");

    const addOpItem = (label, fn) => {
      const it = makeEl("button", "menu-item-compact", label);
      it.type = "button";
      it.addEventListener("click", () => {
        closeAllMenus();
        fn();
      });
      opMenu.appendChild(it);
    };

    if (rl.has_bucket_ops) {
      addOpItem("从上湖舀水 20L 入封闭容器", () => runAction("bucket_op", "scoop_20l", "封闭容器装水 20L…"));
      addOpItem("封闭容器盖盖（零蒸发）", () => runAction("bucket_op", "cap", "封闭容器盖盖…"));
      addOpItem("封闭容器开盖（恢复蒸发）", () => runAction("bucket_op", "uncap", "封闭容器开盖…"));
      addOpItem("向干坡浅凹台泼水 10L（不越门槛）", () => runAction("bucket_op", "pour_10l", "干坡泼水 10L…"));
      addOpItem("向干坡浅凹台倾倒 500L（越槛漫流）", () => runAction("bucket_op", "dump_500l", "干坡倾倒 500L…"));
      opMenu.appendChild(makeEl("div", "menu-sep"));
    }

    const targetC = state.selection.type === "container"
      ? state.selection.idx
      : (rl.reservoir_container >= 0 ? rl.reservoir_container : 0);
    const targetName = sc.containers[targetC] ? sc.containers[targetC].name : "主容器";
    const injVol = rl.has_pump_loop ? 100.0 : 20000.0;
    addOpItem(`向「${targetName}」注水 +${fmtVolText(injVol)}`,
      () => runAction("inject_container", { container_idx: targetC, volume_m3: injVol }, "容器单次注水…")
    );

    opBtn.addEventListener("click", (e) => {
      e.stopPropagation();
      const wasHidden = opMenu.classList.contains("is-hidden");
      closeAllMenus();
      if (wasHidden) opMenu.classList.remove("is-hidden");
    });
    opWrap.appendChild(opBtn);
    opWrap.appendChild(opMenu);
    bar.appendChild(opWrap);
  }

  function renderTimelineAndMilestones(sc) {
    if (!sc) return;
    el("simClock").textContent = fmtSimClock(sc.elapsed_s, false);
    el("btnSpeedMenu").textContent = `倍速 ${SPEED_LABELS[state.playRate] || "1天/秒"} ▾`;

    const horizonBtn = el("btnRunHorizon");
    if (sc.preset.id === "pump-loop" && sc.elapsed_s < 24 * SEC_HOUR - 1) {
      horizonBtn.textContent = "跑完 24 小时";
    } else {
      horizonBtn.textContent = "跑完 10 年";
    }
    const yearBtn = document.querySelector('[data-advance="31536000"]');
    if (yearBtn) {
      yearBtn.textContent = (sc.preset.is_real_island && sc.preset.calendar_year_days)
        ? `+1年(${sc.preset.calendar_year_days}天)`
        : "+1年";
    }

    // 组装底部 5 张水文大事记 / 快照卡片
    const strip = el("milestoneStrip");
    clearEl(strip);

    const items = [];
    // 先收集已保存快照帧
    if (state.currentJob && state.currentJob.events) {
      for (const ev of state.currentJob.events) {
        if (ev.sha256) {
          const tSnap = ev.a ? ev.a.elapsed_s : 0;
          items.push({
            kind: "snap",
            seq: ev.seq,
            t_s: tSnap,
            timeText: `📷 快照 #${ev.seq} · ${fmtSimClock(tSnap, true)}`,
            title: "点击回看该存档帧状态"
          });
        }
      }
    }

    // 收集关键水文事件
    if (sc.events && sc.events.length > 0) {
      for (const ev of sc.events) {
        items.push({
          kind: "event",
          t_s: ev.t_s,
          timeText: fmtSimClock(ev.t_s, true),
          title: ev.title,
          isAlarm: ev.kind.indexOf("collapsed") >= 0 || ev.kind.indexOf("breach") >= 0 || ev.kind === "threshold_up",
          targetType: ev.target_type,
          targetIdx: ev.target_idx
        });
      }
    }

    items.sort((a, b) => a.t_s - b.t_s);
    const tail = items.slice(-5);

    if (tail.length === 0) {
      const card = makeEl("div", "ms");
      card.appendChild(makeEl("span", "", "第 0 年 · 初态就绪"));
      card.appendChild(makeEl("b", "", "点击上方快进或播放观测水网推演"));
      strip.appendChild(card);
      return;
    }

    tail.forEach((it, idx) => {
      const isLast = idx === tail.length - 1 && state.previewSeq === null;
      let cls = "ms";
      if (it.kind === "snap") {
        cls += " snap";
        if (state.previewSeq === it.seq) cls += " active-preview";
      } else if (isLast && it.isAlarm) {
        cls += " now";
      }
      const btn = makeEl("button", cls);
      btn.type = "button";
      btn.appendChild(makeEl("span", "", isLast && it.kind !== "snap" ? `${it.timeText} · 最新` : it.timeText));
      btn.appendChild(makeEl("b", "", it.title));
      btn.addEventListener("click", () => {
        if (it.kind === "snap") {
          previewSnapshot(it.seq);
        } else if (it.targetType === "container" || it.targetType === "door") {
          selectTarget({ type: it.targetType, idx: it.targetIdx });
          view3d.focusSelected();
          switchTab("detail");
        }
      });
      strip.appendChild(btn);
    });
  }

  function addMetricCard(parent, label, mainText, unitText, valClass) {
    const m = makeEl("div", "m");
    m.appendChild(makeEl("span", "", label));
    const b = makeEl("b", valClass || "", mainText);
    if (unitText) {
      b.appendChild(makeEl("small", "", unitText));
    }
    m.appendChild(b);
    parent.appendChild(m);
  }

  function renderDetailPane() {
    const sc = activeScene();
    if (!sc) return;
    const writable = isWritable();

    const selTitle = el("selTitle");
    const selBadge = el("selBadge");
    const selMetrics = el("selMetrics");
    const inlineCtrl = el("inlineControls");
    clearEl(selMetrics);
    clearEl(inlineCtrl);

    if (state.selection.type === "door" && sc.doors[state.selection.idx]) {
      const d = sc.doors[state.selection.idx];
      const nameA = sc.containers[d.a] ? sc.containers[d.a].name : `#${d.a}`;
      const nameB = d.b >= 0 && sc.containers[d.b] ? sc.containers[d.b].name : "离岛悬崖导出";
      selTitle.textContent = `边界：${d.name} (#${d.idx})`;

      if (d.breached) {
        selBadge.className = "badge red";
        selBadge.textContent = "外部桩已失稳";
      } else if (d.eroding) {
        selBadge.className = "badge red";
        selBadge.textContent = "超顶冲刷中";
      } else if (d.two_way && d.flow_m3s < -1e-4) {
        selBadge.className = "badge amber";
        selBadge.textContent = "双向倒流中";
      } else if (d.conductance <= 1e-6) {
        selBadge.className = "badge muted";
        selBadge.textContent = "通道关闭";
      } else if (Math.abs(d.flow_m3s) > 1e-4) {
        selBadge.className = "badge water";
        selBadge.textContent = "正向过流";
      } else {
        selBadge.className = "badge muted";
        selBadge.textContent = "未越门槛";
      }

      addMetricCard(selMetrics, "当前有向流量", d.flow_m3s.toFixed(2), "m³/s",
        d.flow_m3s < -1e-4 ? "txt-amber" : (d.breached ? "txt-coral" : "txt-water"));
      addMetricCard(selMetrics, "当前门槛高程", d.sill_m.toFixed(2), "m");
      addMetricCard(selMetrics, "通道导水开度", d.conductance.toFixed(2), "m²/s");
      if (d.feeds_waterfall) {
        addMetricCard(selMetrics, "悬崖空中在途", d.waterfall_inflight_m3.toFixed(2), "m³", "txt-water");
      } else if (d.has_stub) {
        addMetricCard(selMetrics, "外部边界测试桩",
          d.stub_mode === "rigid" ? "刚性边界" : "可冲刷/超压桩", "",
          d.stub_mode === "rigid" ? "txt-sm" : "txt-coral");
      } else {
        addMetricCard(selMetrics, "连接拓扑", `${nameA} ${d.two_way ? "↔" : "→"} ${nameB}`, "", "txt-sm");
      }

      renderDetailChart(sc, "door", d.idx);

      // 边界门就地参数微调控件
      const rowSill = makeEl("div", "ctrl-row");
      rowSill.appendChild(makeEl("label", "", `门槛 (≥${d.min_sill_m.toFixed(1)}m)`));
      const inpSill = document.createElement("input");
      inpSill.type = "number";
      inpSill.step = "0.2";
      inpSill.min = String(d.min_sill_m);
      inpSill.value = d.sill_m.toFixed(2);
      inpSill.disabled = !writable;
      const btnSill = makeEl("button", "mini soft-water", "设门槛");
      btnSill.type = "button";
      btnSill.disabled = !writable;
      btnSill.addEventListener("click", () => {
        const val = parseFloat(inpSill.value);
        if (!Number.isFinite(val)) return showError("请输入合法门槛高程数值");
        runAction("set_door_sill", { door_idx: d.idx, sill_m: val }, "调整边界门槛…");
      });
      rowSill.appendChild(inpSill);
      rowSill.appendChild(btnSill);
      inlineCtrl.appendChild(rowSill);

      const rowK = makeEl("div", "ctrl-row");
      rowK.appendChild(makeEl("label", "", "导水开度"));
      const inpK = document.createElement("input");
      inpK.type = "number";
      inpK.step = "0.5";
      inpK.min = "0";
      inpK.value = d.conductance.toFixed(2);
      inpK.disabled = !writable;
      const btnK = makeEl("button", "mini soft-water", "设开度");
      btnK.type = "button";
      btnK.disabled = !writable;
      btnK.addEventListener("click", () => {
        const val = parseFloat(inpK.value);
        if (!Number.isFinite(val) || val < 0) return showError("开度须为非负数值");
        runAction("set_door_conductance", { door_idx: d.idx, conductance: val }, "调整通道开度…");
      });
      const btnToggleK = makeEl("button", "mini ghost", d.conductance > 1e-4 ? "关闭" : "开启");
      btnToggleK.type = "button";
      btnToggleK.disabled = !writable;
      btnToggleK.addEventListener("click", () => {
        const nextK = d.conductance > 1e-4 ? 0.0 : Math.max(1.0, d.default_conductance || 12.0);
        runAction("set_door_conductance", { door_idx: d.idx, conductance: nextK }, "开关通道…");
      });
      rowK.appendChild(inpK);
      rowK.appendChild(btnK);
      rowK.appendChild(btnToggleK);
      inlineCtrl.appendChild(rowK);

      if (d.has_stub) {
        const stubRow = makeEl("div", "ctx-actions");
        const isRigid = d.stub_mode === "rigid";
        const btnStub = makeEl("button", isRigid ? "soft-amber" : "danger",
          isRigid ? "启用外部冲刷测试桩并重置门槛" : "切换为刚性边界并恢复门槛");
        btnStub.type = "button";
        btnStub.disabled = !writable;
        btnStub.addEventListener("click", () => {
          runAction("set_boundary_stub", {
            door_idx: d.idx,
            mode: isRigid ? "erodible" : "rigid"
          }, "切换外部边界响应桩…");
        });
        stubRow.appendChild(btnStub);
        inlineCtrl.appendChild(stubRow);
      }
    } else {
      const idx = clampIdx(state.selection.idx, sc.containers.length);
      const c = sc.containers[idx];
      selTitle.textContent = `选中：${c.name}（容器 #${c.idx}）`;

      if (c.threshold_active) {
        selBadge.className = "badge red";
        selBadge.textContent = "越线唤醒";
      } else if (c.is_movable && c.evap_factor <= 1e-6) {
        selBadge.className = "badge water";
        selBadge.textContent = "盖盖零蒸发";
      } else if (c.dormant) {
        selBadge.className = "badge muted";
        selBadge.textContent = "干涸休眠";
      } else {
        selBadge.className = "badge water";
        selBadge.textContent = "活跃蓄水";
      }

      addMetricCard(selMetrics, "当前水位", c.head_m.toFixed(2), "m");
      const vf = fmtVolume(c.volume_m3);
      addMetricCard(selMetrics, "当前蓄水量", vf.num, vf.unit);

      if (c.has_threshold) {
        addMetricCard(
          selMetrics,
          `阈值线 (${c.threshold_head_m.toFixed(2)}m)`,
          c.threshold_active ? "已越过" : "未越过",
          "",
          c.threshold_active ? "txt-coral" : "txt-green"
        );
      } else {
        addMetricCard(selMetrics, "参考容积占比", `${(c.fill_ratio * 100).toFixed(1)}`, "%", "txt-water");
      }
      addMetricCard(selMetrics, "槽体形态", describeContainerShape(c), "", "txt-sm");

      renderDetailChart(sc, "container", c.idx);

      const subNote = makeEl("div", "detail-subnote");
      subNote.appendChild(makeEl("span", "", `去向：${c.sink_desc}`));
      subNote.appendChild(makeEl("span", "", `标高 ${c.bed_m.toFixed(1)}~${c.top_head_m.toFixed(1)}m`));
      inlineCtrl.appendChild(subNote);

      // 查找与该容器相连的第一道代表性边界门
      const linkedDoor = sc.doors.find((d) => d.a === c.idx || d.b === c.idx);
      const actRow = makeEl("div", "ctx-actions");

      if (linkedDoor) {
        const btnDoor = makeEl("button", "soft-water", `调相连边界：${linkedDoor.name}`);
        btnDoor.type = "button";
        btnDoor.addEventListener("click", () => selectTarget({ type: "door", idx: linkedDoor.idx }));
        actRow.appendChild(btnDoor);
      }

      const injAmount = c.is_movable ? 0.01 : (sc.preset.id === "pump-loop" ? 100.0 : 10000.0);
      const btnInj = makeEl("button", "ghost", `注水 +${fmtVolText(injAmount)}`);
      btnInj.type = "button";
      btnInj.disabled = !writable;
      btnInj.addEventListener("click", () => {
        runAction("inject_container", { container_idx: c.idx, volume_m3: injAmount }, "向容器注水…");
      });
      actRow.appendChild(btnInj);

      const btnFocus = makeEl("button", "ghost", "聚焦");
      btnFocus.type = "button";
      btnFocus.addEventListener("click", () => {
        if (state.viewMode !== "3d") switchView("3d");
        view3d.focusSelected();
        renderCameraBar();
      });
      actRow.appendChild(btnFocus);

      inlineCtrl.appendChild(actRow);
    }

    // 全域水账守恒卡片
    const lg = sc.ledger;
    const lgMetrics = el("ledgerMetrics");
    clearEl(lgMetrics);
    const resOk = Math.abs(lg.mass_residual_m3) < 0.1;
    el("ledgerBadge").className = "badge " + (resOk ? "ok" : "red");
    el("ledgerBadge").textContent = resOk ? "总账平衡" : "残差告警";

    const fIn = fmtVolume(lg.rain_in_m3 + lg.external_in_m3);
    const fLoss = fmtVolume(lg.evap_out_m3 + lg.deep_seep_out_m3);
    const fExp = fmtVolume(lg.island_export_m3);
    const fSto = fmtVolume(lg.stored_m3);

    addMetricCard(lgMetrics, "累计降雨与注水", fIn.num, fIn.unit);
    addMetricCard(lgMetrics, "蒸发与深层下渗", fLoss.num, fLoss.unit);
    addMetricCard(lgMetrics, "悬崖离岛导出", fExp.num, fExp.unit);
    addMetricCard(lgMetrics, "当前域内存水", fSto.num, fSto.unit, "txt-water");

    const foot = el("ledgerFootnote");
    clearEl(foot);
    const eMj = lg.potential_energy_mj;
    const eTxt = Math.abs(eMj) >= 1e8
      ? `${(eMj / 1e8).toFixed(2)} 亿 MJ`
      : (Math.abs(eMj) >= 1e4 ? `${(eMj / 1e4).toFixed(1)} 万 MJ` : `${eMj.toFixed(2)} MJ`);
    foot.appendChild(makeEl("span", "", `守恒残差: ${lg.mass_residual_m3.toExponential(2)} m³`));
    foot.appendChild(makeEl("span", "", `重力势能: ${eTxt}`));
    if (sc.preset && sc.preset.weather_note) {
      foot.appendChild(makeEl("span", "footnote-wide", sc.preset.weather_note));
    }

    // 双轨摘要条
    const miniCard = el("compareMiniCard");
    const miniTitle = el("compareMiniTitle");
    const miniSub = el("compareMiniSub");
    const miniBtn = el("btnMiniCompare");
    if (sc.compare) {
      miniCard.classList.remove("pending");
      miniTitle.textContent = sc.compare.consistent
        ? `✓ 双轨对账一致 · 提速 ${sc.compare.speedup.toFixed(1)} 倍`
        : "⚠ 双轨对账存在偏差";
      miniSub.textContent = `最大差 ${fmtDiffVolume(sc.compare.max_vol_abs_m3)} · ${sc.compare.events_folded_count} 条水文事件核对完成`;
      miniBtn.textContent = "看明细";
    } else {
      miniCard.classList.add("pending");
      miniTitle.textContent = "⇄ 尚未运行当前双轨对账";
      miniSub.textContent = "点击右侧按钮验证持续展开 vs 折叠快进等价性";
      miniBtn.textContent = "立即对账";
    }

    // 快捷切换实验列表
    const qList = el("quickJobList");
    clearEl(qList);
    const sources = (state.schema && state.schema.sources) || {};
    const topJobs = state.jobs.slice(0, 3);
    for (const j of topJobs) {
      const isCur = state.currentJob && j.id === state.currentJob.id;
      const row = makeEl("div", "job-row" + (isCur ? " cur" : ""));
      const left = makeEl("div", "");
      const sTitle = sources[j.source] ? sources[j.source].title : j.source;
      left.appendChild(makeEl("b", "", sTitle));
      left.appendChild(makeEl("small", "", `${fmtSimClock(j.elapsed_s || 0, true)} · rev ${j.rev}`));
      const badge = makeEl("span", "badge " + (isCur ? "water" : (j.consistent ? "ok" : "muted")),
        isCur ? "当前" : (j.consistent ? "一致" : (j.readonly ? "只读" : "可写")));
      row.appendChild(left);
      row.appendChild(badge);
      row.addEventListener("click", () => {
        if (!isCur) openJob(j.id);
      });
      qList.appendChild(row);
    }
  }

  function describeContainerShape(c) {
    const knots = Array.isArray(c.knots) ? c.knots : [];
    const n = knots.length;
    if (n < 2) return `${c.sink_desc || "标准槽体"}`;
    const last = knots[n - 1];
    const prev = knots[n - 2];
    const aTop = last[2] > 0
      ? last[2]
      : (last[0] - prev[0]) / Math.max(1e-3, last[1] - prev[1]);
    let aBot = knots[0][2];
    if (!(aBot > 0)) {
      let m = 1;
      while (m < n - 1 && knots[m][1] - knots[0][1] < 1e-4) m++;
      const segMean = (knots[m][0] - knots[0][0]) / Math.max(1e-4, knots[m][1] - knots[0][1]);
      const spanH = Math.max(1e-3, last[1] - knots[0][1]);
      if (knots[m][2] > 0 && knots[m][1] - knots[0][1] < spanH * 0.02) {
        aBot = knots[m][2];
      } else if (knots[m][2] > 0) {
        aBot = Math.min(knots[m][2], segMean);
      } else {
        aBot = segMean;
      }
    }
    let prefix = "直筒";
    if (aTop > aBot * 1.18) prefix = "上宽下窄";
    else if (aBot > aTop * 1.18) prefix = "下宽上窄";
    return `${prefix} ${n} 折点`;
  }

  function clampIdx(i, len) {
    if (!len) return 0;
    return i >= 0 && i < len ? i : 0;
  }

  function renderDetailChart(sc, targetType, idx) {
    const canvas = el("detailChart");
    const W = canvas.clientWidth || 306;
    const H = 84;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    canvas.width = Math.round(W * dpr);
    canvas.height = Math.round(H * dpr);
    const ctx = canvas.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);

    ctx.fillStyle = "#f7fbfd";
    ctx.fillRect(0, 0, W, H);

    const jobId = state.currentJob ? state.currentJob.id : "";
    const serverTrace = Array.isArray(sc.trace) && sc.trace.length > 0 ? sc.trace : null;
    const localTrace = state.traces.get(jobId) || [];
    const series = [];
    if (serverTrace && serverTrace.length >= localTrace.length) {
      for (const pt of serverTrace) {
        const val = targetType === "door" ? ((pt.q && pt.q[idx]) || 0) : ((pt.v && pt.v[idx]) || 0);
        series.push({ t: pt.t_s, v: val });
      }
    } else {
      for (const pt of localTrace) {
        const val = targetType === "door" ? (pt.flows[idx] || 0) : (pt.volumes[idx] || 0);
        series.push({ t: pt.t_s, v: val });
      }
    }
    const realCount = series.length;
    if (series.length === 0) {
      const curVal = targetType === "door" ? sc.doors[idx].flow_m3s : sc.containers[idx].volume_m3;
      series.push({ t: sc.elapsed_s, v: curVal });
    }
    if (series.length === 1) {
      series.unshift({ t: Math.max(0, series[0].t - 1), v: series[0].v });
    }

    let minV = 0;
    let maxV = 0;
    let peakIdx = 0;
    for (let i = 0; i < series.length; i++) {
      if (series[i].v < minV) minV = series[i].v;
      if (series[i].v > maxV) {
        maxV = series[i].v;
        peakIdx = i;
      }
    }
    if (maxV - minV < 1e-6) {
      maxV = minV + 1.0;
    }

    const padL = 62, padR = 12, padT = 15, padB = 20;
    const plotW = W - padL - padR;
    const plotH = H - padT - padB;

    const isAlarm = targetType === "container" && sc.containers[idx] && sc.containers[idx].threshold_active;
    const lineCol = isAlarm ? "#d9483b" : "#0c8599";

    ctx.strokeStyle = "#dfe9ee";
    ctx.setLineDash([3, 3]);
    ctx.beginPath();
    ctx.moveTo(padL, padT);
    ctx.lineTo(W - padR, padT);
    ctx.stroke();
    ctx.setLineDash([]);

    ctx.strokeStyle = "#d3e2e9";
    ctx.beginPath();
    ctx.moveTo(padL, padT + plotH);
    ctx.lineTo(W - padR, padT + plotH);
    ctx.stroke();

    ctx.fillStyle = "#6b8594";
    ctx.font = '500 9.5px Consolas,"Microsoft YaHei UI",monospace';
    const topLabel = targetType === "door" ? `${maxV.toFixed(1)}m³/s` : fmtVolText(maxV);
    const botLabel = targetType === "door" ? `${minV.toFixed(1)}` : fmtVolText(minV);
    ctx.fillText(topLabel, 4, padT + 4);
    ctx.fillText(botLabel, 4, padT + plotH + 3);

    const mapPt = (i) => {
      const x = padL + (i / Math.max(1, series.length - 1)) * plotW;
      const y = padT + plotH - ((series[i].v - minV) / (maxV - minV)) * plotH;
      return { x, y };
    };

    const grad = ctx.createLinearGradient(0, padT, 0, padT + plotH);
    if (isAlarm) {
      grad.addColorStop(0, "rgba(217, 72, 59, 0.26)");
      grad.addColorStop(1, "rgba(217, 72, 59, 0.02)");
    } else {
      grad.addColorStop(0, "rgba(12, 133, 153, 0.24)");
      grad.addColorStop(1, "rgba(12, 133, 153, 0.02)");
    }

    ctx.beginPath();
    const p0 = mapPt(0);
    ctx.moveTo(p0.x, padT + plotH);
    for (let i = 0; i < series.length; i++) {
      const p = mapPt(i);
      ctx.lineTo(p.x, p.y);
    }
    const pLast = mapPt(series.length - 1);
    ctx.lineTo(pLast.x, padT + plotH);
    ctx.closePath();
    ctx.fillStyle = grad;
    ctx.fill();

    ctx.beginPath();
    for (let i = 0; i < series.length; i++) {
      const p = mapPt(i);
      if (i === 0) ctx.moveTo(p.x, p.y);
      else ctx.lineTo(p.x, p.y);
    }
    ctx.strokeStyle = lineCol;
    ctx.lineWidth = 2.1;
    ctx.stroke();

    const pk = mapPt(peakIdx);
    ctx.fillStyle = "#fff";
    ctx.strokeStyle = lineCol;
    ctx.lineWidth = 2.1;
    ctx.beginPath();
    ctx.arc(pk.x, pk.y, 3.3, 0, Math.PI * 2);
    ctx.fill();
    ctx.stroke();

    ctx.fillStyle = "#6b8594";
    ctx.fillText(realCount <= 1 ? "初态基线" : `采样 ${realCount} 帧`, padL, H - 5);
    ctx.fillStyle = isAlarm ? "#b83428" : "#0b7285";
    ctx.textAlign = "right";
    ctx.fillText(`当前 ${targetType === "door" ? series[series.length - 1].v.toFixed(2) + " m³/s" : fmtVolText(series[series.length - 1].v)}`, W - padR, H - 5);
    ctx.textAlign = "left";
  }

  function renderComparePane() {
    const sc = activeScene();
    const cmp = sc ? sc.compare : null;
    const verdict = el("cmpVerdictBadge");
    const metrics = el("cmpSummaryMetrics");
    const reasonBox = el("cmpReasonBox");
    const cBody = el("cmpContainerBody");
    const eBadge = el("cmpEventBadge");
    const eBody = el("cmpEventBody");
    const mBadge = el("cmpMassBadge");
    const mSum = el("cmpMassSummary");

    clearEl(metrics);
    clearEl(cBody);
    clearEl(eBody);

    if (sc && sc.preset.id === "pump-loop") {
      el("btnCmpFull").textContent = "跑 24 小时 1s 精细双轨对账";
    } else if (sc && sc.preset.is_real_island) {
      el("btnCmpFull").textContent = "跑 30 天春汛双轨对账";
    } else {
      el("btnCmpFull").textContent = "跑完整 10 年双轨对账";
    }

    if (!cmp) {
      verdict.className = "badge water";
      verdict.textContent = "待运行";
      reasonBox.classList.add("is-hidden");
      addMetricCard(metrics, "折叠快进耗时", "—", "");
      addMetricCard(metrics, "相对展开提速", "—", "");
      addMetricCard(metrics, "最大水量差", "—", "");
      addMetricCard(metrics, "边界门槛差", "—", "");

      const tr = makeEl("tr", "");
      const td = makeEl("td", "", "点击上方「核对当前进度」或「跑完整 10 年双轨对账」开始验证");
      td.colSpan = 4;
      tr.appendChild(td);
      cBody.appendChild(tr);

      eBadge.className = "badge muted";
      eBadge.textContent = "待核对";
      const er = makeEl("tr", "");
      const ed = makeEl("td", "", "暂无对账记录");
      ed.colSpan = 3;
      er.appendChild(ed);
      eBody.appendChild(er);
      return;
    }

    verdict.className = "badge " + (cmp.consistent ? "ok" : "red");
    verdict.textContent = cmp.consistent ? "✓ 严丝合缝" : "⚠ 存在差异";

    const foldSec = cmp.folded_ms >= 100 ? (cmp.folded_ms / 1000).toFixed(2) : cmp.folded_ms.toFixed(1);
    const foldUnit = cmp.folded_ms >= 100 ? "秒" : "ms";
    addMetricCard(metrics, "折叠快进耗时", foldSec, foldUnit, "txt-water");
    addMetricCard(metrics, "相对展开提速", cmp.speedup.toFixed(1), "倍", "txt-amber");
    addMetricCard(metrics, "最大水量差", fmtDiffVolume(cmp.max_vol_abs_m3), "", cmp.consistent ? "txt-green" : "txt-coral");
    addMetricCard(metrics, "边界门槛差", cmp.max_sill_diff_m.toFixed(4), "米", cmp.consistent ? "txt-green" : "txt-coral");

    if (cmp.reasons && cmp.reasons.length > 0) {
      reasonBox.classList.remove("is-hidden");
      reasonBox.textContent = "异常原因：" + cmp.reasons.join("；");
    } else {
      reasonBox.classList.add("is-hidden");
    }

    for (const c of cmp.containers) {
      const tr = makeEl("tr", "");
      tr.appendChild(makeEl("td", "", c.name));
      tr.appendChild(makeEl("td", "", fmtVolText(c.unfolded_m3, true)));
      tr.appendChild(makeEl("td", "", fmtVolText(c.folded_m3, true)));
      tr.appendChild(makeEl("td", c.rel_diff < 1e-5 ? "ok-txt" : "err-txt", fmtDiffVolume(c.diff_m3)));
      cBody.appendChild(tr);
    }

    eBadge.className = "badge " + (cmp.event_seq_match ? "ok" : "red");
    eBadge.textContent = cmp.event_seq_match
      ? `${cmp.events_folded_count} / ${cmp.events_unfolded_count} 一致`
      : `${cmp.events_folded_count} vs ${cmp.events_unfolded_count} 失配`;

    if (cmp.events.length === 0) {
      const tr = makeEl("tr", "");
      const td = makeEl("td", "", "对账时段内无跨越阈值或外部动作事件（双轨均 0 条）");
      td.colSpan = 3;
      tr.appendChild(td);
      eBody.appendChild(tr);
    } else {
      for (const ev of cmp.events) {
        const tr = makeEl("tr", "");
        tr.appendChild(makeEl("td", "", ev.title));
        tr.appendChild(makeEl("td", "", ev.unfolded_t_s >= 0 ? fmtSimClock(ev.unfolded_t_s, true) : "—"));
        tr.appendChild(makeEl("td", ev.match ? "ok-txt" : "err-txt",
          ev.match ? `${ev.dt_ms.toFixed(2)} ms` : "失配"));
        eBody.appendChild(tr);
      }
    }

    const resOk = Math.abs(cmp.mass_residual_folded_m3) < 0.1;
    mBadge.className = "badge " + (resOk ? "ok" : "red");
    mBadge.textContent = resOk ? "无凭空增减水" : "残差超标";
    mSum.textContent =
      `对账区间 [0, ${fmtSimClock(cmp.target_s, true)}]（展开基准步长 ${cmp.unfolded_dt_s}s，耗时 ${(cmp.unfolded_ms / 1000).toFixed(2)}s）：` +
      `总入水（降雨 ${fmtVolText(cmp.total_rain_in_m3)} + 注水 ${fmtVolText(cmp.total_external_in_m3)}）` +
      `= 总出水（蒸发与深层下渗 ${fmtVolText(cmp.total_evap_out_m3 + cmp.total_deep_seep_out_m3)} + 离岛导出 ${fmtVolText(cmp.total_island_export_m3)}）` +
      `+ 域内存量变化，折叠残差 ${cmp.mass_residual_folded_m3.toExponential(2)} m³。`;
  }

  function renderHistoryPane() {
    el("jobCountNum").textContent = String(state.jobs.length);
    const job = state.currentJob;
    if (!job) return;

    const modeBadge = el("curExpModeBadge");
    modeBadge.className = "badge " + (job.readonly ? "muted" : "water");
    modeBadge.textContent = job.readonly ? "只读记录" : "可编辑";
    el("revBadge").textContent = `rev ${job.rev}`;

    // 快照列表
    const snapList = el("snapshotList");
    clearEl(snapList);
    const snaps = (job.events || []).filter((e) => Boolean(e.sha256));
    if (snaps.length === 0) {
      snapList.appendChild(makeEl("div", "task-item", "尚无已保存快照，点击上方「保存快照」可创建随时可回退/可分支的 ZZCW 存档帧。"));
    } else {
      for (const s of snaps) {
        const row = makeEl("div", "snap-item");
        const t = s.a ? s.a.elapsed_s : 0;
        row.appendChild(makeEl("span", "", `#${s.seq} · ${fmtSimClock(t, true)}`));
        const btns = makeEl("div", "snap-item-btns");

        const bPrev = makeEl("button", "mini " + (state.previewSeq === s.seq ? "soft-amber" : "ghost"), "预览");
        bPrev.type = "button";
        bPrev.addEventListener("click", () => previewSnapshot(s.seq));
        btns.appendChild(bPrev);

        if (!job.readonly) {
          const bRest = makeEl("button", "mini ghost", "恢复");
          bRest.type = "button";
          bRest.disabled = state.busy;
          bRest.addEventListener("click", () => runAction("restore", s.seq, `正在恢复快照 #${s.seq}…`));
          btns.appendChild(bRest);
        }

        const bFork = makeEl("button", "mini soft-water", "分支复制");
        bFork.type = "button";
        bFork.disabled = state.busy;
        bFork.addEventListener("click", () => runAction("fork", s.seq, `从快照 #${s.seq} 分支复制新实验…`));
        btns.appendChild(bFork);

        row.appendChild(btns);
        snapList.appendChild(row);
      }
    }

    // 任务流水
    const tList = el("taskHistoryList");
    clearEl(tList);
    const tasks = (job.tasks || []).slice().reverse().slice(0, 25);
    for (const tk of tasks) {
      const item = makeEl("div", "task-item");
      const reqStr = tk.requested !== null && tk.requested !== undefined
        ? (typeof tk.requested === "object" ? JSON.stringify(tk.requested) : String(tk.requested))
        : "";
      item.appendChild(makeEl("span", "", `[rev ${tk.rev}] ${tk.action} ${reqStr}`));
      item.appendChild(makeEl("span", "", `${tk.status} · ${(tk.wall_ms || 0).toFixed(1)} ms`));
      tList.appendChild(item);
    }

    // CLI 复现命令
    const port = location.port || "4193";
    const cliLines = [
      `python -X utf8 tools/lab/lab.py --port ${port} show ${job.id}`,
      `python -X utf8 tools/lab/lab.py --port ${port} scene ${job.id}`,
      `python -X utf8 tools/lab/lab.py --port ${port} do ${job.id} compare_tracks "{\\"horizon\\":\\"auto\\"}"`
    ];
    el("cliCommandBox").textContent = cliLines.join("\n");

    // 本机全部实验列表
    const allBox = el("allJobsList");
    clearEl(allBox);
    const sources = (state.schema && state.schema.sources) || {};
    for (const j of state.jobs) {
      const isCur = job && j.id === job.id;
      const row = makeEl("div", "job-row" + (isCur ? " cur" : ""));
      const left = makeEl("div", "");
      left.appendChild(makeEl("b", "", sources[j.source] ? sources[j.source].title : j.source));
      left.appendChild(makeEl("small", "", `${j.id.slice(0, 8)} · ${fmtSimClock(j.elapsed_s || 0, true)} · ${j.readonly ? "只读" : "可编辑"}`));
      const badge = makeEl("span", "badge " + (isCur ? "water" : (j.consistent ? "ok" : "muted")),
        isCur ? "当前" : (j.consistent ? "✓ 一致" : j.status));
      row.appendChild(left);
      row.appendChild(badge);
      row.addEventListener("click", () => {
        if (!isCur) openJob(j.id);
      });
      allBox.appendChild(row);
    }
  }

  function updateControlStates() {
    const writable = isWritable();
    el("btnPlay").disabled = !writable || state.playing;
    el("btnPause").disabled = !state.playing;

    for (const id of ["btnWeatherStorm", "btnWeatherDrought", "btnWeatherNatural", "btnRunHorizon", "btnSaveSnap", "btnHistSave", "btnHistReset", "btnHistArchive"]) {
      const b = el(id);
      if (b) b.disabled = !writable;
    }
    document.querySelectorAll("[data-advance]").forEach((b) => {
      b.disabled = !writable;
    });
    document.querySelectorAll("#quickBoundaryBar button").forEach((b) => {
      if (b.dataset.allowReadonly === "1") {
        b.disabled = Boolean(state.busy);
      } else if (!writable) {
        b.disabled = true;
      }
    });
    document.querySelectorAll("#inlineControls input").forEach((inp) => {
      inp.disabled = !writable;
    });
    const canCompare = Boolean(state.currentJob && !state.currentJob.readonly && !state.busy);
    el("btnQuickCompare").disabled = !canCompare;
    el("btnCmpCurrent").disabled = !canCompare;
    el("btnCmpFull").disabled = !canCompare;
    el("btnReplayCopy").disabled = !state.currentJob || state.busy;
  }

  // -------------------------------------------------------------------------
  // 事件绑定与启动初始化
  // -------------------------------------------------------------------------
  function bindStaticControls() {
    window.addEventListener("click", () => closeAllMenus());
    window.addEventListener("resize", () => {
      view3d.render();
      view2d.render();
      const sc = activeScene();
      if (sc) renderDetailPane();
    });

    el("btnCloseToast").addEventListener("click", () => el("errorToast").classList.add("is-hidden"));
    el("btnBackLive").addEventListener("click", () => exitPreview());

    // 顶栏下拉菜单
    el("btnPresetMenu").addEventListener("click", (e) => {
      e.stopPropagation();
      const m = el("presetMenu");
      const hidden = m.classList.contains("is-hidden");
      closeAllMenus();
      if (hidden) m.classList.remove("is-hidden");
    });

    el("btnNewEdit").addEventListener("click", () => createNewExperiment(state.selectedPreset, "edit"));
    el("btnNewMore").addEventListener("click", (e) => {
      e.stopPropagation();
      const m = el("newModeMenu");
      const hidden = m.classList.contains("is-hidden");
      closeAllMenus();
      if (hidden) m.classList.remove("is-hidden");
    });
    document.querySelectorAll("[data-new-mode]").forEach((btn) => {
      btn.addEventListener("click", () => createNewExperiment(state.selectedPreset, btn.dataset.newMode));
    });

    el("btnView3d").addEventListener("click", () => switchView("3d"));
    el("btnView2d").addEventListener("click", () => switchView("2d"));

    // 右侧标签切换
    el("tabDetail").addEventListener("click", () => switchTab("detail"));
    el("tabCompare").addEventListener("click", () => switchTab("compare"));
    el("tabHistory").addEventListener("click", () => switchTab("history"));

    // 天气快捷按钮
    document.querySelectorAll("[data-weather]").forEach((btn) => {
      btn.addEventListener("click", () => {
        stopPlayback();
        runAction("weather_override", btn.dataset.weather, "切换天气供给…");
      });
    });

    // 播放与快进控制
    el("btnPlay").addEventListener("click", () => startPlayback());
    el("btnPause").addEventListener("click", () => stopPlayback());

    el("btnSpeedMenu").addEventListener("click", (e) => {
      e.stopPropagation();
      const m = el("speedMenu");
      const hidden = m.classList.contains("is-hidden");
      closeAllMenus();
      if (hidden) m.classList.remove("is-hidden");
    });
    document.querySelectorAll("[data-rate]").forEach((btn) => {
      btn.addEventListener("click", () => {
        state.playRate = Number(btn.dataset.rate);
        closeAllMenus();
        const sc = activeScene();
        if (sc) renderTimelineAndMilestones(sc);
      });
    });

    document.querySelectorAll("[data-advance]").forEach((btn) => {
      btn.addEventListener("click", () => {
        stopPlayback();
        let dt = Number(btn.dataset.advance);
        const sc = activeScene();
        if (dt === 31536000 && sc && sc.preset && sc.preset.calendar_year_days > 0) {
          dt = sc.preset.calendar_year_days * SEC_DAY;
        }
        runAction("advance", dt, `折叠快进 +${btn.textContent.replace("+", "")}…`);
      });
    });

    el("btnRunHorizon").addEventListener("click", () => {
      stopPlayback();
      const sc = activeScene();
      if (!sc) return;
      const horizonS = (sc.preset && sc.preset.horizon_s > 0) ? sc.preset.horizon_s : SEC_YEAR * 10;
      const goal = (sc.preset.id === "pump-loop" && sc.elapsed_s < 24 * SEC_HOUR - 1)
        ? 24 * SEC_HOUR
        : horizonS;
      const rem = Math.max(1.0, goal - sc.elapsed_s);
      runAction("advance", rem, "折叠快进跑完全周期…");
    });

    el("btnSaveSnap").addEventListener("click", () => {
      stopPlayback();
      runAction("save", undefined, "正在保存 ZZCW 快照…");
    });
    el("btnReplayCopy").addEventListener("click", () => {
      stopPlayback();
      runAction("replay", undefined, "正在新实验按原样完整重跑…");
    });

    // 双轨对账动作
    const triggerCompare = async (hz) => {
      stopPlayback();
      const res = await runAction("compare_tracks", { horizon: hz }, "正在执行展开 vs 折叠双轨对账…");
      if (res) switchTab("compare");
    };
    el("btnQuickCompare").addEventListener("click", () => triggerCompare("auto"));
    el("btnCmpCurrent").addEventListener("click", () => triggerCompare("current"));
    el("btnCmpFull").addEventListener("click", () => triggerCompare("full_10y"));
    el("btnMiniCompare").addEventListener("click", () => {
      const sc = activeScene();
      if (sc && sc.compare) switchTab("compare");
      else triggerCompare("auto");
    });

    // 实验记录页操作
    el("btnHistSave").addEventListener("click", () => {
      stopPlayback();
      runAction("save", undefined, "保存 ZZCW 快照…");
    });
    el("btnHistReset").addEventListener("click", () => {
      stopPlayback();
      runAction("reset", undefined, "重置实验至初态…");
    });
    el("btnHistArchive").addEventListener("click", () => {
      stopPlayback();
      runAction("archive", undefined, "归档为只读实验…");
    });
    el("btnRefreshJobs").addEventListener("click", async () => {
      try {
        state.jobs = await apiGet("/jobs");
        renderHistoryPane();
        renderDetailPane();
      } catch (err) {
        showError(err.message);
      }
    });
    el("btnCopyCli").addEventListener("click", async () => {
      const txt = el("cliCommandBox").textContent;
      try {
        if (navigator.clipboard && navigator.clipboard.writeText) {
          await navigator.clipboard.writeText(txt);
          el("btnCopyCli").textContent = "✓ 已复制";
          setTimeout(() => { el("btnCopyCli").textContent = "复制命令"; }, 1600);
        }
      } catch (_) {
        // 忽略无剪贴板权限环境
      }
    });
  }

  async function bootstrap() {
    view3d = new window.Container3DView(el("scene3d"), (target) => selectTarget(target));
    view2d = new window.Container2DView(el("topo2d"), (target) => selectTarget(target));
    bindStaticControls();

    const urlParams = new URLSearchParams(location.search);
    if (urlParams.get("view") === "2d") {
      switchView("2d");
    }

    try {
      state.schema = await apiGet("");
      state.jobs = await apiGet("/jobs");
      const reqJob = urlParams.get("job");
      const reqPreset = urlParams.get("preset");

      if (reqJob && state.jobs.some((j) => j.id === reqJob)) {
        await openJob(reqJob);
      } else if (reqPreset && state.schema.sources && state.schema.sources[reqPreset]) {
        state.selectedPreset = reqPreset;
        const match = state.jobs.find((j) => j.source === reqPreset && !j.readonly);
        if (match) await openJob(match.id);
        else await createNewExperiment(reqPreset, "edit");
      } else if (state.jobs.length > 0) {
        await openJob(state.jobs[0].id);
      } else {
        await createNewExperiment("basin-net-stub", "edit");
      }

      const reqBasin = urlParams.get("basin");
      if (reqBasin !== null && reqBasin !== "") {
        applyBasinFilter(reqBasin === "all" ? null : Number(reqBasin), true);
      }

      const reqCam = urlParams.get("cam");
      if (reqCam && view3d) {
        view3d.applyCameraPreset(reqCam, true);
        renderCameraBar();
        view3d.render();
      }
      if (urlParams.get("labels") === "0" && view3d && view3d.showLabels) {
        view3d.toggleLabels();
        renderCameraBar();
      }
    } catch (err) {
      showError("初始化连接失败: " + err.message);
    }
  }

  window.addEventListener("DOMContentLoaded", bootstrap);
})();
