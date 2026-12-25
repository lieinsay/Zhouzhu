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

  function setTextIfChanged(node, text) {
    if (!node) return;
    const next = String(text);
    if (node.textContent !== next) node.textContent = next;
  }

  function setClassIfChanged(node, cls) {
    if (!node) return;
    if (node.className !== cls) node.className = cls;
  }

  function fmtSimClock(sec, compact, presetOverride) {
    const sc = activeScene();
    const p = presetOverride || (sc && sc.preset) || null;
    const yearDays = (p && p.calendar_year_days > 0) ? p.calendar_year_days : 365;
    const secPerYear = yearDays * SEC_DAY;
    const openOffset = p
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
    observe: null, // { mode: "live"|"archive", port, world, scope, title, paused, scene }
    liveStatus: { connected: false, port: 4194, active_scopes: [], dormant_scopes: [] },
    archivesList: [],
    selectedPreset: "basin-net-stub",
    selectedComponent: null,
    viewMode: "3d",
    activeTab: "detail",
    selection: { type: "container", idx: 7 },
    playing: false,
    playRate: 86400,
    busy: false,
    traces: new Map(), // jobId -> [{t_s, volumes: [...], flows: [...]}]
    lastMilestoneSig: "",
    renderedSelectionKey: "",
    selCardRefs: [],
    selSubnoteRefs: null,
    selDoorCtrlRefs: null,
    selContCtrlRefs: null,
    ledgerCardRefs: [],
    ledgerFootRefs: null
  };

  let view3d = null;
  let view2d = null;
  let toastTimer = null;
  let playLoopActive = false;
  let playStepPromise = null;
  let observeTimer = null;
  let observeFetching = false;

  function stopObservePolling() {
    if (observeTimer) {
      clearInterval(observeTimer);
      observeTimer = null;
    }
  }

  async function refreshObserveCatalog() {
    try {
      const [ls, ar] = await Promise.all([
        apiGet("/observe/live/status").catch(() => ({ connected: false, port: 4194, active_scopes: [], dormant_scopes: [] })),
        apiGet("/observe/archives").catch(() => ({ archives: [] }))
      ]);
      state.liveStatus = ls || { connected: false, port: 4194, active_scopes: [], dormant_scopes: [] };
      state.archivesList = (ar && Array.isArray(ar.archives)) ? ar.archives : [];
      renderHeader(activeScene());
    } catch (_err) {
      // 探测失败不打断离线实验
    }
  }

  async function fetchLiveObserveFrame(firstLoad) {
    if (!state.observe || state.observe.mode !== "live" || state.observe.paused || observeFetching) return;
    observeFetching = true;
    try {
      const qs = new URLSearchParams();
      if (state.observe.port) qs.set("port", String(state.observe.port));
      if (state.observe.scope) qs.set("scope", state.observe.scope);
      const sc = await apiGet("/observe/live/scene?" + qs.toString());
      if (!state.observe || state.observe.mode !== "live") return;
      state.observe.scene = sc;
      if (sc && sc.preset && sc.preset.id) state.selectedPreset = sc.preset.id;
      if (firstLoad) {
        ensureValidSelection(sc);
        renderAll();
      } else {
        view3d.updateScene(sc);
        view2d.updateScene(sc);
        renderLiveValues(sc);
        updateObserveBanner(sc);
      }
    } catch (err) {
      if (firstLoad) showError(err.message);
    } finally {
      observeFetching = false;
    }
  }

  async function enterLiveObserve(port, scope, title) {
    await stopPlaybackAndSettle();
    stopObservePolling();
    closeAllMenus();
    state.previewSeq = null;
    state.previewScene = null;
    state.observe = { mode: "live", port: port || 4194, scope: scope || "", title: title || "实时模拟", paused: false, scene: null };
    setBusy(true, "正在连接本机只读实况口…");
    try {
      await fetchLiveObserveFrame(true);
      observeTimer = setInterval(() => fetchLiveObserveFrame(false), 500);
    } finally {
      setBusy(false);
    }
  }

  async function enterArchiveObserve(worldSlug, scopeKey, title) {
    await stopPlaybackAndSettle();
    stopObservePolling();
    closeAllMenus();
    state.previewSeq = null;
    state.previewScene = null;
    setBusy(true, "正在只读打开世界存档…");
    try {
      const qs = new URLSearchParams({ world: worldSlug, scope: scopeKey });
      const sc = await apiGet("/observe/archive/scene?" + qs.toString());
      state.observe = { mode: "archive", world: worldSlug, scope: scopeKey, title: title || scopeKey, paused: true, scene: sc };
      if (sc && sc.preset && sc.preset.id) state.selectedPreset = sc.preset.id;
      ensureValidSelection(sc);
      renderAll();
    } catch (err) {
      showError(err.message);
    } finally {
      setBusy(false);
    }
  }

  function exitObserveMode() {
    stopObservePolling();
    state.observe = null;
    if (state.liveScene && state.liveScene.preset) {
      state.selectedPreset = state.liveScene.preset.id;
    }
    renderAll();
  }

  async function captureObserveToExperiment() {
    if (!state.observe) return;
    const obs = state.observe;
    setBusy(true, "正在抓取现场为独立实验…");
    try {
      const payload = obs.mode === "live"
        ? { kind: "live", port: obs.port || 4194, scope: obs.scope || "" }
        : { kind: "archive", world: obs.world, scope: obs.scope };
      const res = await fetch("/api/observe/capture", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload)
      });
      const data = await res.json();
      if (!res.ok) throw new Error(data.error || `抓取失败 (${res.status})`);
      stopObservePolling();
      state.observe = null;
      await waitJobSettled(data, "正在装载抓取的现场副本…");
    } catch (err) {
      setBusy(false);
      showError(err.message);
    }
  }

  function updateObserveBanner(sc) {
    const ob = el("observeBanner");
    const txt = el("observeBannerText");
    const pBtn = el("btnObservePause");
    if (!ob) return;
    if (!state.observe) {
      ob.classList.add("is-hidden");
      return;
    }
    ob.classList.remove("is-hidden");
    const isLive = state.observe.mode === "live";
    ob.classList.toggle("is-live", isLive);
    pBtn.classList.toggle("is-hidden", !isLive);
    setTextIfChanged(pBtn, state.observe.paused ? "▶ 继续刷新" : "⏸ 暂停画面");
    const obsMeta = sc && sc.observation ? sc.observation : null;
    const clockText = sc ? fmtSimClock(sc.elapsed_s, true) : "连接中";
    if (isLive) {
      const tag = obsMeta && obsMeta.dormant_clean ? "休眠零算力" : "只读实时";
      setTextIfChanged(txt, `● ${tag} · ${state.observe.title} · ${clockText}${state.observe.paused ? " (画面已暂停)" : ""}`);
    } else {
      const tag = obsMeta && obsMeta.dormant_clean ? "休眠洁净" : "快照只读";
      const rev = obsMeta && obsMeta.archive_revision ? ` rev ${obsMeta.archive_revision}` : "";
      setTextIfChanged(txt, `存档${tag} · ${state.observe.title}${rev} · ${clockText}`);
    }
  }

  function activeScene() {
    if (state.observe && state.observe.scene) return state.observe.scene;
    return state.previewSeq !== null && state.previewScene ? state.previewScene : state.liveScene;
  }

  function hasMultiComponentBar(sc) {
    return Boolean(
      sc &&
      Array.isArray(sc.components) &&
      sc.components.length > 1 &&
      Array.isArray(sc.containers) &&
      sc.containers.length > 24
    );
  }

  function hasPresetStubRoles(sc) {
    if (!sc || !sc.preset || !sc.preset.roles) return false;
    const rl = sc.preset.roles;
    return Boolean(
      rl.main_boundary_door >= 0 ||
      rl.bypass_door >= 0 ||
      rl.tributary_door >= 0 ||
      rl.inter_island_door >= 0 ||
      rl.cliff_door >= 0 ||
      rl.has_pump_loop ||
      rl.has_bucket_ops
    );
  }

  function isWritable() {
    if (state.observe) return false;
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

  function updatePlayButtonVisuals() {
    const btnPlay = el("btnPlay");
    const btnPause = el("btnPause");
    if (btnPlay) {
      setTextIfChanged(btnPlay, state.playing ? "⏸ 播放中" : "▶ 播放");
      btnPlay.disabled = !isWritable() || state.playing;
    }
    if (btnPause) {
      btnPause.disabled = !state.playing;
    }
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

  function defaultSelectionForScene(sc, compFilter) {
    if (!sc || !Array.isArray(sc.containers) || sc.containers.length === 0) {
      return { type: "container", idx: 0 };
    }
    if (hasPresetStubRoles(sc) && (compFilter === null || compFilter === undefined)) {
      const rl = sc.preset.roles;
      const defIdx = (rl.lowland_container >= 0 && sc.containers[rl.lowland_container] && sc.containers[rl.lowland_container].threshold_active)
        ? rl.lowland_container
        : (rl.reservoir_container >= 0 ? rl.reservoir_container : 0);
      return { type: "container", idx: defIdx };
    }
    const pool = (compFilter !== null && compFilter !== undefined)
      ? sc.containers.filter((c) => c.component_id === compFilter)
      : sc.containers;
    const list = pool.length > 0 ? pool : sc.containers;
    const wokenDry = list.find((c) => c.wakes_from_dry && c.threshold_active);
    if (wokenDry) return { type: "container", idx: wokenDry.idx };
    let best = list[0];
    for (const c of list) {
      if (!c.dormant && (best.dormant || c.capacity_m3 > best.capacity_m3)) {
        best = c;
      }
    }
    return { type: "container", idx: best.idx };
  }

  function ensureValidSelection(sc) {
    if (!sc) return;
    const cf = hasMultiComponentBar(sc) ? state.selectedComponent : null;
    if (state.selection.type === "container") {
      const c = sc.containers[state.selection.idx];
      if (!c || (cf !== null && c.component_id !== cf)) {
        state.selection = defaultSelectionForScene(sc, cf);
      }
    } else if (state.selection.type === "door") {
      const d = sc.doors[state.selection.idx];
      if (!d || (cf !== null && d.component_id !== cf)) {
        state.selection = defaultSelectionForScene(sc, cf);
      }
    }
  }

  async function stopPlaybackAndSettle() {
    stopPlayback();
    if (playStepPromise) {
      try {
        await playStepPromise;
      } catch (_) {
        // 已由播放步内部捕获提示
      }
    }
  }

  async function openJob(jobId) {
    await stopPlaybackAndSettle();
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
      state.renderedSelectionKey = "";
      state.lastMilestoneSig = "";
      if (job.grid_seq) {
        const sc = await apiGet("/jobs/" + job.id + "/map");
        state.liveScene = sc;
        if (!hasMultiComponentBar(sc)) {
          state.selectedComponent = null;
        } else if (state.selectedComponent !== null &&
            !sc.components.some((c) => c.component_id === state.selectedComponent)) {
          state.selectedComponent = null;
        }
        recordTraceSample(job.id, sc);
        state.selection = defaultSelectionForScene(sc, state.selectedComponent);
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
    await stopPlaybackAndSettle();
    stopObservePolling();
    state.observe = null;
    closeAllMenus();
    state.renderedSelectionKey = "";
    state.lastMilestoneSig = "";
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
    await stopPlaybackAndSettle();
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
    await stopPlaybackAndSettle();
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

  // -------------------------------------------------------------------------
  // 零闪烁连续播放专用通道（不触发 setBusy / #taskBusyChip / 按钮禁用闪烁 / 结构重建）
  // -------------------------------------------------------------------------
  function startPlayback() {
    if (!isWritable() || state.playing) return;
    state.playing = true;
    updatePlayButtonVisuals();
    if (!playLoopActive) {
      playLoopActive = true;
      playbackStepLoop();
    }
  }

  function stopPlayback() {
    if (!state.playing) {
      updatePlayButtonVisuals();
      return;
    }
    state.playing = false;
    updatePlayButtonVisuals();
  }

  async function advancePlaybackStep(dt) {
    if (!state.currentJob) return null;
    let cur = await apiPost({
      id: state.currentJob.id,
      rev: state.currentJob.rev,
      action: "advance",
      value: dt
    });
    while (cur.status === "running") {
      await new Promise((r) => setTimeout(r, 35));
      cur = await apiGet("/jobs/" + cur.id);
    }
    state.currentJob = cur;
    if (cur.status === "failed") {
      if (cur.error) showError(cur.error);
      return null;
    }
    if (cur.grid_seq) {
      const sc = await apiGet("/jobs/" + cur.id + "/map");
      state.liveScene = sc;
      recordTraceSample(cur.id, sc);
      ensureValidSelection(sc);
      renderLiveValues(sc);
    }
    return cur;
  }

  async function playbackStepLoop() {
    let advancedAny = false;
    try {
      while (state.playing) {
        if (!state.currentJob || state.currentJob.readonly || state.previewSeq !== null || state.busy) {
          state.playing = false;
          break;
        }
        const sc = activeScene();
        const horizon = (sc && sc.preset && sc.preset.horizon_s > 0) ? sc.preset.horizon_s : SEC_YEAR * 10;
        if (sc && sc.elapsed_s >= horizon - 0.5) {
          state.playing = false;
          break;
        }
        const rem = Math.max(1.0, horizon - (sc ? sc.elapsed_s : 0));
        const dt = Math.max(1.0, Math.min(rem, state.playRate * 0.25));
        let res = null;
        try {
          playStepPromise = advancePlaybackStep(dt);
          res = await playStepPromise;
          if (res) advancedAny = true;
        } catch (err) {
          showError(err.message);
          state.playing = false;
          break;
        } finally {
          playStepPromise = null;
        }
        if (!res || res.status === "failed") {
          state.playing = false;
          break;
        }
        if (!state.playing) break;
        await new Promise((r) => setTimeout(r, 95));
      }
    } finally {
      playLoopActive = false;
      state.playing = false;
      updatePlayButtonVisuals();
      if (advancedAny && !state.busy) {
        try {
          state.jobs = await apiGet("/jobs");
          renderQuickJobList();
          renderHistoryPane();
        } catch (_) {
          // 忽略停止后列表后台刷新失败
        }
      }
    }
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
    state.renderedSelectionKey = "";
    view3d.setSelection(target);
    view2d.setSelection(target);
    const sc = activeScene();
    if (sc && !hasPresetStubRoles(sc)) {
      renderQuickBoundaryBar(sc);
    }
    renderSelectedPanel(sc);
  }

  function closeAllMenus() {
    document.querySelectorAll(".dropdown-menu").forEach((m) => m.classList.add("is-hidden"));
  }

  function resolveComponentParam(sc, rawParam) {
    if (!hasMultiComponentBar(sc) || rawParam === null || rawParam === undefined || rawParam === "" || rawParam === "all") {
      return null;
    }
    const parsed = Number(rawParam);
    if (!Number.isInteger(parsed) || parsed < 0) return null;
    if (sc.components.some((c) => c.component_id === parsed)) {
      return parsed;
    }
    if (parsed < sc.components.length) {
      return sc.components[parsed].component_id;
    }
    return null;
  }

  function applyComponentFilter(compId, instantCam) {
    const sc = activeScene();
    const next = resolveComponentParam(sc, compId);
    state.selectedComponent = next;
    view3d.setComponentFilter(next, Boolean(instantCam));
    view2d.setComponentFilter(next);
    if (sc) {
      ensureValidSelection(sc);
      state.renderedSelectionKey = "";
      view3d.setSelection(state.selection);
      view2d.setSelection(state.selection);
    }
    renderComponentBar(sc);
    renderCameraBar();
    if (sc && !hasPresetStubRoles(sc)) {
      renderQuickBoundaryBar(sc);
    }
    renderSelectedPanel(sc);
  }

  // -------------------------------------------------------------------------
  // 结构化全量渲染 renderAll() vs 播放期原地数值更新 renderLiveValues(sc)
  // -------------------------------------------------------------------------
  function renderAll() {
    const sc = activeScene();
    if (!hasMultiComponentBar(sc)) {
      state.selectedComponent = null;
    } else if (state.selectedComponent !== null &&
        !sc.components.some((c) => c.component_id === state.selectedComponent)) {
      state.selectedComponent = null;
    }

    view3d.setComponentFilter(state.selectedComponent, true);
    view2d.setComponentFilter(state.selectedComponent);
    view3d.setScene(sc);
    view3d.setSelection(state.selection);
    view2d.setScene(sc);
    view2d.setSelection(state.selection);

    state.renderedSelectionKey = "";
    state.lastMilestoneSig = "";

    renderHeader(sc);
    renderComponentBar(sc);
    renderCameraBar();
    renderQuickBoundaryBar(sc);
    renderSelectedPanel(sc);
    renderLedgerPanel(sc);
    renderCompareMiniCard(sc);
    renderQuickJobList();
    renderComparePane();
    renderHistoryPane();
    renderLiveValues(sc);
    updateControlStates();
  }

  function renderLiveValues(sc) {
    if (!sc) return;
    view3d.updateScene(sc);
    view2d.updateScene(sc);

    updateHydroStatusChip(sc);
    renderFluxBar(sc);
    updateClockAndMilestones(sc, false);
    updateSelectedPanelLive(sc);
    updateLedgerPanelLive(sc);
    if (state.currentJob) {
      setTextIfChanged(el("revBadge"), `rev ${state.currentJob.rev}`);
    }
  }

  function renderHeader(sc) {
    const sources = (state.schema && state.schema.sources) || {};
    const curSrc = sources[state.selectedPreset];
    if (state.observe) {
      const modeTag = state.observe.mode === "live" ? "实时观察" : "存档观察";
      setTextIfChanged(el("curPresetTitle"), `${modeTag} · ${state.observe.title}`);
    } else {
      setTextIfChanged(el("curPresetTitle"), curSrc ? curSrc.title : (sc ? sc.preset.title : state.selectedPreset));
    }

    const pMenu = el("presetMenu");
    clearEl(pMenu);

    // 真实世界观察（只读）分组
    pMenu.appendChild(makeEl("div", "menu-section-label", "真实世界观察（只读 · 不改原世界）"));
    const ls = state.liveStatus || { connected: false, port: 4194, active_scopes: [], dormant_scopes: [] };
    if (ls.connected && Array.isArray(ls.active_scopes) && ls.active_scopes.length > 0) {
      for (const s of ls.active_scopes) {
        const isCur = Boolean(state.observe && state.observe.mode === "live" && state.observe.scope === s.scope_id);
        const item = makeEl("button", "menu-item observe-item" + (isCur ? " active" : ""));
        item.type = "button";
        item.appendChild(makeEl("b", "", `● 实时监控：${s.title || s.scope_id}`));
        item.appendChild(makeEl("small", "", `127.0.0.1:${ls.port} · ${s.scope_id} · ${fmtSimClock(s.t_s || 0, true)}`));
        item.addEventListener("click", () => enterLiveObserve(ls.port, s.scope_id, s.title || s.scope_id));
        pMenu.appendChild(item);
      }
      for (const s of (ls.dormant_scopes || [])) {
        const item = makeEl("button", "menu-item observe-item");
        item.type = "button";
        item.appendChild(makeEl("b", "", `○ 休眠作用域：${s.title || s.scope_id}`));
        item.appendChild(makeEl("small", "", `零算力休眠 · 查看不会唤醒（${s.scope_id}）`));
        item.addEventListener("click", () => enterLiveObserve(ls.port, s.scope_id, s.title || s.scope_id));
        pMenu.appendChild(item);
      }
    } else {
      const offItem = makeEl("button", "menu-item is-offline");
      offItem.type = "button";
      offItem.appendChild(makeEl("b", "", "○ 实时监控：未检测到运行中进程"));
      offItem.appendChild(makeEl("small", "", `默认探测 127.0.0.1:${ls.port || 4194}（打开本菜单自动重探）`));
      offItem.addEventListener("click", async () => {
        await refreshObserveCatalog();
        if (state.liveStatus && state.liveStatus.connected && state.liveStatus.active_scopes.length > 0) {
          const first = state.liveStatus.active_scopes[0];
          enterLiveObserve(state.liveStatus.port, first.scope_id, first.title || first.scope_id);
        } else {
          showError(`未在 127.0.0.1:${ls.port || 4194} 检测到运行中的实时观察服务`);
        }
      });
      pMenu.appendChild(offItem);
    }

    if (Array.isArray(state.archivesList) && state.archivesList.length > 0) {
      for (const arc of state.archivesList) {
        for (const rec of (arc.records || [])) {
          const isDorm = rec.disposition === "dormant_clean";
          const isCur = Boolean(state.observe && state.observe.mode === "archive" &&
            state.observe.world === arc.slug && state.observe.scope === rec.scope_key);
          const item = makeEl("button", "menu-item observe-item" + (isCur ? " active" : ""));
          item.type = "button";
          item.appendChild(makeEl("b", "", `存档：${arc.display_name} · ${rec.scope_key}`));
          item.appendChild(makeEl("small", "", `rev ${arc.revision} · ${isDorm ? "休眠洁净" : "权威快照"} · ${Math.round((rec.settled_at_us || 0) / 1e6)}s`));
          item.addEventListener("click", () => enterArchiveObserve(arc.slug, rec.scope_key, `${arc.display_name} / ${rec.scope_key}`));
          pMenu.appendChild(item);
        }
      }
    }

    pMenu.appendChild(makeEl("div", "menu-divider"));
    pMenu.appendChild(makeEl("div", "menu-section-label", "独立离线实验预设（可写副本）"));

    for (const [key, info] of Object.entries(sources)) {
      const item = makeEl("button", "menu-item" + (!state.observe && key === state.selectedPreset ? " active" : ""));
      item.type = "button";
      item.appendChild(makeEl("b", "", info.title));
      item.appendChild(makeEl("small", "", info.summary));
      item.addEventListener("click", () => {
        state.selectedPreset = key;
        createNewExperiment(key, "edit");
      });
      pMenu.appendChild(item);
    }

    updateObserveBanner(sc);

    const hb = el("historyBanner");
    const backBtn = el("btnBackLive");
    if (state.observe) {
      hb.classList.add("is-hidden");
    } else if (state.previewSeq !== null && sc) {
      hb.classList.remove("is-hidden");
      backBtn.classList.remove("is-hidden");
      setTextIfChanged(el("historyBannerText"), `历史快照 #${state.previewSeq} 预览中（${fmtSimClock(sc.elapsed_s, true)}）`);
    } else if (state.currentJob && state.currentJob.readonly) {
      hb.classList.remove("is-hidden");
      backBtn.classList.add("is-hidden");
      setTextIfChanged(el("historyBannerText"), "只读记录 · 点「重跑副本」可新建可编辑副本");
    } else {
      hb.classList.add("is-hidden");
    }

    updateHydroStatusChip(sc);
  }

  function updateHydroStatusChip(sc) {
    const chip = el("hydroStatusChip");
    const txt = el("hydroStatusText");
    if (!sc) {
      setClassIfChanged(chip, "alarm-chip ok");
      setTextIfChanged(txt, "等待加载实验…");
      return;
    }

    const breachedStub = sc.doors.some((d) => d.has_stub && (d.breached || d.eroding));
    const wokenDry = sc.containers.filter((c) => c.wakes_from_dry && c.threshold_active);

    if (breachedStub) {
      setClassIfChanged(chip, "alarm-chip");
      setTextIfChanged(txt, "边界突发失稳（测试桩）");
    } else if (wokenDry.length > 0) {
      setClassIfChanged(chip, "alarm-chip amber");
      setTextIfChanged(txt, `${wokenDry[0].name} 已入水唤醒 (${wokenDry.length}处)`);
    } else if (sc.preset && sc.preset.id === "pump-loop") {
      setClassIfChanged(chip, "alarm-chip ok");
      const ratio = sc.ledger.initial_energy_mj > 0
        ? Math.round((sc.ledger.potential_energy_mj / sc.ledger.initial_energy_mj) * 100) : 100;
      setTextIfChanged(txt, `势能单调耗散 (${ratio}%) · 零永动机`);
    } else if (Array.isArray(sc.components) && sc.components.length > 1) {
      setClassIfChanged(chip, "alarm-chip ok");
      setTextIfChanged(txt, `${sc.components.length} 连通分组 · 运行平稳 · 守恒正常`);
    } else {
      setClassIfChanged(chip, "alarm-chip ok");
      setTextIfChanged(txt, "水网运行平稳 · 质量守恒正常");
    }
  }

  function renderComponentBar(sc) {
    const bar = el("componentBar");
    if (!bar) return;
    clearEl(bar);
    if (!hasMultiComponentBar(sc)) {
      bar.classList.add("is-hidden");
      return;
    }
    bar.classList.remove("is-hidden");

    bar.appendChild(makeEl("span", "component-prefix", "连通分组"));

    const addPill = (label, cid) => {
      const active = state.selectedComponent === cid;
      const btn = makeEl("button", "mini " + (active ? "soft-water" : "ghost"), label);
      btn.type = "button";
      btn.addEventListener("click", () => applyComponentFilter(cid, false));
      bar.appendChild(btn);
    };

    addPill("全部分组", null);
    const quickCount = Math.min(3, sc.components.length);
    for (let i = 0; i < quickCount; i++) {
      const comp = sc.components[i];
      addPill(comp.label, comp.component_id);
    }

    const sel = makeEl("select", "component-select");
    sel.setAttribute("aria-label", "选择连通分组");
    const optAll = document.createElement("option");
    optAll.value = "all";
    optAll.textContent = `全部 ${sc.components.length} 分组 (${sc.containers.length}容器)`;
    if (state.selectedComponent === null) optAll.selected = true;
    sel.appendChild(optAll);

    for (const comp of sc.components) {
      const opt = document.createElement("option");
      opt.value = String(comp.component_id);
      opt.textContent = `${comp.label} (${comp.container_count}容器 · ${Math.round(comp.min_elev_m)}~${Math.round(comp.max_elev_m)}m)`;
      if (state.selectedComponent === comp.component_id) opt.selected = true;
      sel.appendChild(opt);
    }
    sel.addEventListener("change", () => {
      applyComponentFilter(sel.value === "all" ? null : Number(sel.value), false);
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

  function renderFluxBar(sc) {
    const tag = el("fluxReadout");
    if (!sc || !sc.flux) return;
    const f = sc.flux;
    const mode = f.mode;
    const inMain = Number(f.surface_in_mm_hr || 0);
    const inZone1 = Number(f.zone1_surface_in_mm_hr || inMain);
    const lossDay = Number(f.surface_loss_mm_day || 0);
    const isHigh = mode === "high_flux_24h" || inMain >= 14.0;
    const isDry = !isHigh && (mode === "dry_loss_30d" || (inMain < 0.08 && lossDay >= 7.5));

    setClassIfChanged(tag, "flux-tag" + (isHigh ? " high" : (isDry ? " dry" : "")));
    if (isHigh) {
      setTextIfChanged(tag, `高面注入 ${inMain.toFixed(1)} mm/h · 面散失 ${lossDay.toFixed(1)} mm/d`);
    } else if (isDry) {
      setTextIfChanged(tag, `面注入 0.0 mm/h · 高面散失 ${lossDay.toFixed(1)} mm/d`);
    } else if (Math.abs(inZone1 - inMain) > 0.25) {
      setTextIfChanged(tag, `面注入 主${inMain.toFixed(1)} / 副${inZone1.toFixed(1)} mm/h · 面散失 ${lossDay.toFixed(1)} mm/d`);
    } else {
      setTextIfChanged(tag, `面注入 ${inMain.toFixed(1)} mm/h · 面散失 ${lossDay.toFixed(1)} mm/d`);
    }

    setClassIfChanged(el("btnFluxHigh"), "mini " + (mode === "high_flux_24h" ? "soft-water" : "ghost"));
    setClassIfChanged(el("btnFluxDry"), "mini " + (mode === "dry_loss_30d" ? "soft-amber" : "ghost"));
    setClassIfChanged(el("btnFluxSource"), "mini " + (mode === "source_series" ? "soft-water" : "ghost"));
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

    if (!hasPresetStubRoles(sc)) {
      // 纯通用水网边界快捷操作（无特定合成测试桩角色时自动启用）
      const dryWakeList = sc.containers.filter((c) => c.wakes_from_dry);
      if (dryWakeList.length > 0) {
        addBtn("ghost", "定位休眠容器", () => {
          const inComp = state.selectedComponent !== null
            ? dryWakeList.filter((c) => c.component_id === state.selectedComponent)
            : dryWakeList;
          const pool = inComp.length > 0 ? inComp : dryWakeList;
          // 优先挑选入口边界有 >=1m 下调余量且上游水位紧邻门槛（点击「门槛 -1m」即可进水唤醒）的大容积休眠容器
          const pickBestDormant = (candidates) => {
            const scored = [];
            for (const c of candidates) {
              const inlet = sc.doors.find((d) => d.b === c.idx || (d.two_way && d.a === c.idx));
              if (!inlet) {
                scored.push({ c, door: null, tier: c.dormant ? 2 : 0, cap: c.capacity_m3 || 0 });
                continue;
              }
              const otherIdx = inlet.b === c.idx ? inlet.a : inlet.b;
              const src = sc.containers[otherIdx];
              const room = inlet.default_sill_m - inlet.min_sill_m;
              const fb = src ? (inlet.sill_m - src.head_m) : 99;
              let tier = c.dormant ? 1 : 0;
              if (c.dormant && room >= 0.95 && fb <= 0.95) tier = 4;
              else if (c.dormant && room >= 0.95) tier = 3;
              scored.push({ c, door: inlet, tier, cap: c.capacity_m3 || 0 });
            }
            scored.sort((a, b) => (b.tier - a.tier) || (b.cap - a.cap));
            return scored[0] || { c: candidates[0], door: null };
          };
          const picked = pickBestDormant(pool);
          const chosen = picked.c;
          if (state.selectedComponent !== null && chosen.component_id !== state.selectedComponent) {
            applyComponentFilter(chosen.component_id, false);
          }
          const inletDoor = picked.door;
          if (inletDoor) {
            selectTarget({ type: "door", idx: inletDoor.idx });
          } else {
            selectTarget({ type: "container", idx: chosen.idx });
          }
          if (state.viewMode === "3d") {
            view3d.focusSelected(false);
            renderCameraBar();
          } else if (typeof view2d.focusSelected === "function") {
            view2d.focusSelected();
          }
        }, true);
      }

      if (state.selection.type === "door" && sc.doors[state.selection.idx]) {
        const d = sc.doors[state.selection.idx];
        const loSill = Number(Math.max(d.min_sill_m, d.sill_m - 1.0).toFixed(4));
        const hiSill = Number(Math.min(5000.0, d.sill_m + 1.0).toFixed(4));
        const changed = Math.abs(d.sill_m - d.default_sill_m) > 1e-3;

        const btnDown = addBtn("soft-water", "门槛 -1m", () => {
          runAction("set_door_sill", { door_idx: d.idx, sill_m: loSill }, "下调边界门槛…");
        });
        if (d.sill_m <= d.min_sill_m + 1e-4) {
          btnDown.disabled = true;
          btnDown.dataset.forceDisabled = "1";
        }

        addBtn("ghost", "门槛 +1m", () => {
          runAction("set_door_sill", { door_idx: d.idx, sill_m: hiSill }, "上调边界门槛…");
        });

        const btnRestore = addBtn(changed ? "soft-amber" : "ghost", "恢复默认门槛", () => {
          runAction("set_door_sill", { door_idx: d.idx, sill_m: d.default_sill_m }, "恢复默认门槛…");
        });
        if (!changed) {
          btnRestore.disabled = true;
          btnRestore.dataset.forceDisabled = "1";
        }
      } else if (state.selection.type === "container" && sc.containers[state.selection.idx]) {
        const c = sc.containers[state.selection.idx];
        const adjDoor = sc.doors.find((d) => d.a === c.idx || d.b === c.idx);
        const btnAdj = addBtn("soft-water", "聚焦相邻边界", () => {
          if (!adjDoor) return;
          selectTarget({ type: "door", idx: adjDoor.idx });
          if (state.viewMode === "3d") {
            view3d.focusSelected(false);
            renderCameraBar();
          } else if (typeof view2d.focusSelected === "function") {
            view2d.focusSelected();
          }
        }, true);
        if (!adjDoor) {
          btnAdj.disabled = true;
          btnAdj.dataset.forceDisabled = "1";
        }
      }
    } else {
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

      // 5. 外部悬崖出口开关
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
    }

    // 7. 封闭移动容器 & 快捷注水下拉菜单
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

    let targetC = 0;
    if (state.selection.type === "container" && sc.containers[state.selection.idx]) {
      targetC = state.selection.idx;
    } else if (state.selection.type === "door" && sc.doors[state.selection.idx]) {
      const sd = sc.doors[state.selection.idx];
      targetC = (sd.b >= 0 && sc.containers[sd.b] && sc.containers[sd.b].wakes_from_dry) ? sd.b : sd.a;
    } else if (rl.reservoir_container >= 0) {
      targetC = rl.reservoir_container;
    }
    const targetName = sc.containers[targetC] ? sc.containers[targetC].name : "选中容器";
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

  function updateClockAndMilestones(sc, forceRebuild) {
    if (!sc) return;
    setTextIfChanged(el("simClock"), fmtSimClock(sc.elapsed_s, false));
    setTextIfChanged(el("btnSpeedMenu"), `倍速 ${SPEED_LABELS[state.playRate] || "1天/秒"} ▾`);

    const horizonBtn = el("btnRunHorizon");
    if (sc.preset.id === "pump-loop" && sc.elapsed_s < 24 * SEC_HOUR - 1) {
      setTextIfChanged(horizonBtn, "跑完 24 小时");
    } else {
      setTextIfChanged(horizonBtn, "跑完 10 年");
    }
    const yearBtn = document.querySelector('[data-advance="31536000"]');
    if (yearBtn) {
      const yd = (sc.preset && sc.preset.calendar_year_days > 0) ? sc.preset.calendar_year_days : 365;
      setTextIfChanged(yearBtn, yd !== 365 ? `+1年(${yd}天)` : "+1年");
    }

    const jobEvents = (state.currentJob && state.currentJob.events) || [];
    let snapCount = 0;
    for (const ev of jobEvents) {
      if (ev.sha256) snapCount++;
    }
    const simEvents = sc.events || [];
    const lastEv = simEvents.length > 0 ? simEvents[simEvents.length - 1] : null;
    const sig = `${simEvents.length}:${snapCount}:${lastEv ? `${lastEv.idx}@${lastEv.t_s}` : "none"}:${state.previewSeq === null ? "live" : state.previewSeq}`;
    if (!forceRebuild && sig === state.lastMilestoneSig) {
      return;
    }
    state.lastMilestoneSig = sig;

    const strip = el("milestoneStrip");
    clearEl(strip);

    const items = [];
    for (const ev of jobEvents) {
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

    for (const ev of simEvents) {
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
          view3d.focusSelected(false);
          renderCameraBar();
          switchTab("detail");
        }
      });
      strip.appendChild(btn);
    });
  }

  function ensureMetricCardSlots(parent, refsArr, count) {
    if (refsArr.length === count && refsArr.every((r) => r.wrap.parentNode === parent)) {
      return refsArr;
    }
    clearEl(parent);
    refsArr.length = 0;
    for (let i = 0; i < count; i++) {
      const wrap = makeEl("div", "m");
      const label = makeEl("span", "", "");
      const b = makeEl("b", "");
      const valNode = document.createTextNode("");
      const unitEl = makeEl("small", "is-hidden", "");
      b.appendChild(valNode);
      b.appendChild(unitEl);
      wrap.appendChild(label);
      wrap.appendChild(b);
      parent.appendChild(wrap);
      refsArr.push({ wrap, label, b, valNode, unitEl });
    }
    return refsArr;
  }

  function setMetricSlot(ref, labelText, mainText, unitText, valClass) {
    if (!ref) return;
    setTextIfChanged(ref.label, labelText);
    setClassIfChanged(ref.b, valClass || "");
    const nextMain = String(mainText);
    if (ref.valNode.nodeValue !== nextMain) ref.valNode.nodeValue = nextMain;
    const u = unitText || "";
    setTextIfChanged(ref.unitEl, u);
    ref.unitEl.classList.toggle("is-hidden", !u);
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

  function renderSelectedPanel(sc) {
    if (!sc) return;
    const writable = isWritable();
    const selMetrics = el("selMetrics");
    const inlineCtrl = el("inlineControls");
    ensureMetricCardSlots(selMetrics, state.selCardRefs, 4);
    clearEl(inlineCtrl);
    state.selSubnoteRefs = null;
    state.selDoorCtrlRefs = null;
    state.selContCtrlRefs = null;

    if (state.selection.type === "door" && sc.doors[state.selection.idx]) {
      const d = sc.doors[state.selection.idx];
      state.renderedSelectionKey = `door:${d.idx}`;

      const rowSill = makeEl("div", "ctrl-row");
      const lblSill = makeEl("label", "", `门槛 (≥${d.min_sill_m.toFixed(1)}m)`);
      rowSill.appendChild(lblSill);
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
        const curD = activeScene() && activeScene().doors[d.idx] ? activeScene().doors[d.idx] : d;
        const nextK = curD.conductance > 1e-4 ? 0.0 : Math.max(1.0, curD.default_conductance || 12.0);
        runAction("set_door_conductance", { door_idx: d.idx, conductance: nextK }, "开关通道…");
      });
      rowK.appendChild(inpK);
      rowK.appendChild(btnK);
      rowK.appendChild(btnToggleK);
      inlineCtrl.appendChild(rowK);

      let btnStub = null;
      if (d.has_stub) {
        const stubRow = makeEl("div", "ctx-actions");
        const isRigid = d.stub_mode === "rigid";
        btnStub = makeEl("button", isRigid ? "soft-amber" : "danger",
          isRigid ? "启用外部冲刷测试桩并重置门槛" : "切换为刚性边界并恢复门槛");
        btnStub.type = "button";
        btnStub.disabled = !writable;
        btnStub.addEventListener("click", () => {
          const curD = activeScene() && activeScene().doors[d.idx] ? activeScene().doors[d.idx] : d;
          const curRigid = curD.stub_mode === "rigid";
          runAction("set_boundary_stub", {
            door_idx: d.idx,
            mode: curRigid ? "erodible" : "rigid"
          }, "切换外部边界响应桩…");
        });
        stubRow.appendChild(btnStub);
        inlineCtrl.appendChild(stubRow);
      }
      state.selDoorCtrlRefs = { inpSill, inpK, btnToggleK, btnStub, lastSill: d.sill_m, lastK: d.conductance };
    } else {
      const idx = clampIdx(state.selection.idx, sc.containers.length);
      const c = sc.containers[idx];
      const retiredCount = sc.containers.reduce((acc, x) => acc + (x.retired ? 1 : 0), 0);
      state.renderedSelectionKey = `container:${c.idx}:${sc.containers.length}:${sc.doors.length}:${retiredCount}`;

      const subNote = makeEl("div", "detail-subnote");
      const sinkSpan = makeEl("span", "", `去向：${c.sink_desc}`);
      const elevSpan = makeEl("span", "", `标高 ${c.bed_m.toFixed(1)}~${c.top_head_m.toFixed(1)}m`);
      subNote.appendChild(sinkSpan);
      subNote.appendChild(elevSpan);
      inlineCtrl.appendChild(subNote);
      state.selSubnoteRefs = { sinkSpan, elevSpan };

      const psVal = Number(c.point_source_m3s || 0);
      const rowPs = makeEl("div", "ctrl-row");
      const lblPs = makeEl("label", "", "持续源汇");
      rowPs.appendChild(lblPs);
      const inpPs = document.createElement("input");
      inpPs.type = "number";
      inpPs.step = "1";
      inpPs.id = "inpPointSource";
      inpPs.placeholder = "±m³/s";
      inpPs.title = "正值持续注入，负值持续抽取，单位 m³/s";
      inpPs.value = psVal.toFixed(2);
      inpPs.disabled = !writable;
      const btnSetPs = makeEl("button", "mini soft-water", "设源汇");
      btnSetPs.type = "button";
      btnSetPs.id = "btnSetPointSource";
      btnSetPs.disabled = !writable;
      btnSetPs.addEventListener("click", () => {
        const val = parseFloat(inpPs.value);
        if (!Number.isFinite(val) || Math.abs(val) > 1e5) {
          return showError("持续源汇须为 [-100000, +100000] m³/s 内的数值");
        }
        runAction("set_point_source", { container_idx: c.idx, rate_m3s: val }, "设置容器持续源汇…");
      });
      const btnClrPs = makeEl("button", "mini ghost", "清零");
      btnClrPs.type = "button";
      btnClrPs.id = "btnClearPointSource";
      btnClrPs.disabled = !writable || Math.abs(psVal) <= 1e-9;
      btnClrPs.addEventListener("click", () => {
        runAction("set_point_source", { container_idx: c.idx, rate_m3s: 0.0 }, "关闭容器持续源汇…");
      });
      rowPs.appendChild(inpPs);
      rowPs.appendChild(btnSetPs);
      rowPs.appendChild(btnClrPs);
      inlineCtrl.appendChild(rowPs);

      const psNote = makeEl("div", "detail-subnote");
      const psSpan = makeEl("span", "", "");
      const psUnitSpan = makeEl("span", "", "正注入 · 负抽取（空槽钳位 0）");
      psNote.appendChild(psSpan);
      psNote.appendChild(psUnitSpan);
      inlineCtrl.appendChild(psNote);
      state.selContCtrlRefs = { inpPs, btnSetPs, btnClrPs, psSpan, lastPs: psVal };

      const mutLabel = makeEl("div", "mut-section-label", "容器形状与拆分");
      inlineCtrl.appendChild(mutLabel);
      const mutGrid = makeEl("div", "mut-actions");
      const canMut = writable && !c.retired;
      const mutButtons = [];
      const addMutBtn = (cls, text, onClick) => {
        const b = makeEl("button", "mini " + cls, text);
        b.type = "button";
        b.disabled = !canMut;
        b.addEventListener("click", onClick);
        mutGrid.appendChild(b);
        mutButtons.push(b);
        return b;
      };
      addMutBtn("ghost", "底高 -1.5m", () => {
        runAction("reshape_container", { container_idx: c.idx, mode: "deepen", amount: 1.5 }, "下调容器底高…");
      });
      addMutBtn("ghost", "底高 +1.0m", () => {
        runAction("reshape_container", { container_idx: c.idx, mode: "fill_shallow", amount: 1.0 }, "抬高容器底高…");
      });
      addMutBtn("ghost", "容积 ×1.5", () => {
        runAction("reshape_container", { container_idx: c.idx, mode: "widen", amount: 1.5 }, "扩大容器容积…");
      });
      addMutBtn("soft-water", "一拆二", () => {
        runAction("split_container", { container_idx: c.idx, split_ratio: 0.5, sill_offset_m: 0.5, conductance: 8.0 }, "按水位守恒拆分容器…");
      });
      inlineCtrl.appendChild(mutGrid);

      const adjBox = makeEl("div", "mut-subbox");
      adjBox.appendChild(makeEl("div", "mut-section-label", "旁侧新建容器"));
      const adjRow1 = makeEl("div", "mut-grid-2");
      const selSec = document.createElement("select");
      selSec.title = "新容器的第二连接目标";
      const optDead = document.createElement("option");
      optDead.value = "-2";
      optDead.textContent = "仅连当前（盲端）";
      selSec.appendChild(optDead);
      const optOut = document.createElement("option");
      optOut.value = "-1";
      optOut.textContent = "连外部导出 OUT";
      selSec.appendChild(optOut);
      sc.containers.forEach((other) => {
        if (other.idx === c.idx || other.retired) return;
        const opt = document.createElement("option");
        opt.value = String(other.idx);
        opt.textContent = `连至 ${other.name}`;
        selSec.appendChild(opt);
      });
      const selMode = document.createElement("select");
      const optTw = document.createElement("option");
      optTw.value = "1";
      optTw.textContent = "双向 ↔";
      const optOw = document.createElement("option");
      optOw.value = "0";
      optOw.textContent = "单向 →";
      selMode.appendChild(optTw);
      selMode.appendChild(optOw);
      adjRow1.appendChild(selSec);
      adjRow1.appendChild(selMode);
      adjBox.appendChild(adjRow1);

      const adjRow2 = makeEl("div", "mut-grid-3");
      const mkField = (labelText, defVal, stepVal) => {
        const wrap = makeEl("label", "mut-field", labelText);
        const inp = document.createElement("input");
        inp.type = "number";
        inp.step = stepVal;
        inp.value = defVal;
        wrap.appendChild(inp);
        adjRow2.appendChild(wrap);
        return inp;
      };
      const inpBedOff = mkField("底高差 m", "-0.5", "0.5");
      const inpNewSill = mkField("门槛 m", Math.max(c.bed_m, Number((c.head_m - 0.3).toFixed(2))).toFixed(2), "0.5");
      const inpNewCond = mkField("开度", "12", "1");
      adjBox.appendChild(adjRow2);

      const btnAddAdj = makeEl("button", "mini soft-water", "旁侧新建容器");
      btnAddAdj.type = "button";
      btnAddAdj.disabled = !canMut;
      btnAddAdj.addEventListener("click", () => {
        const bedOff = Number(inpBedOff.value);
        const sillM = Number(inpNewSill.value);
        const cond = Number(inpNewCond.value);
        const secIdx = Number(selSec.value);
        const tw = selMode.value === "1";
        runAction("add_adjacent_container", {
          anchor_idx: c.idx,
          sill_m: Number.isFinite(sillM) ? sillM : c.bed_m,
          bed_offset_m: Number.isFinite(bedOff) ? bedOff : -0.5,
          conductance: Number.isFinite(cond) ? cond : 12.0,
          two_way: tw,
          second_target_idx: secIdx,
          second_conductance: Number.isFinite(cond) ? cond : 12.0,
          second_two_way: tw
        }, "在旁侧新建容器…");
      });
      adjBox.appendChild(btnAddAdj);
      inlineCtrl.appendChild(adjBox);

      const opBox = makeEl("div", "mut-subbox");
      opBox.appendChild(makeEl("div", "mut-section-label", "边界 / 合并 / 归档"));
      const selPeer = document.createElement("select");
      selPeer.title = "目标容器（用于新增边界、合并或归档残水去向）";
      const optNone = document.createElement("option");
      optNone.value = "-1";
      optNone.textContent = "目标：无（仅干归档 / OUT）";
      selPeer.appendChild(optNone);
      sc.containers.forEach((other) => {
        if (other.idx === c.idx || other.retired) return;
        const opt = document.createElement("option");
        opt.value = String(other.idx);
        opt.textContent = `目标：${other.name}`;
        selPeer.appendChild(opt);
      });
      opBox.appendChild(selPeer);
      const opGrid = makeEl("div", "mut-grid-3");
      const btnAddDoor = makeEl("button", "mini ghost", "新增边界");
      btnAddDoor.type = "button";
      btnAddDoor.disabled = !canMut;
      btnAddDoor.addEventListener("click", () => {
        const peer = Number(selPeer.value);
        const curC = activeScene() && activeScene().containers[c.idx] ? activeScene().containers[c.idx] : c;
        runAction("add_door", {
          a_idx: c.idx,
          b_idx: peer,
          sill_m: Math.max(curC.bed_m, Number((curC.head_m - 0.3).toFixed(2))),
          conductance: 10.0,
          two_way: peer >= 0
        }, "新增接触边界…");
      });
      const btnMerge = makeEl("button", "mini soft-water", "二合一合并");
      btnMerge.type = "button";
      btnMerge.disabled = !canMut;
      btnMerge.addEventListener("click", () => {
        const peer = Number(selPeer.value);
        if (peer < 0) {
          showError("请先在下拉框选择要并入的目标容器");
          return;
        }
        runAction("merge_containers", { keep_idx: c.idx, from_idx: peer }, "合并两个容器…");
      });
      const btnRetire = makeEl("button", "mini danger", "归档移除");
      btnRetire.type = "button";
      btnRetire.disabled = !canMut;
      btnRetire.addEventListener("click", () => {
        const peer = Number(selPeer.value);
        runAction("retire_container", { container_idx: c.idx, drain_target_idx: peer }, "归档移除容器…");
      });
      mutButtons.push(btnAddAdj, btnAddDoor, btnMerge, btnRetire);
      state.selContCtrlRefs.mutButtons = mutButtons;
      opGrid.appendChild(btnAddDoor);
      opGrid.appendChild(btnMerge);
      opGrid.appendChild(btnRetire);
      opBox.appendChild(opGrid);
      inlineCtrl.appendChild(opBox);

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
        if (state.viewMode === "3d") {
          view3d.focusSelected(false);
          renderCameraBar();
        } else if (typeof view2d.focusSelected === "function") {
          view2d.focusSelected();
        }
      });
      actRow.appendChild(btnFocus);

      inlineCtrl.appendChild(actRow);
    }

    updateSelectedPanelLive(sc);
  }

  function updateSelectedPanelLive(sc) {
    if (!sc) return;
    const isDoor = state.selection.type === "door" && Boolean(sc.doors[state.selection.idx]);
    const targetIdx = isDoor ? state.selection.idx : clampIdx(state.selection.idx, sc.containers.length);
    const retiredCount = isDoor ? 0 : sc.containers.reduce((acc, x) => acc + (x.retired ? 1 : 0), 0);
    const wantKey = isDoor
      ? `door:${targetIdx}`
      : `container:${targetIdx}:${sc.containers.length}:${sc.doors.length}:${retiredCount}`;
    if (state.renderedSelectionKey !== wantKey || state.selCardRefs.length !== 4) {
      renderSelectedPanel(sc);
      return;
    }

    const selTitle = el("selTitle");
    const selBadge = el("selBadge");
    const slots = state.selCardRefs;

    if (isDoor) {
      const d = sc.doors[targetIdx];
      const nameA = sc.containers[d.a] ? sc.containers[d.a].name : `#${d.a}`;
      const nameB = d.b >= 0 && sc.containers[d.b] ? sc.containers[d.b].name : "外部导出";
      setTextIfChanged(selTitle, `边界：${d.name}`);

      if (d.breached) {
        setClassIfChanged(selBadge, "badge red");
        setTextIfChanged(selBadge, "外部桩已失稳");
      } else if (d.eroding) {
        setClassIfChanged(selBadge, "badge red");
        setTextIfChanged(selBadge, "超顶冲刷中");
      } else if (d.two_way && d.flow_m3s < -1e-4) {
        setClassIfChanged(selBadge, "badge amber");
        setTextIfChanged(selBadge, "双向倒流中");
      } else if (d.conductance <= 1e-6) {
        setClassIfChanged(selBadge, "badge muted");
        setTextIfChanged(selBadge, "通道关闭");
      } else if (Math.abs(d.flow_m3s) > 1e-4) {
        setClassIfChanged(selBadge, "badge water");
        setTextIfChanged(selBadge, "正向过流");
      } else {
        setClassIfChanged(selBadge, "badge muted");
        setTextIfChanged(selBadge, "未越门槛");
      }

      setMetricSlot(slots[0], "当前有向流量", d.flow_m3s.toFixed(2), "m³/s",
        d.flow_m3s < -1e-4 ? "txt-amber" : (d.breached ? "txt-coral" : "txt-water"));
      setMetricSlot(slots[1], "当前门槛高程", d.sill_m.toFixed(2), "m", "");
      setMetricSlot(slots[2], "通道导水开度", d.conductance.toFixed(2), "m²/s", "");
      if (d.feeds_waterfall) {
        setMetricSlot(slots[3], "悬崖空中在途", d.waterfall_inflight_m3.toFixed(2), "m³", "txt-water");
      } else if (d.has_stub) {
        setMetricSlot(slots[3], "外部边界测试桩",
          d.stub_mode === "rigid" ? "刚性边界" : "可冲刷/超压桩", "",
          d.stub_mode === "rigid" ? "txt-sm" : "txt-coral");
      } else {
        setMetricSlot(slots[3], "连接拓扑", `${nameA} ${d.is_bypass ? "⇢" : (d.two_way ? "↔" : "→")} ${nameB}`, "", "txt-sm");
      }

      const dRefs = state.selDoorCtrlRefs;
      if (dRefs) {
        if (Math.abs(d.sill_m - dRefs.lastSill) > 1e-4 && document.activeElement !== dRefs.inpSill) {
          dRefs.inpSill.value = d.sill_m.toFixed(2);
          dRefs.lastSill = d.sill_m;
        }
        if (Math.abs(d.conductance - dRefs.lastK) > 1e-4 && document.activeElement !== dRefs.inpK) {
          dRefs.inpK.value = d.conductance.toFixed(2);
          dRefs.lastK = d.conductance;
        }
        setTextIfChanged(dRefs.btnToggleK, d.conductance > 1e-4 ? "关闭" : "开启");
      }

      renderDetailChart(sc, "door", d.idx);
    } else {
      const c = sc.containers[targetIdx];
      setTextIfChanged(selTitle, `选中：${c.name}`);
      const psCur = Number(c.point_source_m3s || 0);

      const isDryWakeAlarm = Boolean(c.wakes_from_dry && c.threshold_active);
      if (c.retired) {
        setClassIfChanged(selBadge, "badge muted");
        setTextIfChanged(selBadge, "已填平");
      } else if (isDryWakeAlarm) {
        setClassIfChanged(selBadge, "badge red");
        setTextIfChanged(selBadge, "入水唤醒");
      } else if (c.threshold_active) {
        setClassIfChanged(selBadge, "badge amber");
        setTextIfChanged(selBadge, "越过折点");
      } else if (psCur > 1e-6) {
        setClassIfChanged(selBadge, "badge water");
        setTextIfChanged(selBadge, "持续注入中");
      } else if (psCur < -1e-6) {
        setClassIfChanged(selBadge, "badge amber");
        setTextIfChanged(selBadge, "持续抽取中");
      } else if (c.is_movable && c.evap_factor <= 1e-6) {
        setClassIfChanged(selBadge, "badge water");
        setTextIfChanged(selBadge, "盖盖零蒸发");
      } else if (c.dormant) {
        setClassIfChanged(selBadge, "badge muted");
        setTextIfChanged(selBadge, "干涸休眠");
      } else {
        setClassIfChanged(selBadge, "badge water");
        setTextIfChanged(selBadge, "活跃蓄水");
      }

      setMetricSlot(slots[0], "当前水位", c.head_m.toFixed(2), "m", "");
      const vf = fmtVolume(c.volume_m3);
      setMetricSlot(slots[1], "当前蓄水量", vf.num, vf.unit, "");

      if (c.has_threshold) {
        setMetricSlot(
          slots[2],
          `阈值线 (${c.threshold_head_m.toFixed(2)}m)`,
          c.threshold_active ? "已越过" : "未越过",
          "",
          c.threshold_active ? (c.wakes_from_dry ? "txt-coral" : "txt-amber") : "txt-green"
        );
      } else {
        setMetricSlot(slots[2], "参考容积占比", `${(c.fill_ratio * 100).toFixed(1)}`, "%", "txt-water");
      }
      setMetricSlot(slots[3], "槽体形态", describeContainerShape(c), "", "txt-sm");

      if (state.selSubnoteRefs) {
        setTextIfChanged(state.selSubnoteRefs.sinkSpan, `去向：${c.sink_desc}`);
        setTextIfChanged(state.selSubnoteRefs.elevSpan, `标高 ${c.bed_m.toFixed(1)}~${c.top_head_m.toFixed(1)}m`);
      }

      const cRefs = state.selContCtrlRefs;
      if (cRefs) {
        if (Math.abs(psCur - cRefs.lastPs) > 1e-6 && document.activeElement !== cRefs.inpPs) {
          cRefs.inpPs.value = psCur.toFixed(2);
          cRefs.lastPs = psCur;
        }
        cRefs.btnClrPs.disabled = !isWritable() || Math.abs(psCur) <= 1e-9;
        const psTxt = Math.abs(psCur) <= 1e-9
          ? "当前源汇：0 m³/s"
          : `当前源汇：${psCur > 0 ? "+" : ""}${psCur.toFixed(1)} m³/s`;
        setTextIfChanged(cRefs.psSpan, psTxt);
      }

      renderDetailChart(sc, "container", c.idx);
    }
  }

  function renderLedgerPanel(sc) {
    const lgMetrics = el("ledgerMetrics");
    ensureMetricCardSlots(lgMetrics, state.ledgerCardRefs, 4);
    const foot = el("ledgerFootnote");
    if (!state.ledgerFootRefs || !foot.contains(state.ledgerFootRefs.resSpan)) {
      clearEl(foot);
      const resSpan = makeEl("span", "", "");
      const energySpan = makeEl("span", "", "");
      const noteSpan = makeEl("span", "footnote-wide is-hidden", "");
      foot.appendChild(resSpan);
      foot.appendChild(energySpan);
      foot.appendChild(noteSpan);
      state.ledgerFootRefs = { resSpan, energySpan, noteSpan };
    }
    if (sc) updateLedgerPanelLive(sc);
  }

  function updateLedgerPanelLive(sc) {
    if (!sc || !sc.ledger) return;
    if (state.ledgerCardRefs.length !== 4 || !state.ledgerFootRefs) {
      renderLedgerPanel(sc);
      return;
    }
    const lg = sc.ledger;
    const resOk = Math.abs(lg.mass_residual_m3) < 0.1;
    setClassIfChanged(el("ledgerBadge"), "badge " + (resOk ? "ok" : "red"));
    setTextIfChanged(el("ledgerBadge"), resOk ? "总账平衡" : "残差告警");

    const fIn = fmtVolume(lg.rain_in_m3 + lg.external_in_m3 + (lg.point_in_m3 || 0));
    const fLoss = fmtVolume(lg.evap_out_m3 + lg.deep_seep_out_m3 + (lg.point_out_m3 || 0));
    const fExp = fmtVolume(lg.island_export_m3);
    const fSto = fmtVolume(lg.stored_m3);

    setMetricSlot(state.ledgerCardRefs[0], "面注入与定点注入", fIn.num, fIn.unit, "");
    setMetricSlot(state.ledgerCardRefs[1], "面散失·下渗·抽取", fLoss.num, fLoss.unit, "");
    setMetricSlot(state.ledgerCardRefs[2], "边界外部导出", fExp.num, fExp.unit, "");
    setMetricSlot(state.ledgerCardRefs[3], "当前域内存水", fSto.num, fSto.unit, "txt-water");

    const eMj = lg.potential_energy_mj;
    const eTxt = Math.abs(eMj) >= 1e8
      ? `${(eMj / 1e8).toFixed(2)} 亿 MJ`
      : (Math.abs(eMj) >= 1e4 ? `${(eMj / 1e4).toFixed(1)} 万 MJ` : `${eMj.toFixed(2)} MJ`);
    setTextIfChanged(state.ledgerFootRefs.resSpan, `守恒残差: ${lg.mass_residual_m3.toExponential(2)} m³`);
    setTextIfChanged(state.ledgerFootRefs.energySpan, `重力势能: ${eTxt}`);
    const dNote = (sc.preset && sc.preset.data_note) ? sc.preset.data_note : "";
    setTextIfChanged(state.ledgerFootRefs.noteSpan, dNote);
    state.ledgerFootRefs.noteSpan.classList.toggle("is-hidden", !dNote);
  }

  function renderCompareMiniCard(sc) {
    const miniCard = el("compareMiniCard");
    const miniTitle = el("compareMiniTitle");
    const miniSub = el("compareMiniSub");
    const miniBtn = el("btnMiniCompare");
    if (sc && sc.compare) {
      miniCard.classList.remove("pending");
      setTextIfChanged(miniTitle, sc.compare.consistent
        ? `✓ 双轨对账一致 · 提速 ${sc.compare.speedup.toFixed(1)} 倍`
        : "⚠ 双轨对账存在偏差");
      setTextIfChanged(miniSub, `最大差 ${fmtDiffVolume(sc.compare.max_vol_abs_m3)} · ${sc.compare.events_folded_count} 条水文事件核对完成`);
      setTextIfChanged(miniBtn, "看明细");
    } else {
      miniCard.classList.add("pending");
      setTextIfChanged(miniTitle, "⇄ 尚未运行当前双轨对账");
      setTextIfChanged(miniSub, "点击右侧按钮验证持续展开 vs 折叠快进等价性");
      setTextIfChanged(miniBtn, "立即对账");
    }
  }

  function renderQuickJobList() {
    const qList = el("quickJobList");
    if (!qList) return;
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
    const geomKind = c.has_segment ? "长条槽" : "容积盆";
    if (n < 2) return `${geomKind}`;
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
    let prefix = c.has_segment ? "长条" : "直筒";
    if (!c.has_segment) {
      if (aTop > aBot * 1.18) prefix = "上宽下窄";
      else if (aBot > aTop * 1.18) prefix = "下宽上窄";
    }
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
    const wantW = Math.round(W * dpr);
    const wantH = Math.round(H * dpr);
    if (canvas.width !== wantW || canvas.height !== wantH) {
      canvas.width = wantW;
      canvas.height = wantH;
    }
    const ctx = canvas.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);

    ctx.fillStyle = "#f7fbfd";
    ctx.fillRect(0, 0, W, H);

    const jobId = state.currentJob ? state.currentJob.id : "";
    const serverTrace = Array.isArray(sc.trace) && sc.trace.length > 0 ? sc.trace : null;
    const localTrace = state.traces.get(jobId) || [];
    const series = [];
    if (localTrace.length >= (serverTrace ? serverTrace.length : 0) && localTrace.length > 0) {
      for (const pt of localTrace) {
        const val = targetType === "door" ? (pt.flows[idx] || 0) : (pt.volumes[idx] || 0);
        series.push({ t: pt.t_s, v: val });
      }
    } else if (serverTrace) {
      for (const pt of serverTrace) {
        const val = targetType === "door" ? ((pt.q && pt.q[idx]) || 0) : ((pt.v && pt.v[idx]) || 0);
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

    const cObj = targetType === "container" ? sc.containers[idx] : null;
    const isAlarm = Boolean(cObj && cObj.threshold_active && (cObj.wakes_from_dry || !Number.isFinite(cObj.x_m)));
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

    const defCmpDays = (sc && sc.preset) ? Math.round((sc.preset.default_compare_s || 0) / SEC_DAY) : 3650;
    if (sc && sc.preset.id === "pump-loop") {
      el("btnCmpFull").textContent = "跑 24 小时 1s 精细双轨对账";
    } else if (sc && defCmpDays > 0 && defCmpDays < 365) {
      el("btnCmpFull").textContent = `跑 ${defCmpDays} 天标准双轨对账`;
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
      const td = makeEl("td", "", "点击上方「核对当前进度」或「跑全周期双轨对账」开始验证");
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
      `总入水（面注入 ${fmtVolText(cmp.total_rain_in_m3)} + 定点源 ${fmtVolText(cmp.total_point_in_m3 || 0)} + 单次注水 ${fmtVolText(cmp.total_external_in_m3)}）` +
      `= 总出水（面散失与下渗 ${fmtVolText(cmp.total_evap_out_m3 + cmp.total_deep_seep_out_m3)} + 定点抽取 ${fmtVolText(cmp.total_point_out_m3 || 0)} + 外部导出 ${fmtVolText(cmp.total_island_export_m3)}）` +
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

    const port = location.port || "4193";
    const cliLines = [
      `python -X utf8 tools/lab/lab.py --port ${port} show ${job.id}`,
      `python -X utf8 tools/lab/lab.py --port ${port} scene ${job.id}`,
      `python -X utf8 tools/lab/lab.py --port ${port} do ${job.id} compare_tracks "{\\"horizon\\":\\"auto\\"}"`
    ];
    el("cliCommandBox").textContent = cliLines.join("\n");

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
    updatePlayButtonVisuals();

    for (const id of ["btnFluxHigh", "btnFluxDry", "btnFluxSource", "btnRunHorizon", "btnSaveSnap", "btnHistSave", "btnHistReset", "btnHistArchive"]) {
      const b = el(id);
      if (b) b.disabled = !writable;
    }
    document.querySelectorAll("[data-advance]").forEach((b) => {
      b.disabled = !writable;
    });
    document.querySelectorAll("#quickBoundaryBar button").forEach((b) => {
      if (b.dataset.forceDisabled === "1") {
        b.disabled = true;
      } else if (b.dataset.allowReadonly === "1") {
        b.disabled = Boolean(state.busy);
      } else {
        b.disabled = !writable;
      }
    });
    document.querySelectorAll("#inlineControls input").forEach((inp) => {
      inp.disabled = !writable;
    });
    document.querySelectorAll("#inlineControls .mut-actions button").forEach((b) => {
      const scNow = activeScene();
      const curC = scNow && state.selection.type === "container" ? scNow.containers[state.selection.idx] : null;
      b.disabled = !writable || Boolean(curC && curC.retired);
    });
    if (state.selContCtrlRefs) {
      const cRefs = state.selContCtrlRefs;
      const scNow = activeScene();
      const curC = scNow && state.selection.type === "container" ? scNow.containers[state.selection.idx] : null;
      const curRetired = Boolean(curC && curC.retired);
      cRefs.btnSetPs.disabled = !writable || curRetired;
      const curPs = curC ? Number(curC.point_source_m3s || 0) : 0;
      cRefs.btnClrPs.disabled = !writable || curRetired || Math.abs(curPs) <= 1e-9;
      if (Array.isArray(cRefs.mutButtons)) {
        cRefs.mutButtons.forEach((b) => { b.disabled = !writable || curRetired; });
      }
    }
    const canCompare = Boolean(!state.observe && state.currentJob && !state.currentJob.readonly && !state.busy);
    el("btnQuickCompare").disabled = !canCompare;
    el("btnCmpCurrent").disabled = !canCompare;
    el("btnCmpFull").disabled = !canCompare;
    el("btnReplayCopy").disabled = Boolean(state.observe) || !state.currentJob || state.busy;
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
      if (sc) updateSelectedPanelLive(sc);
    });

    el("btnCloseToast").addEventListener("click", () => el("errorToast").classList.add("is-hidden"));
    el("btnBackLive").addEventListener("click", () => exitPreview());
    el("btnObservePause").addEventListener("click", () => {
      if (!state.observe || state.observe.mode !== "live") return;
      state.observe.paused = !state.observe.paused;
      updateObserveBanner(activeScene());
      if (!state.observe.paused) fetchLiveObserveFrame(false);
    });
    el("btnObserveCapture").addEventListener("click", () => captureObserveToExperiment());
    el("btnObserveExit").addEventListener("click", () => exitObserveMode());

    el("btnPresetMenu").addEventListener("click", (e) => {
      e.stopPropagation();
      const m = el("presetMenu");
      const hidden = m.classList.contains("is-hidden");
      closeAllMenus();
      if (hidden) {
        m.classList.remove("is-hidden");
        refreshObserveCatalog();
      }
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

    el("tabDetail").addEventListener("click", () => switchTab("detail"));
    el("tabCompare").addEventListener("click", () => switchTab("compare"));
    el("tabHistory").addEventListener("click", () => switchTab("history"));

    document.querySelectorAll("[data-flux]").forEach((btn) => {
      btn.addEventListener("click", () => {
        stopPlayback();
        runAction("flux_override", btn.dataset.flux, "切换外部面通量…");
      });
    });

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
        if (sc) updateClockAndMilestones(sc, false);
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
        renderQuickJobList();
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

      const rawCompParam = urlParams.has("comp") ? urlParams.get("comp") : urlParams.get("basin");
      if (rawCompParam !== null && rawCompParam !== "") {
        const sc = activeScene();
        if (rawCompParam === "all") {
          applyComponentFilter(null, true);
        } else if (hasMultiComponentBar(sc)) {
          const parsed = Number(rawCompParam);
          // URL 参数 ?comp=0 / ?basin=0 优先映射到排序后的第 k 个分组（分组 #1 为 0），越界时回退到 component_id
          if (Number.isInteger(parsed) && parsed >= 0 && parsed < sc.components.length) {
            applyComponentFilter(sc.components[parsed].component_id, true);
          } else {
            applyComponentFilter(parsed, true);
          }
        }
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
      refreshObserveCatalog();
    } catch (err) {
      showError("初始化连接失败: " + err.message);
    }
  }

  window.addEventListener("DOMContentLoaded", bootstrap);
})();
