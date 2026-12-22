// Centralized UI state & formatting helpers

export const TYPE_META = {
  image: { label: "2D 图片", icon: "🖼" },
  material: { label: "PBR 材质", icon: "🧱" },
  model: { label: "3D 模型", icon: "📦" },
  audio: { label: "音频", icon: "🔊" },
};

export const STATUS_META = {
  empty: { label: "缺素材", badge: "red" },
  placeholder: { label: "临时占位", badge: "amber" },
  free_kitbash: { label: "免费过渡", badge: "blue" },
  polished: { label: "正式精修", badge: "teal" },
  game_legacy: { label: "游戏原资源", badge: "gray" },
};

export const state = {
  tab: "library", // "library" | "slots"
  assets: [],
  slots: [],
  licenses: [],
  stages: [],
  recommendedSources: [],
  lastSync: null,
  libraryDir: "",

  search: "",
  typeFilter: "all", // "all" | "image" | "material" | "model" | "audio"
  libraryStageFilter: "active", // "active" | "placeholder" | "free_kitbash" | "polished" | "trashed"
  libraryLicenseFilter: "all", // "all" | "safe" | "needs_credit" | "unsafe"
  slotStatusFilter: "all", // "all" | "empty" | "free_kitbash" | "placeholder" | "game_legacy" | "polished"
  slotGroupFilter: "all",
  viewMode: "card", // "card" | "list"
  expandedGroups: {}, // { [groupName]: boolean }

  selectedAssetId: null,
  selectedSlotId: null,
  previewBg: "checker",
};

export function applyBootstrap(data) {
  state.assets = data.assets || [];
  state.slots = data.slots || [];
  state.licenses = data.licenses || [];
  state.stages = data.stages || [];
  state.recommendedSources = data.recommendedSources || [];
  state.lastSync = data.lastSync || null;
  state.libraryDir = data.libraryDir || "";
}

export function licenseInfo(licenseId) {
  return (
    state.licenses.find((l) => l.id === licenseId) || {
      id: licenseId || "unknown",
      label: "待核对版权",
      safe: false,
      needsCredit: false,
    }
  );
}

export function licenseBadgeClass(licenseId) {
  if (licenseId === "cc0" || licenseId === "custom_safe") return "green";
  if (licenseId === "original") return "teal";
  if (licenseId === "cc_by") return "amber";
  return "red";
}

export function stageLabel(stageId) {
  const found = state.stages.find((s) => s.id === stageId);
  return found ? found.label : stageId || "免费过渡";
}

export function mediaUrl(relPath) {
  if (!relPath) return "";
  return "/media/" + relPath.split("/").map(encodeURIComponent).join("/");
}

export function formatBytes(bytes) {
  if (!bytes || bytes <= 0) return "";
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MB`;
}

export function formatDuration(sec) {
  if (sec === undefined || sec === null || Number.isNaN(Number(sec))) return "";
  const s = Math.max(0, Number(sec));
  const mins = Math.floor(s / 60);
  const rem = s - mins * 60;
  return mins > 0 ? `${mins}:${rem.toFixed(1).padStart(4, "0")}` : `${rem.toFixed(2)}s`;
}

export function escapeHtml(str) {
  return String(str ?? "")
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;")
    .replace(/'/g, "&#39;");
}

export function assetUsageMap() {
  const map = new Map();
  for (const slot of state.slots) {
    if (!slot.boundAssets) continue;
    for (const a of slot.boundAssets) {
      if (!map.has(a.id)) map.set(a.id, []);
      map.get(a.id).push(slot);
    }
  }
  return map;
}
