// Main UI controller for Zhouzhu Asset Hub

import {
  attachToAsset,
  bindSlot,
  createCustomSlot,
  deleteAssetPermanently,
  deleteCustomSlot,
  executeSync,
  fetchBootstrap,
  fetchSyncPreview,
  restoreSlotHistory,
  trashAsset,
  unbindSlot,
  updateAsset,
  updateSlotParams,
  uploadAssets,
} from "./api.js";
import {
  STATUS_META,
  TYPE_META,
  applyBootstrap,
  assetUsageMap,
  escapeHtml,
  formatBytes,
  formatDuration,
  licenseBadgeClass,
  licenseInfo,
  mediaUrl,
  stageLabel,
  state,
} from "./state.js";
import { mountModelViewer } from "./viewer_3d.js";
import { auditionRandomVariant, mountAudioViewer, stopQuickAudio, toggleQuickAudio } from "./viewer_audio.js";
import { mountPbrViewer } from "./viewer_pbr.js";

const els = {
  tabLibrary: document.getElementById("tab-library"),
  tabSlots: document.getElementById("tab-slots"),
  badgeLibrary: document.getElementById("badge-library"),
  badgeSlots: document.getElementById("badge-slots"),
  badgeBound: document.getElementById("badge-bound"),
  btnSources: document.getElementById("btn-sources"),
  btnImport: document.getElementById("btn-import"),
  btnSync: document.getElementById("btn-sync"),
  btnNewSlot: document.getElementById("btn-new-slot"),
  searchInput: document.getElementById("search-input"),
  typeFilters: document.getElementById("type-filters"),
  statusFilterTitle: document.getElementById("status-filter-title"),
  statusFilters: document.getElementById("status-filters"),
  extraFilterTitle: document.getElementById("extra-filter-title"),
  extraFilters: document.getElementById("extra-filters"),
  syncStatusHint: document.getElementById("sync-status-hint"),
  contentSummary: document.getElementById("content-summary"),
  toolbarControls: document.getElementById("toolbar-controls"),
  grid: document.getElementById("grid-container"),
  inspector: document.getElementById("inspector"),
  dropOverlay: document.getElementById("drop-overlay"),
  globalFileInput: document.getElementById("global-file-input"),
  slotFileInput: document.getElementById("slot-file-input"),
  attachFileInput: document.getElementById("attach-file-input"),
  modalRoot: document.getElementById("modal-root"),
  toastRoot: document.getElementById("toast-root"),
};

let activeViewer = null;
let pendingSlotUpload = null; // { slotId, append }
let pendingAttachAssetId = null;

function disposeViewer() {
  if (activeViewer && typeof activeViewer.destroy === "function") {
    activeViewer.destroy();
  }
  activeViewer = null;
}

function toast(message, kind = "info") {
  const div = document.createElement("div");
  div.className = `toast ${kind}`;
  div.textContent = message;
  els.toastRoot.appendChild(div);
  setTimeout(() => div.remove(), 3400);
}

function openModal(html) {
  els.modalRoot.innerHTML = html;
  els.modalRoot.classList.remove("hidden");
  const closeBtn = els.modalRoot.querySelector("[data-close-modal]");
  if (closeBtn) closeBtn.addEventListener("click", closeModal);
}

function closeModal() {
  els.modalRoot.classList.add("hidden");
  els.modalRoot.innerHTML = "";
}

els.modalRoot.addEventListener("click", (e) => {
  if (e.target === els.modalRoot) closeModal();
});

// ---- Filtering logic ----

function matchesSearch(textParts) {
  const q = state.search.trim().toLowerCase();
  if (!q) return true;
  return textParts.join(" ").toLowerCase().includes(q);
}

function getFilteredAssets() {
  const showTrashed = state.libraryStageFilter === "trashed";
  return state.assets.filter((a) => {
    if (Boolean(a.trashed) !== showTrashed) return false;
    if (state.typeFilter !== "all" && a.type !== state.typeFilter) return false;
    if (!showTrashed && state.libraryStageFilter !== "active" && a.stage !== state.libraryStageFilter) {
      return false;
    }
    if (!showTrashed && state.libraryLicenseFilter !== "all") {
      const lic = licenseInfo(a.license);
      if (state.libraryLicenseFilter === "safe" && !lic.safe) return false;
      if (state.libraryLicenseFilter === "needs_credit" && !lic.needsCredit) return false;
      if (state.libraryLicenseFilter === "unsafe" && lic.safe) return false;
    }
    return matchesSearch([a.name, a.id, a.author, ...(a.tags || []), a.notes]);
  });
}

function getFilteredSlots() {
  return state.slots.filter((s) => {
    if (state.typeFilter !== "all" && s.type !== state.typeFilter) return false;
    if (state.slotStatusFilter !== "all" && s.status !== state.slotStatusFilter) return false;
    if (state.slotGroupFilter !== "all" && s.group !== state.slotGroupFilter) return false;
    return matchesSearch([s.name, s.id, s.group, s.description]);
  });
}

// ---- Render Topbar & Sidebar ----

function renderHeaderAndSidebar() {
  const activeAssets = state.assets.filter((a) => !a.trashed);
  const trashedAssets = state.assets.filter((a) => a.trashed);
  const boundSlotsCount = state.slots.filter((s) => s.binding && s.boundAssets?.length).length;

  els.badgeLibrary.textContent = String(activeAssets.length);
  els.badgeSlots.textContent = String(state.slots.length);
  els.badgeBound.textContent = String(boundSlotsCount);

  els.tabLibrary.classList.toggle("active", state.tab === "library");
  els.tabSlots.classList.toggle("active", state.tab === "slots");
  els.tabLibrary.setAttribute("aria-selected", String(state.tab === "library"));
  els.tabSlots.setAttribute("aria-selected", String(state.tab === "slots"));

  if (state.lastSync) {
    els.syncStatusHint.textContent = `上次同步：${state.lastSync.exportedSlots} 个坑位 (${state.lastSync.syncedAt.slice(0, 16).replace("T", " ")})`;
  } else {
    els.syncStatusHint.textContent = "尚未同步到 game/assets/";
  }

  // Type filter counts depend on current tab
  const pool = state.tab === "library" ? activeAssets : state.slots;
  const typeRows = [
    { id: "all", label: "全部类型", icon: "✨", count: pool.length },
    ...Object.entries(TYPE_META).map(([id, meta]) => ({
      id,
      label: meta.label,
      icon: meta.icon,
      count: pool.filter((x) => x.type === id).length,
    })),
  ];

  els.typeFilters.innerHTML = typeRows
    .map(
      (r) => `
      <button class="filter-item ${state.typeFilter === r.id ? "active" : ""}" data-type="${r.id}">
        <span class="label-wrap">${r.icon} ${r.label}</span>
        <span class="count">${r.count}</span>
      </button>`
    )
    .join("");

  els.typeFilters.querySelectorAll("[data-type]").forEach((btn) => {
    btn.addEventListener("click", () => {
      state.typeFilter = btn.dataset.type;
      renderAll();
    });
  });

  if (state.tab === "library") {
    els.statusFilterTitle.textContent = "质量阶段";
    els.extraFilterTitle.textContent = "版权筛选";
    els.btnNewSlot.classList.add("hidden");

    const stageRows = [
      { id: "active", label: "全部可用", count: activeAssets.length },
      { id: "free_kitbash", label: "免费过渡", count: activeAssets.filter((a) => a.stage === "free_kitbash").length },
      { id: "placeholder", label: "临时占位", count: activeAssets.filter((a) => a.stage === "placeholder").length },
      { id: "polished", label: "正式精修", count: activeAssets.filter((a) => a.stage === "polished").length },
      { id: "trashed", label: "🗑 回收站", count: trashedAssets.length },
    ];
    els.statusFilters.innerHTML = stageRows
      .map(
        (r) => `
        <button class="filter-item ${state.libraryStageFilter === r.id ? "active" : ""}" data-stage="${r.id}">
          <span class="label-wrap">${r.label}</span>
          <span class="count">${r.count}</span>
        </button>`
      )
      .join("");
    els.statusFilters.querySelectorAll("[data-stage]").forEach((btn) => {
      btn.addEventListener("click", () => {
        state.libraryStageFilter = btn.dataset.stage;
        renderAll();
      });
    });

    const licRows = [
      { id: "all", label: "全部版权" },
      { id: "safe", label: "✅ 商用安全 (CC0/原创)" },
      { id: "needs_credit", label: "📝 需署名 (CC-BY)" },
      { id: "unsafe", label: "⚠️ 待核对 / 仅占位" },
    ];
    els.extraFilters.innerHTML = licRows
      .map(
        (r) => `
        <button class="filter-item ${state.libraryLicenseFilter === r.id ? "active" : ""}" data-lic="${r.id}">
          <span class="label-wrap">${r.label}</span>
        </button>`
      )
      .join("");
    els.extraFilters.querySelectorAll("[data-lic]").forEach((btn) => {
      btn.addEventListener("click", () => {
        state.libraryLicenseFilter = btn.dataset.lic;
        renderAll();
      });
    });
  } else {
    els.statusFilterTitle.textContent = "坑位状态";
    els.extraFilterTitle.textContent = "游戏模块分组";
    els.btnNewSlot.classList.remove("hidden");

    const statusRows = [
      { id: "all", label: "全部坑位", count: state.slots.length },
      { id: "empty", label: "🔴 缺素材", count: state.slots.filter((s) => s.status === "empty").length },
      { id: "free_kitbash", label: "🔵 免费过渡", count: state.slots.filter((s) => s.status === "free_kitbash").length },
      { id: "placeholder", label: "🟡 临时占位", count: state.slots.filter((s) => s.status === "placeholder").length },
      { id: "polished", label: "🟢 正式精修", count: state.slots.filter((s) => s.status === "polished").length },
      { id: "game_legacy", label: "⚪ 游戏原资源", count: state.slots.filter((s) => s.status === "game_legacy").length },
    ];
    els.statusFilters.innerHTML = statusRows
      .map(
        (r) => `
        <button class="filter-item ${state.slotStatusFilter === r.id ? "active" : ""}" data-slot-status="${r.id}">
          <span class="label-wrap">${r.label}</span>
          <span class="count">${r.count}</span>
        </button>`
      )
      .join("");
    els.statusFilters.querySelectorAll("[data-slot-status]").forEach((btn) => {
      btn.addEventListener("click", () => {
        state.slotStatusFilter = btn.dataset.slotStatus;
        renderAll();
      });
    });

    const groups = new Map();
    for (const s of state.slots) {
      groups.set(s.group, (groups.get(s.group) || 0) + 1);
    }
    const groupRows = [
      { id: "all", label: "全部分组", count: state.slots.length },
      ...[...groups.entries()].map(([g, c]) => ({ id: g, label: g, count: c })),
    ];
    els.extraFilters.innerHTML = groupRows
      .map(
        (r) => `
        <button class="filter-item ${state.slotGroupFilter === r.id ? "active" : ""}" data-group="${escapeHtml(r.id)}">
          <span class="label-wrap">${escapeHtml(r.label)}</span>
          <span class="count">${r.count}</span>
        </button>`
      )
      .join("");
    els.extraFilters.querySelectorAll("[data-group]").forEach((btn) => {
      btn.addEventListener("click", () => {
        state.slotGroupFilter = btn.dataset.group;
        renderAll();
      });
    });
  }
}

// ---- Render Center Grid ----

function renderLibraryThumb(asset, badgeHtml = "") {
  if (asset.type === "image") {
    return `<div class="card-thumb checker"><img src="${mediaUrl(asset.file)}" alt="${escapeHtml(asset.name)}" loading="lazy" />${badgeHtml}</div>`;
  }
  if (asset.type === "material") {
    const chCount = Object.keys(asset.files || {}).length;
    return `
      <div class="card-thumb">
        <img class="cover" src="${mediaUrl(asset.file)}" alt="${escapeHtml(asset.name)}" loading="lazy" />
        <div class="card-top-badges">
          <span class="badge teal">PBR · ${chCount}通道</span>
          <span class="badge ${licenseBadgeClass(asset.license)}">${escapeHtml(licenseInfo(asset.license).label.split(" ")[0])}</span>
        </div>
      </div>`;
  }
  if (asset.type === "model") {
    const fmt = (asset.meta?.format || "3D").toUpperCase();
    const hasSource = (asset.sourceFiles || []).length > 0;
    return `
      <div class="card-thumb">
        <div class="thumb-placeholder">
          <div class="big-icon">📦</div>
          <div class="sub-tag">${fmt}${hasSource ? " + 工程源" : ""}</div>
        </div>
        ${badgeHtml}
      </div>`;
  }
  return `
    <div class="card-thumb compact-audio">
      <button type="button" class="card-quick-play js-card-play" data-url="${mediaUrl(asset.file)}" title="直接试听">▶</button>
      ${badgeHtml}
    </div>`;
}

function isGroupExpanded(groupName, groupSlots, idx, forceExpandAll) {
  if (forceExpandAll) return true;
  if (Object.prototype.hasOwnProperty.call(state.expandedGroups, groupName)) {
    return Boolean(state.expandedGroups[groupName]);
  }
  // Calm default overview: only auto-expand the very first group with missing assets
  const hasEmpty = groupSlots.some((s) => s.status === "empty");
  return idx === 0 && hasEmpty;
}

function renderSlotCard(s) {
  const st = STATUS_META[s.status] || { label: s.status, badge: "gray" };
  const bound = s.boundAssets || [];
  const variantTag = s.type === "audio" && bound.length > 1 ? ` · ${bound.length}变体` : "";
  const badges = `
    <div class="card-top-badges">
      <span class="badge">${TYPE_META[s.type]?.icon || ""} ${TYPE_META[s.type]?.label || s.type}${variantTag}</span>
      <span class="badge ${st.badge}">${st.label}</span>
    </div>`;

  let thumbHtml = "";
  if (bound.length > 0) {
    const first = bound[0];
    if (s.type === "image") {
      thumbHtml = `<div class="card-thumb checker"><img src="${mediaUrl(first.file)}" alt="${escapeHtml(s.name)}" loading="lazy" />${badges}</div>`;
    } else if (s.type === "material") {
      thumbHtml = `<div class="card-thumb"><img class="cover" src="${mediaUrl(first.file)}" alt="${escapeHtml(s.name)}" loading="lazy" />${badges}</div>`;
    } else if (s.type === "model") {
      thumbHtml = `
        <div class="card-thumb">
          <div class="thumb-placeholder">
            <div class="big-icon">📦</div>
            <div class="sub-tag">${escapeHtml(first.name)}</div>
          </div>
          ${badges}
        </div>`;
    } else {
      thumbHtml = `
        <div class="card-thumb compact-audio">
          <button type="button" class="card-quick-play js-card-play" data-url="${mediaUrl(first.file)}" title="试听">▶</button>
          ${badges}
        </div>`;
    }
  } else if (s.gameExisting?.exists) {
    if (s.type === "image") {
      thumbHtml = `<div class="card-thumb checker"><img src="${s.gameExisting.previewUrl}" alt="${escapeHtml(s.name)}" loading="lazy" />${badges}</div>`;
    } else if (s.type === "material") {
      thumbHtml = `<div class="card-thumb"><img class="cover" src="${s.gameExisting.previewUrl}" alt="${escapeHtml(s.name)}" loading="lazy" />${badges}</div>`;
    } else {
      thumbHtml = `
        <div class="card-thumb">
          <div class="thumb-placeholder">
            <div class="big-icon">📦</div>
            <div class="sub-tag">游戏现有 GLB</div>
          </div>
          ${badges}
        </div>`;
    }
  } else {
    thumbHtml = `
      <div class="card-thumb ${s.type === "audio" ? "compact-audio" : ""}">
        <div class="thumb-placeholder">
          <div class="big-icon">${TYPE_META[s.type]?.icon || "➕"}</div>
          <div class="sub-tag">拖入或点击装配</div>
        </div>
        ${badges}
      </div>`;
  }

  return `
    <article class="card ${state.selectedSlotId === s.id ? "selected" : ""}" data-slot-id="${escapeHtml(s.id)}">
      ${thumbHtml}
      <div class="card-body">
        <div class="card-title" title="${escapeHtml(s.name)}">${escapeHtml(s.name)}</div>
        <div class="card-meta">
          <span class="mono" title="${escapeHtml(s.id)}">${escapeHtml(s.id)}</span>
        </div>
      </div>
    </article>`;
}

function renderSlotRow(s) {
  const st = STATUS_META[s.status] || { label: s.status, badge: "gray" };
  const bound = s.boundAssets || [];
  let thumbInner = TYPE_META[s.type]?.icon || "➕";
  if (bound.length > 0) {
    const first = bound[0];
    if (s.type === "image" || s.type === "material") {
      thumbInner = `<img src="${mediaUrl(first.file)}" alt="" loading="lazy" />`;
    } else if (s.type === "audio") {
      thumbInner = `<button type="button" class="card-quick-play sm js-card-play" data-url="${mediaUrl(first.file)}" title="试听">▶</button>`;
    }
  } else if (s.gameExisting?.exists && (s.type === "image" || s.type === "material")) {
    thumbInner = `<img src="${s.gameExisting.previewUrl}" alt="" loading="lazy" />`;
  }

  const subText = bound.length
    ? `已装配：${bound.map((a) => a.name).join(" / ")}`
    : s.description || s.id;

  return `
    <div class="slot-row ${state.selectedSlotId === s.id ? "selected" : ""}" data-slot-id="${escapeHtml(s.id)}">
      <div class="slot-row-thumb">${thumbInner}</div>
      <div class="slot-row-main">
        <div class="slot-row-title">${escapeHtml(s.name)}</div>
        <div class="slot-row-sub">${escapeHtml(subText)}</div>
      </div>
      <div class="slot-row-right">
        ${s.type === "audio" && bound.length > 1 ? `<span class="badge teal">${bound.length}变体</span>` : ""}
        <span class="badge ${st.badge}">${st.label}</span>
      </div>
    </div>`;
}

function renderGrid() {
  stopQuickAudio();

  if (state.tab === "library") {
    const items = getFilteredAssets();
    const usage = assetUsageMap();
    els.contentSummary.textContent = `素材库 · 共 ${items.length} 个素材`;
    els.toolbarControls.innerHTML = `<span class="drop-tip">💡 把图片 / PBR ZIP / GLB / 音频直接拖进窗口即可入库</span>`;

    if (items.length === 0) {
      els.grid.innerHTML = `
        <div class="grid-empty">
          <div class="empty-icon">📥</div>
          <h3>${state.assets.length === 0 ? "素材库还是空的，拖几个文件进来试试" : "当前筛选下没有匹配的素材"}</h3>
          <p>
            可以直接从文件夹把 <b>2D 图片</b>、<b>Poly Haven / ambientCG 的 PBR 材质 ZIP</b>、
            <b>GLB / OBJ 模型（可同时拖 .blend）</b> 或 <b>WAV / OGG / MP3 音频</b> 拖进窗口任意位置。
          </p>
          <div class="grid-empty-actions">
            <button id="empty-import-btn" class="btn btn-primary">+ 选择文件导入</button>
            <button id="empty-sources-btn" class="btn">逛逛免费 CC0 素材站</button>
            <button id="empty-go-slots-btn" class="btn btn-ghost">去「游戏装配表」看缺哪些素材 →</button>
          </div>
        </div>`;
      els.grid.querySelector("#empty-import-btn")?.addEventListener("click", () => els.globalFileInput.click());
      els.grid.querySelector("#empty-sources-btn")?.addEventListener("click", showSourcesModal);
      els.grid.querySelector("#empty-go-slots-btn")?.addEventListener("click", () => switchTab("slots"));
      return;
    }

    els.grid.innerHTML = `
      <div class="card-grid standalone">
        ${items
          .map((a) => {
            const lic = licenseInfo(a.license);
            const usedSlots = usage.get(a.id) || [];
            const metaRight =
              a.type === "audio"
                ? formatDuration(a.meta?.durationSec) || (a.meta?.format || "").toUpperCase()
                : a.meta?.width
                ? `${a.meta.width}×${a.meta.height}`
                : formatBytes(a.meta?.sizeBytes);
            const badgeHtml = `
              <div class="card-top-badges">
                <span class="badge">${TYPE_META[a.type]?.icon || ""} ${TYPE_META[a.type]?.label || a.type}</span>
                <span class="badge ${licenseBadgeClass(a.license)}">${escapeHtml(lic.label.split(" ")[0])}</span>
              </div>`;

            return `
              <article class="card ${state.selectedAssetId === a.id ? "selected" : ""}" data-asset-id="${escapeHtml(a.id)}">
                ${renderLibraryThumb(a, badgeHtml)}
                <div class="card-body">
                  <div class="card-title" title="${escapeHtml(a.name)}">${escapeHtml(a.name)}</div>
                  <div class="card-meta">
                    <span>${usedSlots.length ? `已装配 ${usedSlots.length} 处` : stageLabel(a.stage)}</span>
                    <span class="mono">${escapeHtml(metaRight)}</span>
                  </div>
                </div>
              </article>`;
          })
          .join("")}
      </div>`;

    els.grid.querySelectorAll("[data-asset-id]").forEach((card) => {
      card.addEventListener("click", (e) => {
        if (e.target.closest(".js-card-play")) return;
        state.selectedAssetId = card.dataset.assetId;
        renderGridSelection();
        renderInspector();
      });
    });

    els.grid.querySelectorAll(".js-card-play").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        toggleQuickAudio(btn.dataset.url, btn);
      });
    });
    return;
  }

  // ---- Calm Grouped Slots View ----
  const slots = getFilteredSlots();
  const grouped = new Map();
  for (const s of slots) {
    if (!grouped.has(s.group)) grouped.set(s.group, []);
    grouped.get(s.group).push(s);
  }
  const groupEntries = [...grouped.entries()];
  const forceExpandAll = Boolean(
    state.search.trim() ||
      state.typeFilter !== "all" ||
      state.slotStatusFilter !== "all" ||
      state.slotGroupFilter !== "all"
  );

  const emptyCount = slots.filter((s) => s.status === "empty").length;
  els.contentSummary.textContent = `共 ${groupEntries.length} 个分组 · ${slots.length} 个坑位（${emptyCount} 个待填）`;

  els.toolbarControls.innerHTML = `
    <div class="seg-group">
      <button type="button" class="seg-btn ${state.viewMode === "card" ? "active" : ""}" data-view="card">卡片</button>
      <button type="button" class="seg-btn ${state.viewMode === "list" ? "active" : ""}" data-view="list">清单</button>
    </div>
    <button type="button" class="btn btn-sm js-expand-all">全部展开</button>
    <button type="button" class="btn btn-sm js-collapse-all">全部收起</button>`;

  els.toolbarControls.querySelectorAll("[data-view]").forEach((b) => {
    b.addEventListener("click", () => {
      state.viewMode = b.dataset.view;
      renderGrid();
    });
  });
  els.toolbarControls.querySelector(".js-expand-all")?.addEventListener("click", () => {
    for (const [g] of groupEntries) state.expandedGroups[g] = true;
    renderGrid();
  });
  els.toolbarControls.querySelector(".js-collapse-all")?.addEventListener("click", () => {
    for (const [g] of groupEntries) state.expandedGroups[g] = false;
    renderGrid();
  });

  // Top 4-tile Overview Strip (shows high-level progress without visual overload)
  const typeCards = ["audio", "material", "model", "image"].map((t) => {
    const allT = state.slots.filter((s) => s.type === t);
    const missT = allT.filter((s) => s.status === "empty").length;
    const boundT = allT.filter((s) => s.binding && s.boundAssets?.length).length;
    const sub = missT > 0 ? `🔴 ${missT} 项待填 · 新配 ${boundT}` : `已配新资源 ${boundT} / ${allT.length}`;
    return `
      <button type="button" class="overview-tile ${state.typeFilter === t ? "active" : ""}" data-jump-type="${t}">
        <div class="overview-tile-top">
          <span>${TYPE_META[t].icon} ${TYPE_META[t].label}</span>
          <span class="pill-count">${allT.length}</span>
        </div>
        <div class="overview-tile-sub">${sub}</div>
      </button>`;
  });

  if (slots.length === 0) {
    els.grid.innerHTML = `
      <div class="overview-strip">${typeCards.join("")}</div>
      <div class="grid-empty">
        <div class="empty-icon">🧩</div>
        <h3>没有匹配的坑位</h3>
        <p>可以清空左侧筛选，或点击左侧「+ 新建坑位」自定义新的音效、材质或 3D 槽位。</p>
      </div>`;
  } else {
    const sectionsHtml = groupEntries
      .map(([groupName, groupSlots], idx) => {
        const expanded = isGroupExpanded(groupName, groupSlots, idx, forceExpandAll);
        const miss = groupSlots.filter((s) => s.status === "empty").length;
        const newlyBound = groupSlots.filter((s) => s.binding && s.boundAssets?.length).length;
        const primaryType = groupSlots[0]?.type || "image";
        const useList = state.viewMode === "list" || (state.viewMode === "card" && primaryType === "audio");

        // Mini preview thumbnails when collapsed so the user still has visual cues
        const miniPreviews = groupSlots
          .map((s) => {
            if (s.boundAssets?.length && (s.type === "image" || s.type === "material")) return mediaUrl(s.boundAssets[0].file);
            if (s.gameExisting?.exists && (s.type === "image" || s.type === "material")) return s.gameExisting.previewUrl;
            return null;
          })
          .filter(Boolean)
          .slice(0, 4);

        const summaryBadge =
          miss > 0
            ? `<span class="badge red">待填 ${miss} / ${groupSlots.length}</span>`
            : newlyBound > 0
            ? `<span class="badge teal">已新配 ${newlyBound} / ${groupSlots.length}</span>`
            : `<span class="badge gray">${groupSlots.length} 项 · 游戏原资源</span>`;

        const bodyHtml = expanded
          ? `<div class="group-body">
              ${useList
                ? `<div class="slot-list">${groupSlots.map(renderSlotRow).join("")}</div>`
                : `<div class="card-grid">${groupSlots.map(renderSlotCard).join("")}</div>`
              }
            </div>`
          : "";

        return `
          <section class="group-section" data-group-section="${escapeHtml(groupName)}">
            <button type="button" class="group-header js-toggle-group" data-group-name="${escapeHtml(groupName)}">
              <div class="group-header-left">
                <span class="group-chevron">${expanded ? "▾" : "▸"}</span>
                <span>${TYPE_META[primaryType]?.icon || ""}</span>
                <span class="group-title">${escapeHtml(groupName)}</span>
              </div>
              <div class="group-header-right">
                ${!expanded && miniPreviews.length
                  ? `<span class="group-preview-dots">${miniPreviews.map((u) => `<img class="group-preview-dot" src="${u}" alt="" loading="lazy" />`).join("")}</span>`
                  : ""}
                ${summaryBadge}
              </div>
            </button>
            ${bodyHtml}
          </section>`;
      })
      .join("");

    els.grid.innerHTML = `<div class="overview-strip">${typeCards.join("")}</div>${sectionsHtml}`;
  }

  // Wire overview quick-filter tiles
  els.grid.querySelectorAll("[data-jump-type]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const next = btn.dataset.jumpType;
      state.typeFilter = state.typeFilter === next ? "all" : next;
      renderAll();
    });
  });

  // Wire accordion headers
  els.grid.querySelectorAll(".js-toggle-group").forEach((btn) => {
    btn.addEventListener("click", () => {
      const name = btn.dataset.groupName;
      const sec = btn.closest(".group-section");
      const currentlyOpen = Boolean(sec?.querySelector(".group-body"));
      state.expandedGroups[name] = !currentlyOpen;
      renderGrid();
    });
  });

  // Wire slot cards & list rows (selection + direct file drop!)
  els.grid.querySelectorAll("[data-slot-id]").forEach((card) => {
    const slotId = card.dataset.slotId;
    card.addEventListener("click", (e) => {
      if (e.target.closest(".js-card-play")) return;
      state.selectedSlotId = slotId;
      renderGridSelection();
      renderInspector();
    });

    card.addEventListener("dragover", (e) => {
      e.preventDefault();
      e.stopPropagation();
      card.classList.add("drag-target");
      els.dropOverlay.classList.add("hidden");
    });
    card.addEventListener("dragleave", () => card.classList.remove("drag-target"));
    card.addEventListener("drop", async (e) => {
      e.preventDefault();
      e.stopPropagation();
      card.classList.remove("drag-target");
      els.dropOverlay.classList.add("hidden");
      const files = [...(e.dataTransfer?.files || [])];
      if (!files.length) return;
      const slot = state.slots.find((s) => s.id === slotId);
      const append = slot?.type === "audio" && (slot.boundAssets?.length || 0) > 0;
      await handleUploadFiles(files, { bindSlotId: slotId, append });
      state.selectedSlotId = slotId;
      renderAll();
    });
  });

  els.grid.querySelectorAll(".js-card-play").forEach((btn) => {
    btn.addEventListener("click", (e) => {
      e.stopPropagation();
      toggleQuickAudio(btn.dataset.url, btn);
    });
  });
}

function renderGridSelection() {
  els.grid.querySelectorAll(".card, .slot-row").forEach((el) => {
    const active =
      state.tab === "library"
        ? el.dataset.assetId === state.selectedAssetId
        : el.dataset.slotId === state.selectedSlotId;
    el.classList.toggle("selected", active);
  });
}

// ---- Right Inspector ----

function renderInspector() {
  disposeViewer();
  if (state.tab === "library") {
    const asset = state.assets.find((a) => a.id === state.selectedAssetId);
    if (!asset) {
      els.inspector.innerHTML = `
        <div class="inspector-empty">
          <div class="empty-icon">🎛️</div>
          <p>点击左侧任意素材</p>
          <p class="muted">支持 3D 旋转与 1.7m 人形比例尺、PBR 实时看球、音频波形试听</p>
        </div>`;
      return;
    }
    renderAssetInspector(asset);
  } else {
    const slot = state.slots.find((s) => s.id === state.selectedSlotId);
    if (!slot) {
      els.inspector.innerHTML = `
        <div class="inspector-empty">
          <div class="empty-icon">🧩</div>
          <p>点击左侧任意游戏坑位</p>
          <p class="muted">挑选素材装配、微调缩放/朝向/平铺/音量，或一键回退历史版本</p>
        </div>`;
      return;
    }
    renderSlotInspector(slot);
  }
}

function mountPreviewInto(container, { type, url, channelUrls, params, onStats, onLoopToggle }) {
  disposeViewer();
  if (type === "image") {
    const bg = state.previewBg || "checker";
    container.innerHTML = `
      <div class="preview-stage ${bg}">
        <div class="preview-canvas-wrap"><img src="${url}" alt="2D 预览" /></div>
        <div class="preview-toolbar">
          <div class="seg-group">
            ${[["checker", "棋盘"], ["white", "白"], ["gray", "灰"], ["dark", "黑"]]
              .map(([id, label]) => `<button type="button" class="seg-btn ${bg === id ? "active" : ""}" data-bg="${id}">${label}</button>`)
              .join("")}
          </div>
          <span class="preview-stat-bar js-img-stat"></span>
        </div>
      </div>
      <div class="icon-size-strip">
        <div class="icon-size-item"><img src="${url}" style="width:32px;height:32px" /><span>32px</span></div>
        <div class="icon-size-item"><img src="${url}" style="width:48px;height:48px" /><span>48px</span></div>
        <div class="icon-size-item"><img src="${url}" style="width:64px;height:64px" /><span>64px</span></div>
      </div>`;
    const imgEl = container.querySelector(".preview-canvas-wrap img");
    const statEl = container.querySelector(".js-img-stat");
    imgEl.addEventListener("load", () => {
      statEl.textContent = `${imgEl.naturalWidth} × ${imgEl.naturalHeight} px`;
    });
    container.querySelectorAll("[data-bg]").forEach((b) => {
      b.addEventListener("click", () => {
        state.previewBg = b.dataset.bg;
        const stage = container.querySelector(".preview-stage");
        stage.className = `preview-stage ${state.previewBg}`;
        container.querySelectorAll("[data-bg]").forEach((x) => x.classList.toggle("active", x === b));
      });
    });
    return null;
  }

  if (type === "material") {
    container.innerHTML = `
      <div class="preview-stage dark">
        <div class="preview-canvas-wrap"><canvas class="js-pbr-canvas"></canvas></div>
        <div class="preview-toolbar">
          <div class="seg-group">
            <button type="button" class="seg-btn active" data-shape="sphere">材质球</button>
            <button type="button" class="seg-btn" data-shape="cube">立方体</button>
            <button type="button" class="seg-btn" data-shape="plane">地面平铺</button>
          </div>
          <span class="preview-stat-bar">拖动旋转看高光</span>
        </div>
      </div>`;
    const canvas = container.querySelector(".js-pbr-canvas");
    const viewer = mountPbrViewer(canvas, channelUrls || { albedo: url }, params || {});
    container.querySelectorAll("[data-shape]").forEach((b) => {
      b.addEventListener("click", () => {
        viewer.setShape(b.dataset.shape);
        container.querySelectorAll("[data-shape]").forEach((x) => x.classList.toggle("active", x === b));
      });
    });
    activeViewer = viewer;
    return viewer;
  }

  if (type === "model") {
    container.innerHTML = `
      <div class="preview-stage dark">
        <div class="preview-canvas-wrap"><canvas class="js-3d-canvas"></canvas></div>
        <div class="preview-toolbar">
          <div class="action-row">
            <button type="button" class="seg-btn active js-human" style="border:1px solid var(--border);border-radius:5px">🧍 1.7m 人尺</button>
            <button type="button" class="seg-btn js-wire" style="border:1px solid var(--border);border-radius:5px">线框</button>
            <button type="button" class="seg-btn js-reset" style="border:1px solid var(--border);border-radius:5px">复位视角</button>
          </div>
          <span class="preview-stat-bar js-3d-stat">解析中…</span>
        </div>
      </div>`;
    const canvas = container.querySelector(".js-3d-canvas");
    const statEl = container.querySelector(".js-3d-stat");
    let showHuman = true;
    let wireframe = false;
    const viewer = mountModelViewer(canvas, url, {
      ...(params || {}),
      showHuman,
      onStats(s) {
        statEl.textContent = `${s.width.toFixed(2)}×${s.height.toFixed(2)}×${s.depth.toFixed(2)}m · ${s.triangles}面`;
        if (onStats) onStats(s);
      },
      onError(msg) {
        statEl.textContent = msg;
      },
    });
    const humanBtn = container.querySelector(".js-human");
    const wireBtn = container.querySelector(".js-wire");
    humanBtn.addEventListener("click", () => {
      showHuman = !showHuman;
      humanBtn.classList.toggle("active", showHuman);
      viewer.setShowHuman(showHuman);
    });
    wireBtn.addEventListener("click", () => {
      wireframe = !wireframe;
      wireBtn.classList.toggle("active", wireframe);
      viewer.setWireframe(wireframe);
    });
    container.querySelector(".js-reset").addEventListener("click", () => viewer.resetCamera());
    activeViewer = viewer;
    return viewer;
  }

  if (type === "audio") {
    const viewer = mountAudioViewer(container, url, {
      volumeDb: params?.volumeDb ?? 0,
      loop: Boolean(params?.loop),
      onLoopToggle,
    });
    activeViewer = viewer;
    return viewer;
  }
  return null;
}

function renderAssetInspector(asset) {
  const usage = assetUsageMap().get(asset.id) || [];
  const channelEntries = Object.entries(asset.files || {});
  const sourceFiles = asset.sourceFiles || [];

  els.inspector.innerHTML = `
    <div class="inspector-header">
      <div>
        <h2>${escapeHtml(asset.name)}</h2>
        <div class="inspector-sub">${escapeHtml(asset.id)} · ${formatBytes(asset.meta?.sizeBytes)}</div>
      </div>
      <span class="badge ${licenseBadgeClass(asset.license)}">${escapeHtml(licenseInfo(asset.license).label)}</span>
    </div>

    <div class="inspector-section">
      <div id="asset-preview-host"></div>
      ${asset.type === "material" ? `
        <div class="channel-grid">
          ${channelEntries
            .map(([ch, rel]) => `<div class="channel-chip"><img src="${mediaUrl(rel)}" /><div>${escapeHtml(ch)}</div></div>`)
            .join("")}
        </div>
        <button type="button" class="btn btn-sm js-attach-btn">+ 补挂贴图通道 (normal / rough / ao)</button>
      ` : ""}
      ${asset.type === "model" ? `
        <div class="action-row" style="align-items:center;justify-content:space-between">
          <span class="muted-note">${sourceFiles.length ? `已附挂工程源：${sourceFiles.map((s) => escapeHtml(s.name)).join(", ")}` : "尚未附挂 .blend 工程源文件"}</span>
          <button type="button" class="btn btn-sm js-attach-btn">+ 附挂 .blend</button>
        </div>
      ` : ""}
    </div>

    <div class="inspector-section">
      <h3>
        <span>基础信息与版权</span>
        <button type="button" class="btn btn-accent btn-sm js-save-asset">保存修改</button>
      </h3>
      <form id="asset-meta-form" class="form-grid">
        <div class="field">
          <label>名称</label>
          <input name="name" type="text" value="${escapeHtml(asset.name)}" />
        </div>
        <div class="field-row">
          <div class="field">
            <label>版权协议</label>
            <select name="license">
              ${state.licenses
                .map((l) => `<option value="${l.id}" ${asset.license === l.id ? "selected" : ""}>${escapeHtml(l.label)}</option>`)
                .join("")}
            </select>
          </div>
          <div class="field">
            <label>质量阶段</label>
            <select name="stage">
              ${state.stages
                .map((s) => `<option value="${s.id}" ${asset.stage === s.id ? "selected" : ""}>${escapeHtml(s.label)}</option>`)
                .join("")}
            </select>
          </div>
        </div>
        <div class="field">
          <label>作者 / 来源网站</label>
          <input name="author" type="text" placeholder="例如 Poly Haven / Kenney / 自制" value="${escapeHtml(asset.author)}" />
        </div>
        <div class="field">
          <label>出处链接（方便日后核对或署名）</label>
          <input name="sourceUrl" type="url" placeholder="https://..." value="${escapeHtml(asset.sourceUrl)}" />
        </div>
        <div class="field">
          <label>标签（空格或逗号分隔）</label>
          <input name="tags" type="text" placeholder="水声, 自然, 建筑" value="${escapeHtml((asset.tags || []).join(", "))}" />
        </div>
        <div class="field">
          <label>备注</label>
          <textarea name="notes" placeholder="记录适用场景或待改项…">${escapeHtml(asset.notes)}</textarea>
        </div>
      </form>
    </div>

    <div class="inspector-section">
      <h3>
        <span>装配去向 (${usage.length})</span>
        ${!asset.trashed ? `<button type="button" class="btn btn-sm js-quick-assign">装配到坑位…</button>` : ""}
      </h3>
      ${usage.length
        ? `<div class="mini-list">${usage
            .map(
              (s) => `
              <div class="mini-item">
                <div class="mini-item-info">
                  <div class="mini-item-title">${escapeHtml(s.name)}</div>
                  <div class="mini-item-sub">${escapeHtml(s.id)}</div>
                </div>
                <button type="button" class="btn btn-sm js-jump-slot" data-slot="${escapeHtml(s.id)}">查看</button>
              </div>`
            )
            .join("")}</div>`
        : `<div class="muted-note">当前仅在素材库（衣柜）中囤着，尚未装到任何游戏坑位。</div>`
      }
    </div>

    <div class="inspector-section">
      <div class="action-row">
        <a class="btn btn-sm" href="${mediaUrl(asset.file)}" download>下载原文件</a>
        ${asset.trashed
          ? `
            <button type="button" class="btn btn-accent btn-sm js-restore-asset">从回收站恢复</button>
            <button type="button" class="btn btn-danger btn-sm js-delete-asset">彻底删除</button>
          `
          : `<button type="button" class="btn btn-danger btn-sm js-trash-asset">移入回收站</button>`
        }
      </div>
    </div>
  `;

  // Mount live viewer
  const previewHost = els.inspector.querySelector("#asset-preview-host");
  const channelUrls = {};
  for (const [ch, rel] of channelEntries) channelUrls[ch] = mediaUrl(rel);
  mountPreviewInto(previewHost, {
    type: asset.type,
    url: mediaUrl(asset.file),
    channelUrls,
  });

  // Save asset metadata
  const saveMeta = async () => {
    const form = els.inspector.querySelector("#asset-meta-form");
    const fd = new FormData(form);
    const tags = String(fd.get("tags") || "")
      .split(/[,，\s]+/)
      .map((t) => t.trim())
      .filter(Boolean);
    try {
      const data = await updateAsset(asset.id, {
        name: fd.get("name"),
        license: fd.get("license"),
        stage: fd.get("stage"),
        author: fd.get("author"),
        sourceUrl: fd.get("sourceUrl"),
        notes: fd.get("notes"),
        tags,
      });
      applyBootstrap(data.bootstrap);
      renderHeaderAndSidebar();
      renderGrid();
      renderInspector();
      toast("素材信息已保存", "success");
    } catch (err) {
      toast(err.message, "error");
    }
  };
  const formEl = els.inspector.querySelector("#asset-meta-form");
  formEl?.addEventListener("submit", (e) => {
    e.preventDefault();
    saveMeta();
  });
  els.inspector.querySelector(".js-save-asset")?.addEventListener("click", saveMeta);

  els.inspector.querySelector(".js-attach-btn")?.addEventListener("click", () => {
    pendingAttachAssetId = asset.id;
    els.attachFileInput.value = "";
    els.attachFileInput.click();
  });

  els.inspector.querySelector(".js-quick-assign")?.addEventListener("click", () => showAssignAssetToSlotModal(asset));

  els.inspector.querySelectorAll(".js-jump-slot").forEach((btn) => {
    btn.addEventListener("click", () => {
      state.tab = "slots";
      state.selectedSlotId = btn.dataset.slot;
      renderAll();
    });
  });

  els.inspector.querySelector(".js-trash-asset")?.addEventListener("click", async () => {
    const data = await trashAsset(asset.id, false);
    applyBootstrap(data.bootstrap);
    state.selectedAssetId = null;
    renderAll();
    toast("已移入回收站（可随时恢复）");
  });

  els.inspector.querySelector(".js-restore-asset")?.addEventListener("click", async () => {
    const data = await trashAsset(asset.id, true);
    applyBootstrap(data.bootstrap);
    renderAll();
    toast("已恢复到素材库", "success");
  });

  els.inspector.querySelector(".js-delete-asset")?.addEventListener("click", async () => {
    if (!confirm(`确定彻底删除「${asset.name}」及本地文件？此操作不可撤销。`)) return;
    const data = await deleteAssetPermanently(asset.id);
    applyBootstrap(data.bootstrap);
    state.selectedAssetId = null;
    renderAll();
    toast("已彻底删除");
  });
}

function renderSlotInspector(slot) {
  const bound = slot.boundAssets || [];
  const params = { ...(slot.defaultParams || {}), ...(slot.binding?.params || {}) };
  const st = STATUS_META[slot.status] || { label: slot.status, badge: "gray" };
  const hasBound = bound.length > 0;
  const hasLegacy = !hasBound && Boolean(slot.gameExisting?.exists);

  els.inspector.innerHTML = `
    <div class="inspector-header">
      <div>
        <h2>${escapeHtml(slot.name)}</h2>
        <div class="inspector-sub">${escapeHtml(slot.id)} · ${escapeHtml(slot.group)}</div>
      </div>
      <span class="badge ${st.badge}">${st.label}</span>
    </div>

    <div class="inspector-section">
      ${slot.description ? `<div class="muted-note">${escapeHtml(slot.description)}</div>` : ""}
      <div id="slot-preview-host"></div>
      <div class="action-row">
        <button type="button" class="btn btn-primary btn-sm js-pick-asset">${hasBound ? "从素材库更换" : "从素材库挑选"}</button>
        <button type="button" class="btn btn-sm js-upload-replace">${slot.type === "audio" && hasBound ? "上传替换" : "直接上传装配"}</button>
        ${slot.type === "audio" && hasBound ? `<button type="button" class="btn btn-accent btn-sm js-add-variant">+ 追加变体</button>` : ""}
        ${hasBound ? `<button type="button" class="btn btn-ghost btn-sm js-unbind">解绑</button>` : ""}
        ${slot.custom ? `<button type="button" class="btn btn-danger btn-sm js-del-slot" style="margin-left:auto">删坑位</button>` : ""}
      </div>
    </div>

    ${hasBound ? renderSlotTuningSection(slot, params) : ""}

    ${slot.type === "audio" && hasBound ? `
      <div class="inspector-section">
        <h3>
          <span>已绑音频变体 (${bound.length})</span>
          <button type="button" class="btn btn-accent btn-sm js-random-audition">🎲 随机试听</button>
        </h3>
        <div class="mini-list">
          ${bound
            .map(
              (a, i) => `
              <div class="mini-item">
                <div class="mini-item-info">
                  <div class="mini-item-title">#${i + 1} ${escapeHtml(a.name)}</div>
                  <div class="mini-item-sub">${escapeHtml(licenseInfo(a.license).label)} · ${formatDuration(a.meta?.durationSec) || a.meta?.format || ""}</div>
                </div>
                <button type="button" class="btn btn-sm js-preview-variant" data-idx="${i}">听</button>
                <button type="button" class="btn btn-ghost btn-sm js-remove-variant" data-aid="${escapeHtml(a.id)}" title="移除此变体">✕</button>
              </div>`
            )
            .join("")}
        </div>
      </div>
    ` : ""}

    ${hasLegacy ? `
      <div class="inspector-section">
        <h3>游戏现有原资源（只读参考）</h3>
        <div class="muted-note">
          当前路径：<code>${escapeHtml(slot.gameExisting.resPath)}</code><br/>
          版本：${escapeHtml(slot.gameExisting.version || "-")}${slot.gameExisting.author ? ` · 作者：${escapeHtml(slot.gameExisting.author)}` : ""}
          <br/>如需替换为新风格，直接点上方「从素材库挑选」或把新文件拖到左侧卡片上即可。
        </div>
      </div>
    ` : ""}

    <div class="inspector-section">
      <h3>切换历史（反悔药 · ${(slot.history || []).length}）</h3>
      ${(slot.history || []).length
        ? `<div class="mini-list">${slot.history
            .map((h) => {
              const names = h.assetIds
                .map((id) => state.assets.find((a) => a.id === id)?.name || id)
                .join(" + ");
              return `
                <div class="mini-item">
                  <div class="mini-item-info">
                    <div class="mini-item-title">${escapeHtml(names)}</div>
                    <div class="mini-item-sub">${escapeHtml((h.savedAt || "").slice(0, 16).replace("T", " "))}</div>
                  </div>
                  <button type="button" class="btn btn-sm js-restore-hist" data-hid="${escapeHtml(h.id)}">恢复此版</button>
                </div>`;
            })
            .join("")}</div>`
        : `<div class="muted-note">更换素材后，旧方案会自动保存在这里，随时一键切回对比。</div>`
      }
    </div>
  `;

  // Mount live slot preview (with real-time params!)
  const previewHost = els.inspector.querySelector("#slot-preview-host");
  let viewer = null;
  if (hasBound) {
    const first = bound[0];
    const channelUrls = {};
    for (const [ch, rel] of Object.entries(first.files || {})) channelUrls[ch] = mediaUrl(rel);
    if (!channelUrls.albedo && first.file) channelUrls.albedo = mediaUrl(first.file);
    viewer = mountPreviewInto(previewHost, {
      type: slot.type,
      url: mediaUrl(first.file),
      channelUrls,
      params,
      onLoopToggle(nextLoop) {
        const chk = els.inspector.querySelector('[name="loop"]');
        if (chk) chk.checked = nextLoop;
        saveParamsDebounced(slot.id, { loop: nextLoop });
      },
    });
  } else if (hasLegacy) {
    viewer = mountPreviewInto(previewHost, {
      type: slot.type,
      url: slot.gameExisting.previewUrl,
      channelUrls: { albedo: slot.gameExisting.previewUrl },
      params: { ...params, scale: slot.gameExisting.scale ?? params.scale ?? 1.0 },
    });
  } else {
    previewHost.innerHTML = `
      <div class="audio-widget" style="text-align:center;padding:20px">
        <div style="font-size:26px;margin-bottom:4px">${TYPE_META[slot.type]?.icon || "➕"}</div>
        <div class="muted-note">这个坑位目前是空的。点下方按钮从素材库选一个，或直接把文件拖到左侧卡片上。</div>
      </div>`;
  }

  // Wire buttons
  els.inspector.querySelector(".js-pick-asset")?.addEventListener("click", () => showAssetPickerModal(slot, false));
  els.inspector.querySelector(".js-add-variant")?.addEventListener("click", () => showAssetPickerModal(slot, true));
  els.inspector.querySelector(".js-upload-replace")?.addEventListener("click", () => {
    pendingSlotUpload = { slotId: slot.id, append: false };
    els.slotFileInput.value = "";
    els.slotFileInput.click();
  });
  els.inspector.querySelector(".js-unbind")?.addEventListener("click", async () => {
    const data = await unbindSlot(slot.id);
    applyBootstrap(data.bootstrap);
    renderAll();
    toast("已解绑（旧方案保留在切换历史中）");
  });
  els.inspector.querySelector(".js-del-slot")?.addEventListener("click", async () => {
    if (!confirm(`确定删除自定义坑位「${slot.name}」？`)) return;
    const data = await deleteCustomSlot(slot.id);
    applyBootstrap(data.bootstrap);
    state.selectedSlotId = null;
    renderAll();
    toast("已删除自定义坑位");
  });

  // Audio variant actions
  els.inspector.querySelector(".js-random-audition")?.addEventListener("click", () => {
    const urls = bound.map((a) => mediaUrl(a.file));
    auditionRandomVariant(urls, {
      volumeDb: Number(params.volumeDb ?? 0),
      pitchJitter: Number(params.pitchJitter ?? 0.06),
    }).catch(() => toast("音频播放失败", "error"));
  });

  els.inspector.querySelectorAll(".js-preview-variant").forEach((btn) => {
    btn.addEventListener("click", () => {
      const idx = Number(btn.dataset.idx);
      const item = bound[idx];
      if (!item) return;
      mountPreviewInto(previewHost, {
        type: "audio",
        url: mediaUrl(item.file),
        params,
      });
    });
  });

  els.inspector.querySelectorAll(".js-remove-variant").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const removeId = btn.dataset.aid;
      const nextIds = bound.map((a) => a.id).filter((id) => id !== removeId);
      const data = await bindSlot(slot.id, nextIds, { params });
      applyBootstrap(data.bootstrap);
      renderAll();
    });
  });

  // Restore history
  els.inspector.querySelectorAll(".js-restore-hist").forEach((btn) => {
    btn.addEventListener("click", async () => {
      try {
        const data = await restoreSlotHistory(slot.id, btn.dataset.hid);
        applyBootstrap(data.bootstrap);
        renderAll();
        toast("已切换回该历史版本", "success");
      } catch (err) {
        toast(err.message, "error");
      }
    });
  });

  // Wire live tuning controls!
  if (hasBound) wireSlotTuningControls(slot, params, viewer);
}

function renderSlotTuningSection(slot, p) {
  if (slot.type === "model") {
    return `
      <div class="inspector-section">
        <h3>3D 装配微调（实时对照 1.7m 人尺）</h3>
        <div class="form-grid">
          <div class="field">
            <label><span>缩放倍率</span><span class="slider-val js-val-scale">${Number(p.scale ?? 1).toFixed(2)}×</span></label>
            <div class="slider-row">
              <input name="scale" type="range" min="0.01" max="5" step="0.01" value="${Number(p.scale ?? 1)}" />
            </div>
            <div class="action-row">
              <button type="button" class="btn btn-sm js-preset-scale" data-s="0.01">厘米转米 (0.01×)</button>
              <button type="button" class="btn btn-sm js-preset-scale" data-s="0.1">0.1×</button>
              <button type="button" class="btn btn-sm js-preset-scale" data-s="1">1.0×</button>
            </div>
          </div>
          <div class="field">
            <label><span>朝向旋转 (Y 轴)</span><span class="slider-val js-val-rot">${Number(p.rotationY ?? 0)}°</span></label>
            <div class="action-row">
              ${[0, 90, 180, 270]
                .map((deg) => `<button type="button" class="btn btn-sm js-rot-btn ${Number(p.rotationY ?? 0) === deg ? "btn-accent" : ""}" data-deg="${deg}">${deg}°</button>`)
                .join("")}
            </div>
          </div>
          <label class="checkbox-row">
            <input name="groundAlign" type="checkbox" ${p.groundAlign !== false ? "checked" : ""} />
            自动落地（模型底面贴齐地面 Y = 0）
          </label>
        </div>
      </div>`;
  }
  if (slot.type === "material") {
    return `
      <div class="inspector-section">
        <h3>PBR 材质微调</h3>
        <div class="form-grid">
          <div class="field">
            <label><span>世界平铺尺寸</span><span class="slider-val js-val-tile">${Number(p.tileMetres ?? 1).toFixed(2)} m</span></label>
            <div class="slider-row">
              <input name="tileMetres" type="range" min="0.2" max="4.0" step="0.05" value="${Number(p.tileMetres ?? 1)}" />
            </div>
          </div>
          <div class="field">
            <label><span>粗糙度微调</span><span class="slider-val js-val-rough">${Number(p.roughnessAdjust ?? 0).toFixed(2)}</span></label>
            <div class="slider-row">
              <input name="roughnessAdjust" type="range" min="-0.5" max="0.5" step="0.02" value="${Number(p.roughnessAdjust ?? 0)}" />
            </div>
          </div>
          <div class="field-row">
            <div class="field">
              <label>整体色调叠加</label>
              <input name="tint" type="color" value="${escapeHtml(p.tint || "#ffffff")}" style="height:32px;padding:2px" />
            </div>
            <div class="field" style="justify-content:flex-end">
              <button type="button" class="btn btn-sm js-reset-mat">重置默认</button>
            </div>
          </div>
        </div>
      </div>`;
  }
  if (slot.type === "audio") {
    return `
      <div class="inspector-section">
        <h3>音频听感微调（试听实时生效）</h3>
        <div class="form-grid">
          <div class="field">
            <label><span>音量增益</span><span class="slider-val js-val-db">${Number(p.volumeDb ?? 0).toFixed(1)} dB</span></label>
            <div class="slider-row">
              <input name="volumeDb" type="range" min="-24" max="12" step="0.5" value="${Number(p.volumeDb ?? 0)}" />
            </div>
          </div>
          <div class="field">
            <label><span>随机音高微扰（防机械重复）</span><span class="slider-val js-val-pitch">±${Math.round(Number(p.pitchJitter ?? 0.06) * 100)}%</span></label>
            <div class="slider-row">
              <input name="pitchJitter" type="range" min="0" max="0.25" step="0.01" value="${Number(p.pitchJitter ?? 0.06)}" />
            </div>
          </div>
          <div class="field-row">
            <label class="checkbox-row">
              <input name="loop" type="checkbox" ${p.loop ? "checked" : ""} />
              循环播放（环境音）
            </label>
            <label class="checkbox-row">
              <input name="spatial" type="checkbox" ${p.spatial !== false ? "checked" : ""} />
              3D 空间衰减
            </label>
          </div>
        </div>
      </div>`;
  }
  return "";
}

let paramSaveTimer = null;
function saveParamsDebounced(slotId, patch) {
  if (paramSaveTimer) clearTimeout(paramSaveTimer);
  paramSaveTimer = setTimeout(async () => {
    try {
      const data = await updateSlotParams(slotId, patch);
      applyBootstrap(data.bootstrap);
    } catch {}
  }, 260);
}

function wireSlotTuningControls(slot, local, viewer) {
  if (slot.type === "model") {
    const scaleInput = els.inspector.querySelector('[name="scale"]');
    const scaleVal = els.inspector.querySelector(".js-val-scale");
    const rotVal = els.inspector.querySelector(".js-val-rot");
    const groundChk = els.inspector.querySelector('[name="groundAlign"]');

    const push = () => {
      if (viewer) viewer.updateTransform(local);
      saveParamsDebounced(slot.id, local);
    };
    scaleInput?.addEventListener("input", () => {
      local.scale = Number(scaleInput.value);
      scaleVal.textContent = `${local.scale.toFixed(2)}×`;
      push();
    });
    els.inspector.querySelectorAll(".js-preset-scale").forEach((b) => {
      b.addEventListener("click", () => {
        local.scale = Number(b.dataset.s);
        scaleInput.value = String(local.scale);
        scaleVal.textContent = `${local.scale.toFixed(2)}×`;
        push();
      });
    });
    els.inspector.querySelectorAll(".js-rot-btn").forEach((b) => {
      b.addEventListener("click", () => {
        local.rotationY = Number(b.dataset.deg);
        rotVal.textContent = `${local.rotationY}°`;
        els.inspector.querySelectorAll(".js-rot-btn").forEach((x) => x.classList.toggle("btn-accent", x === b));
        push();
      });
    });
    groundChk?.addEventListener("change", () => {
      local.groundAlign = groundChk.checked;
      push();
    });
  } else if (slot.type === "material") {
    const tileIn = els.inspector.querySelector('[name="tileMetres"]');
    const roughIn = els.inspector.querySelector('[name="roughnessAdjust"]');
    const tintIn = els.inspector.querySelector('[name="tint"]');
    const push = () => {
      if (viewer) viewer.updateParams(local);
      saveParamsDebounced(slot.id, local);
    };
    tileIn?.addEventListener("input", () => {
      local.tileMetres = Number(tileIn.value);
      els.inspector.querySelector(".js-val-tile").textContent = `${local.tileMetres.toFixed(2)} m`;
      push();
    });
    roughIn?.addEventListener("input", () => {
      local.roughnessAdjust = Number(roughIn.value);
      els.inspector.querySelector(".js-val-rough").textContent = local.roughnessAdjust.toFixed(2);
      push();
    });
    tintIn?.addEventListener("input", () => {
      local.tint = tintIn.value;
      push();
    });
    els.inspector.querySelector(".js-reset-mat")?.addEventListener("click", () => {
      local.tileMetres = 1.0;
      local.roughnessAdjust = 0.0;
      local.tint = "#ffffff";
      tileIn.value = "1";
      roughIn.value = "0";
      tintIn.value = "#ffffff";
      els.inspector.querySelector(".js-val-tile").textContent = "1.00 m";
      els.inspector.querySelector(".js-val-rough").textContent = "0.00";
      push();
    });
  } else if (slot.type === "audio") {
    const dbIn = els.inspector.querySelector('[name="volumeDb"]');
    const pitchIn = els.inspector.querySelector('[name="pitchJitter"]');
    const loopChk = els.inspector.querySelector('[name="loop"]');
    const spatialChk = els.inspector.querySelector('[name="spatial"]');

    dbIn?.addEventListener("input", () => {
      local.volumeDb = Number(dbIn.value);
      els.inspector.querySelector(".js-val-db").textContent = `${local.volumeDb.toFixed(1)} dB`;
      if (viewer) viewer.setVolumeDb(local.volumeDb);
      saveParamsDebounced(slot.id, local);
    });
    pitchIn?.addEventListener("input", () => {
      local.pitchJitter = Number(pitchIn.value);
      els.inspector.querySelector(".js-val-pitch").textContent = `±${Math.round(local.pitchJitter * 100)}%`;
      saveParamsDebounced(slot.id, local);
    });
    loopChk?.addEventListener("change", () => {
      local.loop = loopChk.checked;
      if (viewer) viewer.setLoop(local.loop);
      saveParamsDebounced(slot.id, local);
    });
    spatialChk?.addEventListener("change", () => {
      local.spatial = spatialChk.checked;
      saveParamsDebounced(slot.id, local);
    });
  }
}

// ---- Modals ----

function showSourcesModal() {
  openModal(`
    <div class="modal-card">
      <div class="modal-header">
        <h2>免费商用安全素材站速查（轻写实拼装推荐）</h2>
        <button class="btn btn-ghost btn-sm" data-close-modal>关闭</button>
      </div>
      <div class="modal-body">
        <div class="muted-note">
          下载好免费贴图 ZIP、GLB 模型或 WAV/OGG 音效后，<b>直接把文件拖进舟渚资产台窗口</b>即可自动归类与预览；记得顺手标上来源协议（推荐优先选 CC0 免署名）。
        </div>
        ${state.recommendedSources
          .map(
            (s) => `
            <div class="source-card">
              <div>
                <h4>${escapeHtml(s.name)} <span class="badge green">${escapeHtml(s.license)}</span></h4>
                <p>${escapeHtml(s.note)}</p>
              </div>
              <a class="btn btn-sm" href="${escapeHtml(s.url)}" target="_blank" rel="noopener">打开网站 ↗</a>
            </div>`
          )
          .join("")}
      </div>
    </div>
  `);
}

function showAssetPickerModal(slot, appendMode = false) {
  const candidates = state.assets.filter(
    (a) => !a.trashed && (a.type === slot.type || (slot.type === "material" && a.type === "image"))
  );
  openModal(`
    <div class="modal-card">
      <div class="modal-header">
        <h2>${appendMode ? "追加音频变体" : "挑选素材装配"} → ${escapeHtml(slot.name)}</h2>
        <button class="btn btn-ghost btn-sm" data-close-modal>关闭</button>
      </div>
      <div class="modal-body">
        <input id="picker-search" type="search" placeholder="搜索可用素材…" style="padding:8px 10px;border:1px solid var(--border);border-radius:8px" />
        <div id="picker-grid" class="picker-grid"></div>
      </div>
      <div class="modal-footer">
        <button type="button" class="btn" id="picker-upload-btn">+ 直接上传本地新文件</button>
        <button type="button" class="btn btn-ghost" data-close-modal>取消</button>
      </div>
    </div>
  `);

  const gridEl = els.modalRoot.querySelector("#picker-grid");
  const searchEl = els.modalRoot.querySelector("#picker-search");

  const renderPicker = () => {
    const q = searchEl.value.trim().toLowerCase();
    const list = candidates.filter((a) => !q || `${a.name} ${a.id} ${(a.tags || []).join(" ")}`.toLowerCase().includes(q));
    if (!list.length) {
      gridEl.innerHTML = `<div class="muted-note" style="grid-column:1/-1;padding:18px;text-align:center">素材库里暂时没有该类型的素材，点下方「直接上传本地新文件」即可一步入库并装配。</div>`;
      return;
    }
    gridEl.innerHTML = list
      .map(
        (a) => `
        <article class="card" data-pick-id="${escapeHtml(a.id)}">
          ${renderLibraryThumb(a)}
          <div class="card-body">
            <div class="card-title">${escapeHtml(a.name)}</div>
            <div class="card-meta"><span>${escapeHtml(licenseInfo(a.license).label.split(" ")[0])}</span></div>
          </div>
        </article>`
      )
      .join("");
    gridEl.querySelectorAll("[data-pick-id]").forEach((c) => {
      c.addEventListener("click", async (e) => {
        if (e.target.closest(".js-card-play")) return;
        try {
          const data = await bindSlot(slot.id, [c.dataset.pickId], { append: appendMode });
          applyBootstrap(data.bootstrap);
          closeModal();
          renderAll();
          toast(appendMode ? "已追加变体" : "已装配到坑位", "success");
        } catch (err) {
          toast(err.message, "error");
        }
      });
    });
    gridEl.querySelectorAll(".js-card-play").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        toggleQuickAudio(btn.dataset.url, btn);
      });
    });
  };
  searchEl.addEventListener("input", renderPicker);
  renderPicker();

  els.modalRoot.querySelector("#picker-upload-btn").addEventListener("click", () => {
    closeModal();
    pendingSlotUpload = { slotId: slot.id, append: appendMode };
    els.slotFileInput.value = "";
    els.slotFileInput.click();
  });
}

function showAssignAssetToSlotModal(asset) {
  const matchingSlots = state.slots.filter(
    (s) => s.type === asset.type || (s.type === "material" && asset.type === "image")
  );
  openModal(`
    <div class="modal-card">
      <div class="modal-header">
        <h2>把「${escapeHtml(asset.name)}」装配到哪个坑位？</h2>
        <button class="btn btn-ghost btn-sm" data-close-modal>关闭</button>
      </div>
      <div class="modal-body">
        <input id="slot-pick-search" type="search" placeholder="搜索坑位名称或 ID…" style="padding:8px 10px;border:1px solid var(--border);border-radius:8px" />
        <div id="slot-pick-list" class="mini-list" style="max-height:360px;overflow-y:auto"></div>
      </div>
    </div>
  `);
  const listEl = els.modalRoot.querySelector("#slot-pick-list");
  const searchEl = els.modalRoot.querySelector("#slot-pick-search");
  const draw = () => {
    const q = searchEl.value.trim().toLowerCase();
    const list = matchingSlots.filter((s) => !q || `${s.name} ${s.id} ${s.group}`.toLowerCase().includes(q));
    listEl.innerHTML = list
      .map(
        (s) => `
        <div class="mini-item">
          <div class="mini-item-info">
            <div class="mini-item-title">${escapeHtml(s.name)} <span class="badge ${STATUS_META[s.status]?.badge || "gray"}">${STATUS_META[s.status]?.label || s.status}</span></div>
            <div class="mini-item-sub">${escapeHtml(s.id)} · ${escapeHtml(s.group)}</div>
          </div>
          <button type="button" class="btn btn-accent btn-sm js-do-bind" data-sid="${escapeHtml(s.id)}">装配</button>
        </div>`
      )
      .join("");
    listEl.querySelectorAll(".js-do-bind").forEach((b) => {
      b.addEventListener("click", async () => {
        try {
          const data = await bindSlot(b.dataset.sid, [asset.id]);
          applyBootstrap(data.bootstrap);
          closeModal();
          renderAll();
          toast("已装配到游戏坑位", "success");
        } catch (err) {
          toast(err.message, "error");
        }
      });
    });
  };
  searchEl.addEventListener("input", draw);
  draw();
}

function showNewSlotModal() {
  openModal(`
    <div class="modal-card" style="max-width:460px">
      <div class="modal-header">
        <h2>新建游戏坑位</h2>
        <button class="btn btn-ghost btn-sm" data-close-modal>关闭</button>
      </div>
      <form id="new-slot-form" class="modal-body">
        <div class="field">
          <label>资源类型</label>
          <select name="type">
            <option value="audio">🔊 音频（音效 / 环境音）</option>
            <option value="material">🧱 PBR 材质</option>
            <option value="model">📦 3D 模型</option>
            <option value="image">🖼 2D 图片 / 图标</option>
          </select>
        </div>
        <div class="field">
          <label>中文名称</label>
          <input name="name" type="text" required placeholder="例如：水车木轴吱呀声 / 水磨坊建筑" />
        </div>
        <div class="field">
          <label>坑位 ID（留空则自动生成）</label>
          <input name="id" type="text" placeholder="例如：audio.sfx.waterwheel 或 model.prop.waterwheel" />
        </div>
        <div class="field">
          <label>所属分组</label>
          <input name="group" type="text" value="自定义槽位" />
        </div>
        <div class="field">
          <label>用途说明（可选）</label>
          <input name="description" type="text" placeholder="说明哪里会用到它" />
        </div>
      </form>
      <div class="modal-footer">
        <button type="button" class="btn btn-ghost" data-close-modal>取消</button>
        <button type="button" class="btn btn-primary" id="submit-new-slot">创建坑位</button>
      </div>
    </div>
  `);
  els.modalRoot.querySelector("#submit-new-slot").addEventListener("click", async () => {
    const form = els.modalRoot.querySelector("#new-slot-form");
    const fd = new FormData(form);
    if (!String(fd.get("name") || "").trim()) {
      toast("请先填写中文名称", "error");
      return;
    }
    try {
      const data = await createCustomSlot({
        type: fd.get("type"),
        name: fd.get("name"),
        id: fd.get("id"),
        group: fd.get("group"),
        description: fd.get("description"),
      });
      applyBootstrap(data.bootstrap);
      state.selectedSlotId = data.slot.id;
      closeModal();
      renderAll();
      toast("新坑位已创建", "success");
    } catch (err) {
      toast(err.message, "error");
    }
  });
}

async function showSyncModal() {
  let plan;
  try {
    plan = await fetchSyncPreview();
  } catch (err) {
    toast(err.message, "error");
    return;
  }

  openModal(`
    <div class="modal-card">
      <div class="modal-header">
        <h2>同步到游戏（附版权体检）</h2>
        <button class="btn btn-ghost btn-sm" data-close-modal>关闭</button>
      </div>
      <div class="modal-body">
        <div class="mini-item">
          <div>
            <div class="mini-item-title">即将导出 ${plan.totalBoundSlots} 个已装配坑位</div>
            <div class="mini-item-sub">
              2D: ${plan.countsByType.image || 0} · PBR 材质: ${plan.countsByType.material || 0} · 3D 模型: ${plan.countsByType.model || 0} · 音频: ${plan.countsByType.audio || 0}
            </div>
          </div>
          <span class="badge teal">只导出已装配文件</span>
        </div>

        ${plan.unsafeItems.length ? `
          <div class="source-card" style="border-color:#fecaca;background:#fff5f5">
            <div>
              <h4 style="color:var(--red)">⚠️ 版权提示：包含 ${plan.unsafeItems.length} 项“临时占位 / 待核对”素材</h4>
              <p>${plan.unsafeItems.map((x) => `${escapeHtml(x.slotName)}（${escapeHtml(x.assetName)} · ${escapeHtml(x.license)}）`).join("、")}。本地调试没问题，正式发布前记得替换掉。</p>
            </div>
          </div>
        ` : `<div class="muted-note">✅ 版权体检通过：所有已装配素材均已标明商用安全来源。</div>`}

        ${plan.creditItems.length ? `
          <div>
            <div class="section-label" style="padding:0 0 6px">将自动写入 game/assets/CREDITS.md 的署名清单（${plan.creditItems.length} 项）</div>
            <div class="mini-list">
              ${plan.creditItems
                .map((c) => `<div class="mini-item"><span>${escapeHtml(c.assetName)} · ${escapeHtml(c.author)}</span><span class="badge amber">${escapeHtml(c.license)}</span></div>`)
                .join("")}
            </div>
          </div>
        ` : ""}

        <label class="checkbox-row">
          <input type="checkbox" checked disabled />
          导出统一清单到 <code>game/assets/manifest.json</code> 与 <code>CREDITS.md</code>（零影响现有代码）
        </label>

        <label class="checkbox-row">
          <input id="chk-legacy-sync" type="checkbox" />
          同时增量更新旧版 <code>game/art/bindings.json</code> / <code>model-bindings.json</code>（可选，共 ${plan.legacyEligibleCount} 项符合；会先自动备份原文件）
        </label>
      </div>
      <div class="modal-footer">
        <button type="button" class="btn btn-ghost" data-close-modal>取消</button>
        <button type="button" class="btn btn-accent" id="confirm-sync-btn" ${plan.totalBoundSlots === 0 ? "disabled" : ""}>立即同步到游戏</button>
      </div>
    </div>
  `);

  els.modalRoot.querySelector("#confirm-sync-btn")?.addEventListener("click", async (e) => {
    e.target.disabled = true;
    e.target.textContent = "同步中…";
    try {
      const writeLegacy = Boolean(els.modalRoot.querySelector("#chk-legacy-sync")?.checked);
      const data = await executeSync(writeLegacy);
      applyBootstrap(data.bootstrap);
      closeModal();
      renderAll();
      toast(`同步完成：导出 ${data.summary.exportedSlots} 个坑位、${data.summary.copiedFiles} 个文件`, "success");
    } catch (err) {
      toast(err.message, "error");
      e.target.disabled = false;
      e.target.textContent = "立即同步到游戏";
    }
  });
}

// ---- Uploads & Global Drag/Drop ----

async function handleUploadFiles(files, opts = {}) {
  if (!files || !files.length) return;
  try {
    const data = await uploadAssets(files, opts);
    applyBootstrap(data.bootstrap);
    if (!opts.bindSlotId && data.created?.length) {
      state.selectedAssetId = data.created[0].id;
    }
    renderAll();
    const count = data.created?.length || 0;
    toast(
      opts.bindSlotId
        ? `已导入并装配 ${count} 个素材`
        : `已导入 ${count} 个素材到素材库`,
      "success"
    );
  } catch (err) {
    toast(err.message, "error");
  }
}

let dragDepth = 0;
window.addEventListener("dragenter", (e) => {
  if (!e.dataTransfer?.types?.includes("Files")) return;
  dragDepth++;
  els.dropOverlay.classList.remove("hidden");
});
window.addEventListener("dragleave", (e) => {
  if (!e.dataTransfer?.types?.includes("Files")) return;
  dragDepth = Math.max(0, dragDepth - 1);
  if (dragDepth === 0) els.dropOverlay.classList.add("hidden");
});
window.addEventListener("dragover", (e) => {
  if (e.dataTransfer?.types?.includes("Files")) e.preventDefault();
});
window.addEventListener("drop", async (e) => {
  if (!e.dataTransfer?.types?.includes("Files")) return;
  e.preventDefault();
  dragDepth = 0;
  els.dropOverlay.classList.add("hidden");
  const files = [...(e.dataTransfer.files || [])];
  if (files.length) {
    await handleUploadFiles(files);
  }
});

// ---- Top Events & Init ----

function switchTab(next) {
  state.tab = next;
  state.typeFilter = "all";
  renderAll();
}

function renderAll() {
  renderHeaderAndSidebar();
  renderGrid();
  renderInspector();
}

els.tabLibrary.addEventListener("click", () => switchTab("library"));
els.tabSlots.addEventListener("click", () => switchTab("slots"));
els.btnSources.addEventListener("click", showSourcesModal);
els.btnImport.addEventListener("click", () => {
  els.globalFileInput.value = "";
  els.globalFileInput.click();
});
els.btnSync.addEventListener("click", showSyncModal);
els.btnNewSlot.addEventListener("click", showNewSlotModal);

els.searchInput.addEventListener("input", () => {
  state.search = els.searchInput.value;
  renderGrid();
});

window.addEventListener("keydown", (e) => {
  if (e.key === "/" && !["INPUT", "TEXTAREA", "SELECT"].includes(document.activeElement?.tagName)) {
    e.preventDefault();
    els.searchInput.focus();
  } else if (e.key === "Escape" && !els.modalRoot.classList.contains("hidden")) {
    closeModal();
  }
});

els.globalFileInput.addEventListener("change", async () => {
  const files = [...(els.globalFileInput.files || [])];
  if (files.length) await handleUploadFiles(files);
});

els.slotFileInput.addEventListener("change", async () => {
  const files = [...(els.slotFileInput.files || [])];
  if (files.length && pendingSlotUpload) {
    await handleUploadFiles(files, {
      bindSlotId: pendingSlotUpload.slotId,
      append: pendingSlotUpload.append,
    });
  }
  pendingSlotUpload = null;
});

els.attachFileInput.addEventListener("change", async () => {
  const files = [...(els.attachFileInput.files || [])];
  if (files.length && pendingAttachAssetId) {
    try {
      const data = await attachToAsset(pendingAttachAssetId, files);
      applyBootstrap(data.bootstrap);
      renderAll();
      toast("附挂文件成功", "success");
    } catch (err) {
      toast(err.message, "error");
    }
  }
  pendingAttachAssetId = null;
});

async function init() {
  try {
    const data = await fetchBootstrap();
    applyBootstrap(data);
    renderAll();
  } catch (err) {
    els.contentSummary.textContent = `初始化失败：${err.message}`;
    toast(err.message, "error");
  }
}

init();
