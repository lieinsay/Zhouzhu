import { ModelViewer } from './model-viewer.js';
import { previewGlb } from './glb-preview.js';

const apiRoot = '/api/art-drafts';
const el = id => document.getElementById(id);
const escape = value => String(value ?? '').replace(/[&<>"']/g, char => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[char]));
const urlFor = id => `${apiRoot}/${id}`;
const fileUrl = id => `${urlFor(draft.id)}/files/${id}`;
const format = file => file.filename.split('.').at(-1).toUpperCase();
let index = { drafts: [], trash: [] };
let draft, inTrash = false, busy = false, preview, viewer;

async function request(path, options) {
  const response = await fetch(path, options);
  const data = await response.json();
  if (!response.ok) throw new Error(data.error || `请求失败（${response.status}）`);
  return data;
}

const post = (path, body = {}) => request(path, {
  method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
});

function notify(text = '', error = false) {
  const notice = el('notice');
  notice.hidden = !text;
  notice.classList.toggle('error', error);
  notice.textContent = text;
}

function syncUrl() {
  history.replaceState(null, '', inTrash ? '?trash=1' : draft ? `?asset=${draft.id}` : location.pathname);
}

function fileInfo(item) {
  if (item.width && item.height) return `${format(item)} · ${item.width} × ${item.height}`;
  if (item.bytes) return `${format(item)} · ${(item.bytes / (1024 * 1024)).toFixed(2)} MiB`;
  return format(item);
}

function previewButton(item, name, content, classes = '') {
  return `<button class="${classes}" data-action="preview" data-id="${item.id}" aria-label="查看 ${escape(name)}">${content}</button>`;
}

function card(item, image, i) {
  const type = format(item);
  const name = item.originalName || (image ? `图片 ${i + 1}` : `模型 ${i + 1}`);
  const primary = draft.selected === item.id;
  const previewable = image || (type === 'GLB' && (!item.bytes || item.bytes <= 64 * 1024 * 1024));
  const visual = image
    ? previewButton(item, name, `<img src="${fileUrl(item.id)}" alt="${escape(name)}" loading="lazy">`, 'image-button')
    : `<div class="file-tile"><span>${type}</span></div>`;
  return `<article class="card ${primary ? 'selected' : ''}">${visual}
    <div class="card-title"><strong>${escape(name)}</strong><small>${primary ? '主参考图' : fileInfo(item)}</small></div>
    <div class="actions">
      ${!image && previewable ? previewButton(item, name, '预览形体') : ''}
      <a class="button" href="${fileUrl(item.id)}?download=1" download>下载原文件</a>
      ${image && !primary ? `<button class="quiet" data-action="select" data-id="${item.id}">设为主参考</button>` : ''}
    </div></article>`;
}

function panel(title, content, empty) {
  return content.length ? `<section class="group"><h2>${title} <small>${content.length} 件</small></h2><div class="cards">${content.join('')}</div></section>`
    : `<section class="group"><h2>${title}</h2><p class="muted">${empty}</p></section>`;
}

function render() {
  el('drafts').innerHTML = index.drafts.map(row => `<button data-action="open" data-id="${row.id}" ${!inTrash && row.id === draft?.id ? 'aria-current="true"' : ''}><strong>${escape(row.name)}</strong><small>${row.count} 个文件</small></button>`).join('');
  el('trash-toggle').textContent = inTrash ? '← 返回资产库' : `回收站${index.trash.length ? `（${index.trash.length}）` : ''}`;
  el('title').textContent = inTrash ? '回收站' : draft?.name || '图片与模型资产库';
  el('brief').textContent = inTrash ? '恢复后，草稿和原文件会回到资产库。' : draft?.brief || '';
  el('asset-actions').hidden = inTrash || !draft;
  const library = el('library');
  if (inTrash) {
    library.innerHTML = index.trash.length
      ? `<section class="group"><ul class="trash-list">${index.trash.map(row => `<li><div><strong>${escape(row.name)}</strong><small> · ${row.count} 个文件</small></div><button data-action="restore" data-id="${row.id}">恢复</button></li>`).join('')}</ul></section>`
      : '<section class="empty"><p>回收站是空的。</p></section>';
  } else if (!draft) {
    library.innerHTML = '<section class="empty"><h2>新建草稿开始归档</h2><p>一栋建筑可以把参考图、可编辑的 BLEND 和导出的 GLB 放在一起。</p><button class="primary" data-action="new">新建资产草稿</button></section>';
  } else {
    const types = '<p class="accepted-types">图片 PNG、JPG、WebP · 模型 BLEND、GLB</p>';
    library.innerHTML = types + panel('图片', draft.concepts.map((item, i) => card(item, true, i)), '导入概念图、参考图或渲染图。')
      + panel('模型', draft.models.map((item, i) => card(item, false, i)), '导入 Blender 工程文件或游戏模型。');
  }
}

async function change(action) {
  if (busy) return;
  busy = true;
  const controls = [el('new-draft'), el('trash-toggle'), el('import-files'), el('delete-draft')];
  controls.forEach(control => { control.disabled = true; });
  notify();
  try {
    await action();
  } catch (error) {
    notify(error.message, true);
  } finally {
    controls.forEach(control => { control.disabled = false; });
    busy = false;
    render();
  }
}

async function openDraft(id) {
  draft = await request(urlFor(id));
  inTrash = false;
  syncUrl();
}

async function upload(files) {
  const asset = draft.id;
  const failed = [];
  let written = 0;
  for (const file of files) {
    notify(`正在导入 ${file.name}（${written + failed.length + 1}/${files.length}）`);
    try {
      draft = await request(`${urlFor(asset)}/files?name=${encodeURIComponent(file.name)}`, {
        method: 'POST', headers: { 'Content-Type': 'application/octet-stream' }, body: file,
      });
      written++;
    } catch (error) {
      failed.push(`${file.name}：${error.message}`);
    }
  }
  index = await request(apiRoot);
  notify([written ? `已导入 ${written} 个文件。` : '', ...failed].filter(Boolean).join(' '), Boolean(failed.length));
}

async function showPreview(id) {
  const item = draft.concepts.find(file => file.id === id) || draft.models.find(file => file.id === id);
  if (!item) return;
  const current = Symbol('preview');
  preview = current;
  const image = draft.concepts.includes(item);
  el('preview-title').textContent = item.originalName || (image ? '图片预览' : 'GLB 形体预览');
  el('image-preview').hidden = !image;
  el('model-preview').hidden = image;
  el('preview-dialog').showModal();
  if (image) { el('preview-image').src = fileUrl(id); return; }
  const status = el('preview-status');
  status.textContent = '正在读取 GLB…';
  el('wire').checked = false;
  try {
    const response = await fetch(fileUrl(id));
    if (!response.ok) throw new Error('无法读取 GLB 文件。');
    const buffer = await response.arrayBuffer();
    if (preview !== current) return;
    const mesh = previewGlb(buffer);
    const oldCanvas = el('mesh-canvas');
    const canvas = oldCanvas.cloneNode();
    oldCanvas.replaceWith(canvas);
    viewer = new ModelViewer(canvas, { onStatus: message => { status.textContent = message; } });
    viewer.setMesh(mesh);
  } catch (error) {
    if (preview === current) status.textContent = error.message;
  }
}

function handleAction(event) {
  const button = event.target.closest('button[data-action]');
  if (!button || busy) return;
  const { action, id } = button.dataset;
  if (action === 'new') { el('create-dialog').showModal(); return; }
  if (action === 'preview') { void showPreview(id); return; }
  void change(async () => {
    if (action === 'open') await openDraft(id);
    if (action === 'select') {
      draft = await post(`${urlFor(draft.id)}/select`, { id });
      index = await request(apiRoot);
      notify('已设为主参考图。');
    }
    if (action === 'restore') {
      index = await post(`${urlFor(id)}/restore`);
      await openDraft(id);
      notify('草稿已恢复。');
    }
  });
}

el('new-draft').onclick = () => el('create-dialog').showModal();
el('cancel-create').onclick = () => el('create-dialog').close();
el('create-form').onsubmit = event => {
  event.preventDefault();
  const form = event.currentTarget;
  void change(async () => {
    const created = await post(apiRoot, Object.fromEntries(new FormData(form)));
    index = await request(apiRoot);
    await openDraft(created.id);
    el('create-dialog').close();
    form.reset();
  });
};
el('import-files').onclick = () => el('file-input').click();
el('file-input').onchange = event => {
  const files = [...event.currentTarget.files];
  event.currentTarget.value = '';
  if (files.length && draft) void change(() => upload(files));
};
el('delete-draft').onclick = () => {
  el('delete-message').textContent = `「${draft.name}」及其中的文件将移入回收站，可以恢复。`;
  el('delete-dialog').showModal();
};
el('cancel-delete').onclick = () => el('delete-dialog').close();
el('delete-form').onsubmit = event => {
  event.preventDefault();
  void change(async () => {
    index = await post(`${urlFor(draft.id)}/trash`);
    draft = undefined;
    el('delete-dialog').close();
    if (index.drafts[0]) await openDraft(index.drafts[0].id); else syncUrl();
    notify('草稿已移到回收站。');
  });
};
el('trash-toggle').onclick = () => {
  void change(async () => {
    index = await request(apiRoot);
    inTrash = !inTrash;
    if (!inTrash && !draft && index.drafts[0]) await openDraft(index.drafts[0].id); else syncUrl();
  });
};
el('drafts').onclick = el('library').onclick = handleAction;
el('close-preview').onclick = () => el('preview-dialog').close();
el('preview-dialog').onclose = () => { preview = null; viewer?.dispose(); viewer = null; el('preview-image').removeAttribute('src'); };
el('wire').onchange = event => viewer?.setWireframe(event.target.checked);
el('reset-view').onclick = () => viewer?.reset();

await change(async () => {
  index = await request(apiRoot);
  const query = new URLSearchParams(location.search);
  inTrash = query.get('trash') === '1';
  const selected = index.drafts.find(item => item.id === query.get('asset')) || index.drafts[0];
  if (!inTrash && selected) await openDraft(selected.id);
});
