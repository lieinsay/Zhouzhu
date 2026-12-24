(() => {
  let activeSlug = null;

  const $ = (sel) => document.querySelector(sel);
  const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

  function setStatus(text, isErr = false) {
    const el = $("#status-banner");
    el.textContent = text;
    el.className = "badge " + (isErr ? "err" : "ok");
  }

  async function api(method, path, body) {
    const opt = { method, headers: {} };
    if (body !== undefined) {
      opt.headers["Content-Type"] = "application/json";
      opt.body = JSON.stringify(body);
    }
    const resp = await fetch(path, opt);
    const data = await resp.json();
    if (!resp.ok) throw new Error(data.error || `HTTP ${resp.status}`);
    return data;
  }

  async function refreshWorlds() {
    const data = await api("GET", "/api/worlds");
    const list = $("#world-list");
    list.innerHTML = "";
    if (!data.worlds.length) {
      list.innerHTML = '<li class="muted">暂无世界实例</li>';
      return;
    }
    for (const w of data.worlds) {
      const li = document.createElement("li");
      li.className = w.slug === activeSlug ? "active" : "";
      if (w.error) {
        li.innerHTML = `<strong>${esc(w.slug)}</strong><span class="small err-text">${esc(w.error)}</span>`;
      } else {
        const tag = w.is_experiment ? " [实验]" : "";
        li.innerHTML = `<strong>${esc(w.display_name)}${tag}</strong><span class="small">${esc(w.slug)} · rev-${w.revision} · 第 ${Number(w.world_time_days).toFixed(1)} 天</span>`;
      }
      li.addEventListener("click", () => selectWorld(w.slug));
      list.appendChild(li);
    }
  }

  async function selectWorld(slug) {
    activeSlug = slug;
    const data = await api("GET", `/api/worlds/${encodeURIComponent(slug)}`);
    renderDetail(data);
    await refreshWorlds();
  }

  function renderDetail(d) {
    $("#empty-state").classList.add("hidden");
    $("#detail-panel").classList.remove("hidden");
    const m = d.manifest;
    $("#d-name").textContent = `${m.world.display_name} (${d.slug})`;
    $("#d-rev").textContent = `rev-${d.current_revision}`;
    const missing = (m.missing_fields || []).join(", ") || "无";
    $("#d-identity").innerHTML = [
      ["GenesisId", m.genesis.fingerprint],
      ["WorldId", m.world.id],
      ["种子 / 格式", `${m.genesis.spec.seed_dec} / ${m.genesis.spec.natural_format}`],
      ["权威时间", `第 ${Number(d.world_time_days).toFixed(3)} 天 (${d.world_time_us} us)`],
      ["逻辑摘要", d.logical_digest],
      ["缺失字段标注", missing],
    ].map(([k, v]) => `<div><div class="kv-k">${esc(k)}</div><div class="kv-v mono">${esc(v)}</div></div>`).join("");

    const s = d.state;
    const stRows = [];
    for (const [isl, items] of Object.entries(s.island_stocks || {})) {
      for (const [item, qty] of Object.entries(items || {})) {
        stRows.push(`<tr><td>${esc(isl)}</td><td>${esc(item)}</td><td>${esc(qty)}</td></tr>`);
      }
    }
    $("#t-stocks tbody").innerHTML = stRows.join("") || '<tr><td colspan="3" class="muted">空</td></tr>';

    const trRows = (s.transits || []).map((t) =>
      `<tr><td>${t.transit_id}</td><td>${t.origin.group_node}:${t.origin.island_id} → ${t.dest.group_node}:${t.dest.island_id}</td><td>${esc(t.item_id)} × ${t.amount}</td><td>${(t.arrive_us / 86400e6).toFixed(2)}</td></tr>`
    );
    $("#t-transits tbody").innerHTML = trRows.join("") || '<tr><td colspan="4" class="muted">无在途货物</td></tr>';

    const entRows = (s.entities || []).map((e) => {
      const stk = Object.entries(e.stocks || {}).map(([k, v]) => `${k}:${v}`).join(", ");
      const info = [e.tombstoned ? "已墓碑" : "", e.holder_entity_id !== "0000000000000000" ? `持有者=${e.holder_entity_id}` : "", stk].filter(Boolean).join(" / ");
      return `<tr><td class="mono">${esc(e.entity_id_dec)}</td><td>${esc(e.kind)}</td><td>${e.location.group_node}:${e.location.island_id}</td><td>${esc(info || "-")}</td></tr>`;
    });
    $("#t-entities tbody").innerHTML = entRows.join("") || '<tr><td colspan="4" class="muted">无实体</td></tr>';

    const ptRows = Object.entries(s.partition_blobs || {}).map(([k, sha]) =>
      `<tr><td>${esc(k)}</td><td class="mono">${esc(sha.slice(0, 16))}…</td></tr>`
    );
    $("#t-partitions tbody").innerHTML = ptRows.join("") || '<tr><td colspan="2" class="muted">无分区</td></tr>';

    const modRows = Object.entries(s.module_records || {}).map(([k, mr]) => {
      const scope = `${mr.scope.kind}${mr.scope.kind === "island" ? `(${mr.scope.group_node}:${mr.scope.island_id})` : (mr.scope.custom_id ? `(${mr.scope.custom_id})` : "")}`;
      const dep = mr.dependency_digest ? `${mr.dependency_digest.slice(0, 10)}…` : "-";
      return `<tr><td>${esc(mr.module_id)}</td><td>${esc(scope)}</td><td>${esc(mr.codec_id)} v${mr.schema_version}</td><td class="mono">${esc(dep)}</td><td>${(mr.settled_at_us / 86400e6).toFixed(2)}</td><td>${mr.payload_bytes}</td></tr>`;
    });
    $("#t-modules tbody").innerHTML = modRows.join("") || '<tr><td colspan="6" class="muted">暂无模块存档记录</td></tr>';

    const cmRows = (d.commits || []).slice().reverse().map((c) =>
      `<tr><td>rev-${c.revision}</td><td>${Number(c.world_time_days).toFixed(2)}</td><td>${esc(c.commit_note)}</td><td class="mono">${esc((c.logical_digest || "").slice(0, 16))}…</td></tr>`
    );
    $("#t-commits tbody").innerHTML = cmRows.join("");
  }

  function showCheck(title, html) {
    $("#check-panel").classList.remove("hidden");
    $("#check-title").textContent = title;
    $("#check-body").innerHTML = html;
  }

  async function runAction(label, fn) {
    try {
      setStatus(`执行中：${label}`);
      await fn();
      setStatus(`完成：${label}`);
    } catch (err) {
      setStatus(err.message, true);
    }
  }

  $("#create-form").addEventListener("submit", (e) => {
    e.preventDefault();
    runAction("创建世界", async () => {
      const slug = $("#c-slug").value.trim();
      const name = $("#c-name").value.trim();
      const seed = Number($("#c-seed").value);
      const data = await api("POST", "/api/worlds", { slug, name, seed });
      activeSlug = data.slug;
      renderDetail(data);
      await refreshWorlds();
    });
  });

  $("#btn-refresh").addEventListener("click", () => runAction("刷新列表", refreshWorlds));
  $("#btn-close-check").addEventListener("click", () => $("#check-panel").classList.add("hidden"));

  document.querySelectorAll("[data-quick]").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!activeSlug) return setStatus("请先选择世界", true);
      const action = btn.dataset.quick;
      runAction(btn.textContent, async () => {
        if (action === "init-transfer") {
          await api("POST", `/api/worlds/${activeSlug}/op`, { kind: "set_stock", params: { island: { group_node: 6068, island_id: 0 }, item_id: "millet", delta: 10, note: "甲岛备货10份" } });
          await api("POST", `/api/worlds/${activeSlug}/op`, { kind: "add_forward_rule", params: { rule_id: "hub_b_forward", hub: { group_node: 6068, island_id: 1 }, next_dest: { group_node: 6068, island_id: 2 }, item_id: "millet", keep_amount: 6, leg_seconds: 86400, note: "乙岛留6转4规则" } });
          await api("POST", `/api/worlds/${activeSlug}/op`, { kind: "set_stock", params: { island: { group_node: 6068, island_id: 0 }, item_id: "iron_ore", delta: 20, note: "甲岛矿点20份" } });
        } else if (action === "ship-10") {
          await api("POST", `/api/worlds/${activeSlug}/op`, { kind: "ship_cargo", params: { origin: { group_node: 6068, island_id: 0 }, dest: { group_node: 6068, island_id: 1 }, item_id: "millet", amount: 10, leg_seconds: 86400, note: "甲→乙发运10份" } });
        } else if (action === "mine-chest") {
          await api("POST", `/api/worlds/${activeSlug}/op`, { kind: "mine_and_store", params: { island: { group_node: 6068, island_id: 0 }, item_id: "iron_ore", amount: 5, note: "原子挖矿入箱" } });
        } else if (action === "visit-b") {
          await api("POST", `/api/worlds/${activeSlug}/op`, { kind: "mark_visited", params: { island: { group_node: 6068, island_id: 1 }, natural_detail_generated: true, scene_loaded: true, note: "首访乙岛" } });
        }
        await selectWorld(activeSlug);
      });
    });
  });

  document.querySelectorAll("[data-adv]").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (!activeSlug) return setStatus("请先选择世界", true);
      const days = Number(btn.dataset.adv);
      runAction(`推进 +${days} 天`, async () => {
        const d = await api("POST", `/api/worlds/${activeSlug}/advance`, { days });
        renderDetail(d);
        await refreshWorlds();
      });
    });
  });

  $("#btn-fork").addEventListener("click", () => {
    if (!activeSlug) return setStatus("请先选择世界", true);
    const newSlug = `${activeSlug}-exp-${Date.now().toString().slice(-4)}`;
    runAction("派生实验副本", async () => {
      const d = await api("POST", `/api/worlds/${activeSlug}/fork`, { new_slug: newSlug, name: `${activeSlug}-实验副本` });
      activeSlug = d.slug;
      renderDetail(d);
      await refreshWorlds();
    });
  });

  $("#btn-eq").addEventListener("click", () => runAction("三路径等价对拍", async () => {
    const r = await api("POST", "/api/checks/equivalence", {});
    const rows = r.checkpoints.map((c) => `<tr><td>${esc(c.label)}</td><td>${c.stock_a}/${c.stock_b}/${c.stock_c}</td><td>${c.in_transit}</td><td>${c.match ? "一致" : "分歧"}</td></tr>`).join("");
    showCheck("跨岛转运三路径等价对拍", `<p class="${r.consistent ? "ok-text" : "err-text"}">${esc(r.summary)}</p><table><thead><tr><th>时刻</th><th>甲/乙/丙</th><th>在途</th><th>结论</th></tr></thead><tbody>${rows}</tbody></table>`);
  }));

  $("#btn-faults").addEventListener("click", () => runAction("6 环节故障注入", async () => {
    const r = await api("POST", "/api/checks/faults", {});
    const rows = r.cases.map((c) => `<tr><td>${esc(c.fault_name)}</td><td>${c.passed ? "通过" : "失败"}</td><td>${c.rolled_back_to_prev ? "回退旧版" : (c.recovered_to_new_complete ? "前滚完整新版" : "-")}</td><td>${c.readonly_reopen_untouched ? "只读无损" : "-"}</td></tr>`).join("");
    showCheck(`6 环节故障注入 (${r.passed_count}/${r.total_count})`, `<table><thead><tr><th>故障点</th><th>结果</th><th>恢复状态</th><th>只读重开</th></tr></thead><tbody>${rows}</tbody></table>`);
  }));

  $("#btn-modpersist").addEventListener("click", () => runAction("多模块序列化与 2PC 验收", async () => {
    const r = await api("POST", "/api/checks/module-persistence", {});
    const rows = r.items.map((it) => `<tr><td>${esc(it.name)}</td><td>${it.passed ? "通过" : "失败"}</td><td>${esc(it.detail)}</td></tr>`).join("");
    showCheck(`多模块序列化与 2PC 验收 (${r.passed_count}/${r.total_count})`, `<table><thead><tr><th>检查项</th><th>结果</th><th>说明</th></tr></thead><tbody>${rows}</tbody></table>`);
  }));

  $("#btn-seed42").addEventListener("click", () => runAction("只读校验 seed42", async () => {
    const r = await api("POST", "/api/checks/seed42", {});
    showCheck("正式发布包 seed42 天然基线（只读）", `<pre class="mono">${esc(JSON.stringify(r, null, 2))}</pre>`);
  }));

  $("#btn-migrate").addEventListener("click", () => runAction("旧档迁移演示", async () => {
    const r = await api("POST", "/api/checks/migrate-demo", {});
    showCheck("旧存档只读副本迁移演示", `<p class="${r.source_untouched ? "ok-text" : "err-text"}">原档 SHA-256 校验：${r.source_untouched ? "100% 未变" : "异常"}</p><pre class="mono">${esc(JSON.stringify(r, null, 2))}</pre>`);
  }));

  async function boot() {
    await refreshWorlds();
    const params = new URLSearchParams(window.location.search);
    const worldSlug = params.get("world");
    if (worldSlug) {
      await selectWorld(worldSlug);
    }
    const check = params.get("check");
    if (check === "eq") {
      $("#btn-eq").click();
    } else if (check === "faults") {
      $("#btn-faults").click();
    } else if (check === "modpersist") {
      $("#btn-modpersist").click();
    }
  }

  boot().catch((e) => setStatus(e.message, true));
})();
