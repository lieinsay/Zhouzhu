// Thin REST API wrapper for Zhouzhu Asset Hub

async function handleJson(res) {
  const data = await res.json().catch(() => ({}));
  if (!res.ok) {
    throw new Error(data.error || `请求失败 (${res.status})`);
  }
  return data;
}

export async function fetchBootstrap() {
  return handleJson(await fetch("/api/bootstrap"));
}

export async function uploadAssets(files, opts = {}) {
  const form = new FormData();
  for (const file of files) {
    form.append("files", file, file.name);
  }
  if (opts.mode) form.append("mode", opts.mode);
  if (opts.name) form.append("name", opts.name);
  if (opts.license) form.append("license", opts.license);
  if (opts.author) form.append("author", opts.author);
  if (opts.sourceUrl) form.append("sourceUrl", opts.sourceUrl);
  if (opts.stage) form.append("stage", opts.stage);
  if (opts.tags) form.append("tags", opts.tags);
  if (opts.notes) form.append("notes", opts.notes);
  if (opts.bindSlotId) form.append("bindSlotId", opts.bindSlotId);
  if (opts.append) form.append("append", "1");

  return handleJson(await fetch("/api/assets/upload", { method: "POST", body: form }));
}

export async function attachToAsset(assetId, files, role = "auto") {
  const form = new FormData();
  for (const file of files) {
    form.append("files", file, file.name);
  }
  form.append("role", role);
  return handleJson(
    await fetch(`/api/assets/${encodeURIComponent(assetId)}/attach`, { method: "POST", body: form })
  );
}

export async function updateAsset(assetId, patch) {
  return handleJson(
    await fetch(`/api/assets/${encodeURIComponent(assetId)}`, {
      method: "PATCH",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(patch),
    })
  );
}

export async function trashAsset(assetId, restore = false) {
  const action = restore ? "restore" : "trash";
  return handleJson(
    await fetch(`/api/assets/${encodeURIComponent(assetId)}/${action}`, { method: "POST" })
  );
}

export async function deleteAssetPermanently(assetId) {
  return handleJson(
    await fetch(`/api/assets/${encodeURIComponent(assetId)}`, { method: "DELETE" })
  );
}

export async function createCustomSlot(payload) {
  return handleJson(
    await fetch("/api/slots", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
    })
  );
}

export async function deleteCustomSlot(slotId) {
  return handleJson(
    await fetch(`/api/slots/${encodeURIComponent(slotId)}`, { method: "DELETE" })
  );
}

export async function bindSlot(slotId, assetIds, opts = {}) {
  return handleJson(
    await fetch(`/api/slots/${encodeURIComponent(slotId)}/bind`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        assetIds,
        params: opts.params,
        append: Boolean(opts.append),
      }),
    })
  );
}

export async function updateSlotParams(slotId, params) {
  return handleJson(
    await fetch(`/api/slots/${encodeURIComponent(slotId)}/params`, {
      method: "PATCH",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ params }),
    })
  );
}

export async function unbindSlot(slotId) {
  return handleJson(
    await fetch(`/api/slots/${encodeURIComponent(slotId)}/unbind`, { method: "POST" })
  );
}

export async function restoreSlotHistory(slotId, historyId) {
  return handleJson(
    await fetch(`/api/slots/${encodeURIComponent(slotId)}/restore-history`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ historyId }),
    })
  );
}

export async function fetchSyncPreview() {
  return handleJson(await fetch("/api/sync/preview"));
}

export async function executeSync(writeLegacyArt = false) {
  return handleJson(
    await fetch("/api/sync", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ writeLegacyArt }),
    })
  );
}
