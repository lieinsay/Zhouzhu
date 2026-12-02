import { ModelViewer } from './model-viewer.js';
import { previewGlb } from './glb-preview.js';

const apiRoot = '/api/art-drafts';
const el = id => document.getElementById(id);
const escape = value => String(value ?? '').replace(/[&<>"']/g, char => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[char]));
const modelName = id => id === 'gpt-6.2-astra' ? 'GPT-6.2 Astra' : 'GPT-6.2 Sol';
const enabled = value => value ? '' : ' disabled';
let list = [], draft, busy = false, preview, viewer, timer;
let fields = { count: '3', conceptNotes: '', modelNotes: '' };

const activeJob = () => draft?.jobs.find(job => ['pending', 'running', 'failed'].includes(job.status));
const endpoint = (suffix = '') => `${apiRoot}/${draft.id}${suffix}`;
const fileUrl = id => endpoint(`/files/${id}`);

async function api(path, body) {
  const response = await fetch(path, body === undefined ? {} : {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
  });
  const data = await response.json();
  if (!response.ok) throw new Error(data.error || `工坊请求失败（${response.status}）`);
  return data;
}

function notify(text = '', error = false) {
  el('notice').hidden = !text;
  el('notice').classList.toggle('error', error);
  el('notice').textContent = text;
}

async function copy(text, fallback) {
  try { await navigator.clipboard.writeText(text); notify('已复制 Codex 任务。'); }
  catch { fallback?.focus(); fallback?.select(); notify('请复制已选中的任务文字。'); }
}

function captureFields() {
  fields = {
    count: el('count')?.value ?? fields.count,
    conceptNotes: el('concept-notes')?.value ?? fields.conceptNotes,
    modelNotes: el('model-notes')?.value ?? fields.modelNotes,
  };
}

function updateList() {
  if (draft) {
    list = [{ id: draft.id, name: draft.name, selected: draft.selected, accepted: draft.accepted, updated: draft.updated },
            ...list.filter(item => item.id !== draft.id)].sort((a, b) => b.updated.localeCompare(a.updated));
  }
  el('drafts').innerHTML = list.map(item => `<button data-action="open" data-id="${escape(item.id)}" ${item.id === draft?.id ? 'aria-current="true"' : ''}>
    <strong>${escape(item.name)}</strong><small>${item.accepted ? '已验收' : item.selected ? '概念已定稿' : '概念阶段'}</small></button>`).join('');
}

function step(number, title, status, body) {
  return `<section class="step" aria-labelledby="step-${number}"><div class="step-head">
    <h2 id="step-${number}"><span class="number">${number}</span>${title}</h2>
    <span class="step-state">${status}</span></div>${body}</section>`;
}

function conceptCards(idle) {
  if (!draft.concepts.length) return '<p class="muted">生成后在这里比较候选并选择定稿。</p>';
  return `<div class="cards">${draft.concepts.map((item, index) => {
    const selected = draft.selected === item.id;
    return `<article class="card ${selected ? 'selected' : ''}">
      <button class="image-button" data-action="image" data-id="${item.id}" aria-label="查看概念 ${index+1} 大图"><img src="${fileUrl(item.id)}" alt="概念 ${index+1}" loading="lazy"></button>
      <div class="card-title"><strong>概念 ${index+1}</strong><small>${item.width} × ${item.height}</small></div>
      <button data-action="select" data-id="${item.id}" ${enabled(idle && !selected)}>${selected ? '当前定稿' : '选为定稿'}</button>
    </article>`;
  }).join('')}</div>`;
}

function jobPanel(job) {
  if (!job) return '';
  const title = job.kind === 'concept' ? '概念图任务' : '三维建模任务';
  const running = job.status === 'running';
  const engine = job.kind === 'model' ? 'GPT-6.2 Astra Max' : modelName(job.model);
  const message = running ? `${engine} 正在执行。完成后会自动收取。` : job.error || '在 Codex 聊天执行任务，完成后回来收取输出。';
  return `<section class="job" aria-label="当前 Codex 任务"><h2>${title}</h2><p>${escape(message)}</p>${running ? '' : `
    <textarea id="job-instruction" aria-label="Codex 任务指令" readonly rows="3">${escape(job.instructions)}</textarea>
    <div class="actions"><button data-action="copy">复制 Codex 任务</button><button data-action="collect" class="primary">收取输出</button>
    ${job.status === 'pending' ? '<button data-action="run">从工坊运行</button>' : ''}<button data-action="cancel" class="quiet">关闭任务</button></div>`}</section>`;
}

function modelCards(selected, idle) {
  const rows = draft.models.filter(item => item.concept === selected?.id);
  if (!rows.length && !draft.models.length) return '<p class="muted">收取 GLB 后，查看形体和线框并验收一个版本。</p>';
  const card = (item, archive = false) => {
    const index = draft.models.indexOf(item) + 1;
    const accepted = draft.accepted === item.id;
    const concept = draft.concepts.findIndex(row => row.id === item.concept) + 1;
    return `<article class="card ${accepted ? 'selected' : ''}">
      <div class="card-title"><strong>模型 ${index}${accepted ? ' · 已验收' : ''}</strong><small>概念 ${concept}</small></div>
      <p>${item.triangles.toLocaleString('zh-CN')} 面 · ${(item.bytes / (1024*1024)).toFixed(2)} MiB</p>
      <div class="actions"><button data-action="preview" data-id="${item.id}">预览模型</button>
      <a class="button" href="${fileUrl(item.id)}" download="model-${index}.glb">下载 GLB</a>
      ${archive ? '' : `<button data-action="review" data-id="${item.id}" ${enabled(!accepted && idle)}>${accepted ? '已验收' : '验收此版本'}</button>`}</div></article>`;
  };
  const old = draft.models.filter(item => item.concept !== selected?.id);
  return `${rows.length ? `<div class="cards">${rows.map(item => card(item)).join('')}</div>` : '<p>当前定稿还没有 3D 版本。</p>'}
    ${draft.accepted ? '<div class="artifact-status">该版本已完成草稿验收。登记为项目美术版本后，可在 <a href="/art.html">正式美术资源</a> 暂存和应用。</div>' : ''}
    ${old.length ? `<details><summary>其他概念图的历史模型（${old.length}）</summary><div class="cards">${old.map(item => card(item, true)).join('')}</div></details>` : ''}`;
}

function render() {
  updateList();
  clearTimeout(timer);
  el('title').textContent = draft?.name || 'Codex 资产草稿';
  el('brief').textContent = draft?.brief || '让 Codex 出图和建模，由你定稿和验收。';
  el('engine').disabled = Boolean(activeJob());
  if (!draft) {
    el('workflow').innerHTML = `<section class="empty"><h2>新建一件资产开始</h2><p>描述造型，挑选概念图，再生成并验收 3D 草稿。</p><button class="primary" data-action="new">新建资产草稿</button></section>`;
    return;
  }
  const job = activeJob(), idle = !job;
  const selected = draft.concepts.find(item => item.id === draft.selected);
  const countSelect = [1, 2, 3].map(count => `<option ${String(count) === fields.count ? 'selected' : ''}>${count}</option>`).join('');
  const concept = step(1, '生成概念图', draft.concepts.length ? `${draft.concepts.length} 张候选` : '待生成', `
    <div class="control-line"><label for="count">生成张数</label><select id="count" ${enabled(idle)}>${countSelect}</select></div>
    <label for="concept-notes">本轮调整（可选）</label>
    <textarea class="note" id="concept-notes" rows="2" maxlength="1200" ${enabled(idle)} placeholder="例如：提手更粗，灯罩换成磨砂玻璃">${escape(fields.conceptNotes)}</textarea>
    <div class="actions"><button class="primary" data-action="concept-auto" ${enabled(idle)}>生成概念候选</button><button data-action="concept-manual" ${enabled(idle)}>交给当前 Codex 聊天</button></div>`);
  const choose = step(2, '选定概念图', selected ? '已定稿' : '等待选择', conceptCards(idle));
  const model = step(3, '生成 3D', selected ? '可用当前定稿' : '等待定稿', selected ? `
    <div class="selected-concept"><img src="${fileUrl(selected.id)}" alt=""><span>使用概念 ${draft.concepts.indexOf(selected)+1}。GPT-6.2 Astra Max 建模，本机导出 GLB。</span></div>
    <label for="model-notes">本轮建模要求（可选）</label>
    <textarea class="note" id="model-notes" rows="2" maxlength="1200" ${enabled(idle)} placeholder="例如：提手内侧留空，底部完整">${escape(fields.modelNotes)}</textarea>
    <div class="actions"><button class="primary" data-action="model-auto" ${enabled(idle)}>生成 3D 草稿</button><button data-action="model-manual" ${enabled(idle)}>交给当前 Codex 聊天</button></div>` : '<p>选定概念图后可生成 GLB。</p>');
  const review = step(4, '预览与验收', draft.accepted ? '已验收' : '等待验收', modelCards(selected, idle));
  el('workflow').innerHTML = concept + (job?.kind === 'concept' ? jobPanel(job) : '') + choose + model + (job?.kind === 'model' ? jobPanel(job) : '') + review;
  if (job?.status === 'running') timer = setTimeout(poll, 1600);
}

async function poll() {
  if (!draft || busy) return;
  const asset = draft.id;
  try {
    const current = await api(endpoint());
    if (asset !== draft?.id || busy) return;
    if (activeJob()?.status === 'running' && current.updated === draft.updated && current.jobs.some(job => job.status === 'running')) {
      timer = setTimeout(poll, 1600);
      return;
    }
    captureFields();
    draft = current;
    render();
  } catch (error) {
    if (asset !== draft?.id) return;
    notify(error.message, true);
    timer = setTimeout(poll, 4000);
  }
}

async function openDraft(asset) {
  const next = await api(`${apiRoot}/${asset}`);
  if (draft?.id !== next.id) fields = { count: '3', conceptNotes: '', modelNotes: '' };
  draft = next;
  history.replaceState(null, '', `?asset=${draft.id}`);
}

async function change(action) {
  if (busy) return;
  busy = true;
  clearTimeout(timer);
  captureFields();
  notify();
  try { await action(); } catch (error) { notify(error.message, true); }
  finally { busy = false; render(); }
}

async function showPreview(id, image) {
  const current = Symbol('preview');
  preview = current;
  const dialog = el('preview-dialog');
  el('preview-title').textContent = image ? '概念图' : '三维形体预览';
  el('image-preview').hidden = !image;
  el('model-preview').hidden = image;
  dialog.showModal();
  if (image) { el('preview-image').src = fileUrl(id); return; }
  const model = draft.models.find(item => item.id === id);
  el('preview-reference').src = fileUrl(model.concept);
  el('wire').checked = false;
  const status = el('preview-status');
  status.textContent = '正在读取 GLB…';
  try {
    const response = await fetch(fileUrl(id));
    if (!response.ok) throw new Error('无法读取 GLB，试试重新收取草稿。');
    const buffer = await response.arrayBuffer();
    if (preview !== current) return;
    const mesh = previewGlb(buffer);
    const oldCanvas = el('mesh-canvas');
    const canvas = oldCanvas.cloneNode();
    oldCanvas.replaceWith(canvas);
    viewer = new ModelViewer(canvas, { onStatus: message => { status.textContent = message; } });
    viewer.setMesh(mesh);
  } catch (error) { if (preview === current) status.textContent = error.message; }
}

function onAction(event) {
  const button = event.target.closest('button[data-action]');
  if (!button) return;
  const { action, id } = button.dataset;
  if (action === 'new') { el('create-dialog').showModal(); return; }
  if (action === 'image' || action === 'preview') { void showPreview(id, action === 'image'); return; }
  if (action === 'copy') { void copy(activeJob().instructions, el('job-instruction')); return; }
  void change(async () => {
    if (action === 'open') { await openDraft(id); return; }
    if (action === 'select' || action === 'review') { draft = await api(endpoint(`/${action}`), { id }); return; }
    if (['collect', 'cancel', 'run'].includes(action)) {
      draft = await api(endpoint(`/jobs/${activeJob().id}/${action}`), {});
      return;
    }
    const [kind, mode] = action.split('-');
    draft = await api(endpoint('/jobs'), {
      kind, auto: mode === 'auto', model: kind === 'model' ? 'gpt-6.2-astra' : el('engine').value,
      count: kind === 'concept' ? Number(fields.count) : 1,
      notes: kind === 'concept' ? fields.conceptNotes : fields.modelNotes,
      concept: kind === 'model' ? draft.selected : null,
    });
  });
}

el('new-draft').onclick = () => el('create-dialog').showModal();
el('cancel-create').onclick = () => el('create-dialog').close();
el('create-form').onsubmit = event => {
  event.preventDefault();
  const form = event.currentTarget;
  void change(async () => {
    draft = await api(apiRoot, Object.fromEntries(new FormData(form)));
    fields = { count: '3', conceptNotes: '', modelNotes: '' };
    history.replaceState(null, '', `?asset=${draft.id}`);
    el('create-dialog').close();
    form.reset();
  });
};
el('drafts').onclick = el('workflow').onclick = onAction;
el('close-preview').onclick = () => el('preview-dialog').close();
el('preview-dialog').onclose = () => {
  preview = null;
  viewer?.dispose();
  viewer = null;
  el('preview-image').removeAttribute('src');
  el('preview-reference').removeAttribute('src');
};
el('wire').onchange = event => viewer?.setWireframe(event.target.checked);
el('reset-view').onclick = () => viewer?.reset();
await change(async () => {
  list = (await api(apiRoot)).drafts;
  const fromUrl = new URLSearchParams(location.search).get('asset');
  const selected = list.find(item => item.id === fromUrl) || list[0];
  if (selected) await openDraft(selected.id);
});
