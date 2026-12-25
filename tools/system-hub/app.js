"use strict";
const $ = id => document.getElementById(id);
const paths = {
  nature: '<circle cx="17.5" cy="5" r="2.3"/><path d="M2 18 9 5l5 9 3-5 5 9zM6.8 9.3l2.1 1.8 2.4-1.6M3 21h18"/>',
  water: '<path d="M5 14C4 10 9 6 12 2c3 4 8 8 7 12M2 15q2.5-2 5 0t5 0 5 0 5 0M2 20q2.5-2 5 0t5 0 5 0 5 0"/>',
  "world-data": '<ellipse cx="12" cy="5.5" rx="8.5" ry="3.5"/><path d="M3.5 5.5v13c0 4.6 17 4.6 17 0v-13m-17 6.5c0 4.6 17 4.6 17 0M7 11v.1m0 6.5v.1"/>',
  system: '<path d="m12 2 10 5-10 5L2 7zm-10 10 10 5 10-5M2 17l10 5 10-5"/>',
  play: '<path d="m6 4 13 8-13 8z"/>',
  stop: '<rect x="5" y="5" width="14" height="14" rx="2"/>',
  restart: '<path d="M3 10a9 9 0 1 1 2 8M3 4v6h6"/>',
  refresh: '<path d="M3 10a9 9 0 0 1 15-5l3 3m0-5v5h-5M21 14a9 9 0 0 1-15 5l-3-3m0 5v-5h5"/>',
  history: '<path d="M3 10a9 9 0 1 1 2 8M3 4v6h6m3-3v5l3 2"/>',
  log: '<path d="M13 3H5v18h14V9zM13 3v6h6M9 13h6m-6 4h4"/>',
  open: '<path d="M6 18 18 6M6 6h12v12"/>',
  power: '<path d="M12 2v10M6 5a9 9 0 1 0 12 0"/>',
  tune: '<path d="M3 7h4m4 0h10M3 17h10m4 0h4"/><circle cx="9" cy="7" r="2.3"/><circle cx="15" cy="17" r="2.3"/>',
  close: '<path d="m5 5 14 14M5 19 19 5"/>'
};
function icon(name) {
  const temp = document.createElement("template");
  const shape = Object.hasOwn(paths, name) ? paths[name] : paths.system;
  temp.innerHTML = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.85" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">' + shape + '</svg>';
  return temp.content.firstChild;
}
document.querySelectorAll("[data-icon]").forEach(e => e.replaceWith(icon(e.dataset.icon)));
const labels = {stopped:"未启动", running:"运行中", external:"外部运行", conflict:"端口冲突",
  starting:"启动中", stopping:"停止中", failed:"启动失败", unhealthy:"未响应", missing:"缺少依赖"};
const verbs = {start:"启动", restart:"重启", stop:"停止"};
const online = s => ["running","external"].includes(s.state);
const transitional = s => ["starting","stopping"].includes(s.state);
const canStart = s => ["stopped","failed"].includes(s.state);
const hasIssue = s => !online(s) && !transitional(s) && s.state !== "stopped";
let services = [], groups = [], current = "", editing = "", activeLog = "";
let busy = false, connected = false, closed = false, version = 0, timer, poll;
const storageKey = "zhouzhu.system-hub.groups.v1";
try {
  const saved = JSON.parse(localStorage.getItem(storageKey));
  if (Array.isArray(saved)) groups = saved.filter(g => g && typeof g.name === "string" && Array.isArray(g.ids));
} catch { /* 无存储权限时仍可管理服务。 */ }

function toast(message, bad = false) {
  const box = $("toast");
  box.textContent = message;
  box.hidden = false;
  box.classList.toggle("bad", bad);
  clearTimeout(timer);
  timer = setTimeout(() => box.hidden = true, bad ? 6500 : 3000);
}
async function api(path, body) {
  const response = await fetch(path, body ? {
    method:"POST", headers:{"Content-Type":"application/json"}, body:JSON.stringify(body)
  } : {});
  const data = await response.json();
  if (!response.ok || data.error) throw Error(data.error || "请求失败");
  return data;
}
function duration(seconds) {
  if (seconds < 60) return seconds + " 秒";
  return seconds < 3600 ? Math.floor(seconds/60) + " 分钟" : Math.floor(seconds/3600) + " 小时 " + Math.floor(seconds/60%60) + " 分钟";
}
function scoped() {
  const group = groups.find(g => g.name === current);
  return group ? services.filter(s => group.ids.includes(s.id)) : services;
}
function btn(action, title, shape, cls="square") {
  const b = document.createElement("button");
  b.className = cls;
  b.dataset.action = action;
  b.setAttribute("aria-label", title);
  b.title = title;
  b.append(icon(shape));
  return b;
}
function makeRow(s) {
  const row = document.createElement("article");
  row.className = "grid row";
  row.dataset.id = s.id;
  row.innerHTML = '<div class="identity"><div class="symbol"></div><div><strong></strong><small></small></div></div>' +
    '<div class="state"><span class="badge"></span><small></small></div>' +
    '<span class="mono" data-label="端口"></span><span class="mono" data-label="CPU / 内存"></span>' +
    '<span class="mono" data-label="运行任务"></span><div class="row-actions"></div>';
  const symbol = ["nature","water","world-data"].includes(s.id) ? s.id : "system";
  row.querySelector(".symbol").classList.add(symbol);
  row.querySelector(".symbol").append(icon(symbol));
  row.querySelector("strong").textContent = s.name;
  row.querySelector("small").textContent = s.description;
  row.querySelector(".mono").textContent = s.port;
  return row;
}
function updateRow(row, s) {
  const badge = row.querySelector(".badge");
  badge.className = "badge " + s.state;
  badge.textContent = labels[s.state];
  const hint = row.querySelector(".state small");
  hint.textContent = s.detail || (s.pid ? "已运行 " + duration(s.uptime) : "");
  hint.classList.toggle("error", Boolean(s.detail));
  const [,resources,jobs] = row.querySelectorAll(".mono");
  resources.textContent = s.memory == null ? "—" : (s.cpu == null ? "—" : s.cpu + "%") + " / " + Math.round(s.memory/1048576) + " MB";
  resources.classList.toggle("dim", s.memory == null);
  resources.title = "仅计 Windows 托管服务主进程，不含计算子进程";
  jobs.textContent = s.jobs ?? "—";
  jobs.classList.toggle("dim", s.jobs == null);
  jobs.title = s.jobs == null ? "没有可用的任务数据" : "当前运行的任务数";
  const panel = row.lastElementChild;
  const stamp = [s.state,busy,connected,!!s.pid].join();
  if (panel.dataset.stamp === stamp) return;
  panel.dataset.stamp = stamp;
  const label = online(s) ? "进入系统" : transitional(s) ? labels[s.state] : "启动并进入";
  const enter = btn("enter", label + " · " + s.name, "open", "enter");
  enter.prepend(label);
  const toggle = s.pid ? btn("stop","停止","stop","square danger") : btn("start","仅启动","play","square launch");
  const restart = btn("restart","重启","restart");
  const log = btn("log","详情与日志","log");
  const locked = !connected || busy || transitional(s);
  enter.disabled = locked || !(online(s) || canStart(s));
  toggle.disabled = locked || (!s.pid && !canStart(s));
  restart.disabled = locked || !s.pid;
  if (s.state === "external") toggle.title = restart.title = "外部启动，仅支持进入";
  log.disabled = !connected;
  panel.replaceChildren(enter,toggle,restart,log);
}
function render() {
  $("total").textContent = services.length;
  $("online").textContent = services.filter(online).length;
  $("idle").textContent = services.filter(s => s.state === "stopped").length;
  $("issues").textContent = services.filter(hasIssue).length;
  const rows = $("rows"), list = scoped();
  const key = JSON.stringify(list.map(s => [s.id,s.name,s.port,s.description]));
  if (rows.dataset.list !== key) {
    rows.dataset.list = key;
    rows.replaceChildren(...list.map(makeRow));
    if (!list.length) rows.innerHTML = '<p class="empty">未找到已登记的系统，请检查组合或配置。</p>';
  }
  list.forEach((s,i) => updateRow(rows.children[i],s));
  for (const [action,verb] of Object.entries(verbs)) {
    $(action).lastElementChild.textContent = (current ? "组合" : "全部") + verb;
    $(action).disabled = busy || !connected || !list.some(s => action === "start" ? canStart(s) : s.pid);
  }
  $("quit").disabled = busy || !connected;
  $("refresh").disabled = busy || closed;
  $("edit").disabled = $("groups").disabled = busy || !connected;
}
function renderEvents(events) {
  const nodes = events.map(event => {
    const node = document.createElement("div");
    node.className = "event" + (event.failed ? " failure" : "");
    node.innerHTML = "<time></time><span></span><span></span>";
    node.firstChild.textContent = event.time;
    node.children[1].textContent = services.find(s => s.id === event.id)?.name || "系统管理台";
    node.lastChild.textContent = event.message;
    return node;
  });
  $("events").replaceChildren(...nodes);
}
function connection(ok, message) {
  connected = ok;
  $("lamp").className = "dot " + (ok ? "on" : "warn");
  $("host").textContent = ok ? location.host : closed ? "已退出" : "连接中断";
  $("notice").hidden = !message;
  $("notice").textContent = message;
  if (!ok) {
    services = [];
    $("rows").dataset.list = "";
    $("updated").textContent = "";
  }
  render();
  if (!ok) {
    for (const id of ["total","online","idle","issues"]) $(id).textContent = "—";
    $("rows").innerHTML = '<p class="empty">管理台已断开，无法获取当前状态。</p>';
    $("rows").dataset.list = "";
  }
}
async function refresh() {
  clearTimeout(poll);
  if (closed) return;
  const seq = ++version;
  try {
    const data = await api("/api");
    if (seq !== version) return;
    services = data.services;
    connection(true, data.errors.join("\n"));
    renderEvents(data.events);
    $("updated").textContent = new Date().toLocaleTimeString("zh-CN", {hour12:false}) + " 更新";
  } catch {
    if (seq === version) connection(false, "无法连接管理台。若已退出，请重新双击「州渚系统管理台.cmd」。");
  } finally {
    if (seq === version && !closed) poll = setTimeout(refresh, document.hidden ? 12000 : busy ? 600 : 3500);
  }
}

function confirmAction(action, list) {
  const text = action === "quit" ? "退出管理台" : verbs[action];
  $("question").textContent = text + (action !== "quit" ? "所选系统" : "") + "？";
  $("explain").textContent = (list.length ? (action === "quit" ? "将同时停止" : "将" + text) +
    "「" + list.map(s => s.name).join("、") + "」。请先保存需要保留的实验，未保存的会话可能丢失。\n" : "") +
    "外部启动的系统不受影响。";
  $("agree").textContent = text;
  $("confirm").returnValue = "";
  $("confirm").showModal();
  return new Promise(resolve => $("confirm").onclose = () => resolve($("confirm").returnValue === "yes"));
}
async function execute(action, list, enter=false) {
  if (busy || !connected) return;
  if (action !== "start" && !await confirmAction(action,list)) return;
  const tab = enter ? window.open("about:blank","_blank") : null;
  if (tab) {
    tab.opener = null;
    tab.document.title = "正在启动";
    tab.document.body.textContent = "正在启动" + list[0].name + "…";
  }
  busy = true;
  render();
  clearTimeout(poll);
  poll = setTimeout(refresh,400);
  try {
    const result = await api("/api/control",{action,ids:action === "quit" ? [] : list.map(s => s.id)});
    const failed = result.results.filter(r => !r.ok);
    if (failed.length) {
      toast(failed.map(r => (services.find(s => s.id === r.id)?.name || r.id) + " · " + r.message).join("，"), true);
      tab?.close();
    } else if (result.closing) {
      version++;
      closed = true;
      clearTimeout(poll);
      connection(false,"管理台已退出。再次使用时，双击「州渚系统管理台.cmd」。");
    } else if (enter) {
      if (tab && !tab.closed) tab.location.replace(list[0].url);
      else if (!tab) location.assign(list[0].url);
    } else {
      toast(list.length === 1 ? list[0].name + " · " + result.results[0].message : "已完成 " + list.length + " 个系统的操作");
    }
  } catch (error) {
    tab?.close();
    toast(error.message || "操作失败，请刷新状态",true);
  } finally {
    busy = false;
    await refresh();
  }
}
async function readLog() {
  const id = activeLog;
  try {
    const data = await api("/api/logs/" + id);
    if (activeLog === id) {
      $("log").textContent = data.text || "暂无管理台启动的进程日志。";
      $("log").scrollTop = $("log").scrollHeight;
    }
  } catch (error) {
    $("log").textContent = error.message;
  }
}
function showLog(s) {
  activeLog = s.id;
  $("logtitle").textContent = s.name;
  $("info").textContent = [labels[s.state] + " · " + s.url,
    s.pid && "PID " + s.pid + " · 已运行 " + duration(s.uptime) + " · 资源仅统计服务主进程",
    s.state === "external" && "由外部启动。无法管理其进程或读取它的日志。",
    s.target && "构建目标 " + s.target, s.detail].filter(Boolean).join("\n");
  $("log").textContent = "读取中…";
  $("detail").showModal();
  readLog();
}
$("read").onclick = readLog;
$("rows").onclick = e => {
  const button = e.target.closest("button");
  if (!button || button.disabled) return;
  const s = services.find(s => s.id === button.closest("article").dataset.id);
  const action = button.dataset.action;
  if (action === "log") return showLog(s);
  if (action === "enter" && online(s)) {
    const link = document.createElement("a");
    link.href = s.url;
    link.rel = "noopener";
    link.target = "_blank";
    return link.click();
  }
  execute(action === "enter" ? "start" : action,[s],action === "enter");
};
for (const op of Object.keys(verbs)) {
  $(op).onclick = () => execute(op,scoped().filter(s => op === "start" ? canStart(s) : s.pid));
}
$("quit").onclick = () => execute("quit",services.filter(s => s.pid));
$("refresh").onclick = async () => {
  try {
    if (connected) await api("/api/control", {action:"reload",ids:[]});
  } catch (error) {
    toast(error.message,true);
  }
  await refresh();
};
document.addEventListener("visibilitychange",refresh);
document.querySelectorAll(".close").forEach(b => b.onclick = () => b.closest("dialog").close());

function loadGroups() {
  const select = $("groups");
  select.replaceChildren(new Option("全部系统",""), ...groups.map(g => new Option(g.name,g.name)));
  select.value = current;
}
function editGroup(name) {
  editing = name;
  const group = groups.find(g => g.name === name);
  $("groupName").setCustomValidity("");
  $("groupName").value = name;
  $("checks").replaceChildren(...services.map(s => {
    const box = document.createElement("input");
    box.type = "checkbox";
    box.checked = group ? group.ids.includes(s.id) : false;
    box.value = s.id;
    const label = document.createElement("label");
    label.append(box,s.name);
    return label;
  }));
  $("remove").hidden = $("create").hidden = !group;
}
function saveGroups(name) {
  try { localStorage.setItem(storageKey, JSON.stringify(groups)); }
  catch { toast("浏览器禁用本地存储，组合只在此页面生效",true); }
  current = name;
  $("config").close();
  loadGroups();
  render();
}
$("groups").onchange = e => { current = e.target.value; render(); };
$("edit").onclick = () => { editGroup(current); $("config").showModal(); };
$("create").onclick = () => editGroup("");
$("remove").onclick = () => {
  groups = groups.filter(g => g.name !== editing);
  saveGroups("");
};
$("editor").onsubmit = e => {
  e.preventDefault();
  const name = $("groupName").value.trim();
  const ids = [...$("checks").querySelectorAll("input:checked")].map(b => b.value);
  if (!name || name === "全部系统" || (name !== editing && groups.some(g => g.name === name))) {
    $("groupName").setCustomValidity("请输入不重复的组合名称");
    return $("groupName").reportValidity();
  }
  if (!ids.length) {
    const first = $("checks").querySelector("input");
    if (first) {
      first.setCustomValidity("请至少选择一个系统");
      first.reportValidity();
    }
    return;
  }
  groups = groups.filter(g => g.name !== editing);
  groups.push({name,ids});
  saveGroups(name);
};
$("groupName").oninput = () => $("groupName").setCustomValidity("");
$("checks").onchange = () => $("checks").querySelector("input").setCustomValidity("");
loadGroups();
refresh();
