'use strict';
const $ = id => document.getElementById(id);
const labels = {open:'装载', edit:'新建副本', view:'只读开局', compare:'双轨对照', advance:'推进',
  step:'单步', inject:'设置注水', checkpoint:'撤窗存档', macro:'双轨追算', save:'保存帧', reset:'重置',
  restore:'恢复', import:'导入', run:'运行', replay:'重跑', fork:'复制帧'};
const states = {running:'执行中', paused:'已暂停', completed:'执行完成', failed:'执行失败', limit:'到达记录上限'};
let schema, current, grid, selected, request = 0, sending = false;
let sampleIndex = null, frame = null, precise = false, savedGrid = null;
const text = (id, value) => $(id).textContent = value;
const short = value => typeof value !== 'number' ? value ?? '—' :
  value && Math.abs(value) < .00001 ? value.toExponential(3) : +value.toFixed(6);
const fmt = x => precise ? x ?? '—' : short(x);
const sec = x => x == null ? '—' : +x.toFixed(6) + ' s';
const ms = x => x == null ? '—' : x.toFixed(2) + ' ms';
const tag = r => r.consistent === false ? '有分歧' : r.consistent ? '已测项一致' : '未对照';
function note(message) {
  text('error',message);
  $('error').hidden = !message;
}
async function api(path, body) {
  const response = await fetch('/api' + path, body ? {method:'POST', headers:{'Content-Type':'application/json'},
    body:JSON.stringify(body)} : {});
  const value = await response.json();
  if (!response.ok) throw Error(value.error);
  return value;
}
function sourceInfo(s) {
  return s.weather === 'tank' ? '人工初态 · 两侧水深 1 / 0.5 m' : s.weather + ' · 种子 ' + s.seed + ' · 历日 ' + s.day;
}
function choose(id) {
  selected = id;
  location.hash = id;
  current = grid = frame = sampleIndex = savedGrid = null;
  $('work').hidden = true;
  $('welcome').hidden = true;
  $('layer').value = 'a';
  note('');
  refresh();
}
function list(rows) {
  text('count',rows.length);
  $('jobs').replaceChildren(...rows.map(r => {
    const el = document.createElement('button');
    el.className = r.id === selected ? 'chosen' : '';
    el.dataset.id = r.id;
    el.onclick = () => choose(r.id);
    const sub = document.createElement('small');
    const state = r.status === 'running' ? '执行中 ' + (r.progress == null ? sec(r.elapsed_s) : Math.floor(r.progress*100)+'%')
      : r.error ? '失败' : (r.readonly ? '只读' : '副本') + ' · ' + tag(r);
    sub.textContent = r.id.slice(0,7) + '　' + state;
    if (r.consistent === false || r.error) sub.className = 'warn';
    el.append(schema.sources[r.source]?.name ?? r.source,sub);
    return el;
  }));
}
async function refresh() {
  const version = ++request;
  try {
    const rows = await api('/jobs');
    if (version !== request) return;
    if (!selected && rows.length) {
      const linked = rows.find(r=>r.id===location.hash.slice(1));
      selected = linked?.id ?? rows[0].id;
      if (linked && Object.hasOwn(schema.sources,linked.source)) {
        $('source').value=linked.source;
        $('source').onchange();
      }
    }
    list(rows);
    if (!selected) return;
    const row = rows.find(r=>r.id===selected);
    if (!row) return;
    if (current && current.status !== 'running' && row.updated === current.updated && row.rev === current.rev
        && row.readonly === current.readonly && (grid || !current.grid_seq)) return;
    const r = await api('/jobs/'+selected);
    if (version !== request) return;
    current = r;
    if (r.grid_seq && grid?.seq !== r.grid_seq) {
      const data = await api('/jobs/'+selected+'/map');
      if (version !== request) return;
      if (data.seq <= r.events.length) grid = data;
    }
    render();
  } catch(e) { if (version === request) note(e.message); }
}
async function submit(body) {
  if (sending) return;
  sending = true;
  note('');
  try {
    const r = await api('/jobs',body);
    if (r.id !== selected) choose(r.id);
    else {frame = savedGrid = null; current = null; await refresh();}
  } catch(e) {note(e.message);}
  finally {sending = false;}
}
function operate(action) {
  if (!current) return;
  const field = {advance:'duration',macro:'duration',inject:'flow',run:'rate',restore:'saves',fork:'saves'}[action];
  if (field && !$(field).value) return note(schema.actions[action]);
  submit({action,id:current.id,rev:current.rev,value:field ? Number($(field).value) : null});
}
function render() {
  const r = current, end = r.events.at(-1), running = r.status === 'running';
  const src = r.identity?.source || schema.sources[r.source];
  $('welcome').hidden = true;
  $('work').hidden = false;
  text('title',src.name);
  text('identity', [r.readonly ? (r.mode==='view'?'发布开局 · 只读':'实验记录 · 只读') : '独立副本',
    sourceInfo(src),r.id.slice(0,8)].join('　/　'));
  text('state',(running ? labels[r.task]+' · '+(labels[r.phase]||r.phase) : states[r.status]) + '　'
    +(!end?.b && r.consistent != null ? '历史' : '')+tag(r));
  $('state').className = r.error || r.consistent === false ? 'warning' : '';
  text('clock',sec(r.elapsed_s));
  $('progress').hidden = !running;
  if (r.progress == null) $('progress').removeAttribute('value');
  else $('progress').value = r.progress;
  const saved = r.events.filter(e=>e.sha256).reverse();
  if ($('saves').dataset.key !== r.id+':'+saved.length) {
    $('saves').dataset.key = r.id+':'+saved.length;
    $('saves').replaceChildren(...(saved.length ? saved.map(e=>new Option('#'+e.seq+' · '+sec(e.a.elapsed_s),e.seq)) : [new Option('暂无存档','')]));
  }
  for (const b of document.querySelectorAll('[data-op]')) {
    const op = b.dataset.op;
    b.title = schema.actions[op];
    b.disabled = op==='pause' ? !running || r.readonly : running || !end ||
      (r.readonly && !['replay','fork'].includes(op)) || (['restore','fork'].includes(op) && !saved.length)
      || (op==='macro' && !end.b);
  }
  const rate = r.task==='run' ? '请求 '+(r.requested ? r.requested+'×' : '不限速')+'　' : '';
  text('perf', rate+'实际 '+(r.actual_rate ? r.actual_rate.toFixed(3)+'×' : '—')+'　任务 '+ms(running?null:r.wall_ms)
    +'　'+(end ? (end.fine?'精细窗':'已撤窗')+' · '+end.a.fold+' · '+end.a.units+' 个单元　等待 '+end.waits+' 次' : '尚无接受帧')
    +'　'+(r.readonly?'可重跑为独立副本':'注水为持续水源，填 0 关闭'));
  const first = r.events.find(e=>e.consistent===false);
  $('notice').hidden = !first && !r.error;
  text('notice', r.error || (first ? '首次观测分歧　'+sec(first.a.elapsed_s)+'　('+short(first.x_m)+', '+short(first.z_m)+') m　'
    +first.differences.map(k=>schema.metrics[k][0]).join('、')+'　水深差 B − A = '+short(first.b.depth_m-first.a.depth_m)+' m' : ''));
  text('meta',JSON.stringify({id:r.id,parent:r.parent,created:r.created,identity:r.identity,terrain_version:end?.terrain_version,
    hydro_version:end?.hydro_version,actions:schema.actions},null,2));
  text('cmd','python tools/lab/lab.py --port '+location.port+' do '+r.id+' replay');
  $('record').href = '/api/jobs/'+r.id;
  renderFrame();
  drawMap();
}
function renderFrame() {
  if (!current) return;
  const events = current.events, chosen = events[frame ?? events.length-1];
  $('metrics').replaceChildren();
  $('timeline').replaceChildren();
  text('where',''); text('timing',''); text('chart','');
  if (!chosen) return;
  text('where','#'+chosen.seq+'　'+sec(chosen.a.elapsed_s)+'　X '+short(chosen.x_m)+'　Z '+short(chosen.z_m)+' m');
  $('metrics').classList.toggle('precise',precise);
  for (const [key,[name,unit]] of Object.entries(schema.metrics)) {
    const row = $('metrics').insertRow();
    if (chosen.differences?.includes(key)) row.className = 'diff';
    for (const v of [name+' '+unit,chosen.a[key],chosen.b?.[key]]) {
      const cell = row.insertCell();
      cell.textContent = fmt(v);
      cell.title = v ?? '—';
    }
  }
  text('timing','本次操作 '+ms(chosen.action_ms)+'　观测 '+ms(chosen.observe_ms)
    +'　进程往返 '+ms(chosen.wall_ms)+(chosen.b ? '　库存差 '+fmt(chosen.stock_delta_m3)+' m³' : ''));
  const entries = events.slice().reverse();
  for (const e of entries) {
    const btn = document.createElement('button');
    btn.className = (chosen===e?'active ':'')+(e.consistent===false?'diff':'');
    const unit = e.op==='inject' ? ' m³/s' : ['advance','macro'].includes(e.op) ? ' s' : '';
    btn.textContent = '#'+e.seq+'　'+sec(e.a.elapsed_s)+'　'+labels[e.op]+(e.value == null ? '' : ' '+short(e.value)+unit)
      +'　'+ms(e.action_ms)+(e.sha256?'　ZHWS':'')+(e.b ? e.consistent?'　已测项一致':'　有分歧' : '');
    btn.onclick = () => selectFrame(e);
    $('timeline').append(btn);
  }
  drawChart(events,chosen);
}
async function selectFrame(e) {
  const id = current?.id;
  if (!id) return;
  frame = e ? e.seq-1 : null;
  savedGrid = null;
  renderFrame();
  drawMap();
  $('inspector').scrollIntoView({block:'nearest'});
  if (e?.sha256 && e.seq <= current.grid_seq) {
    try {
      const data = await api('/jobs/'+id+'/map/'+e.seq);
      if (id === current?.id && frame === e.seq-1) {
        savedGrid = data;
        drawMap();
      }
    } catch(err) {note(err.message);}
  }
}
function drawChart(events, chosen) {
  const key = $('metric').value;
  // 重置、恢复均开启新时间段，避免跨越回退时刻连线。
  const series = events.slice(0,chosen.seq);
  const part = series.slice(Math.max(0,series.findLastIndex(e=>['reset','restore','import'].includes(e.op))));
  const values = part.flatMap(e=>e.b?[e.a[key],e.b[key]]:[e.a[key]]);
  const lo=Math.min(...values), hi=Math.max(...values), t0=part[0].a.elapsed_s, t1=chosen.a.elapsed_s;
  const x = t => 78+(t-t0)/(t1-t0||1)*380;
  const y = v => 104-(v-lo)/(hi-lo||1)*84;
  const points = track=>part.filter(e=>e[track]).map(e=>[x(e[track].elapsed_s),y(e[track][key])]);
  let svg = '<svg viewBox="0 0 490 136" role="img" aria-label="模拟时刻与主探针读数">';
  for(const [v,h] of [[hi,20],[lo,104]]) {
    if (hi===lo && h===20) continue;
    svg+='<path d="M78 '+h+'H458" stroke="#d2e1e5"/><text x="2" y="'+(h+4)+'">'+Number(v.toPrecision(5))+'</text>';
  }
  for(const [k,color] of [['a','#087d92'],['b','#e66935']]) {
    const p=points(k);
    svg+='<polyline fill="none" stroke="'+color+'" stroke-width="2.5" points="'+p.join(' ')+'"/>';
    for(const [cx,cy] of p) svg+='<circle cx="'+cx+'" cy="'+cy+'" r="3" fill="'+color+'"/>';
  }
  $('chart').innerHTML=svg+'<text x="78" y="128">'+sec(t0)+'</text><text x="458" text-anchor="end" y="128">'+sec(t1)+'</text></svg>';
}
function drawMap() {
  const canvas=$('map'), ctx=canvas.getContext('2d');
  ctx.clearRect(0,0,canvas.width,canvas.height);
  text('legend','等待地图'); text('reading',''); text('point','');
  if (!grid || !current) return;
  const shown=savedGrid || grid;
  const {cols,rows,pitch_m:pitch,a,b}=shown;
  const e = current.events[shown.seq-1];
  for(const opt of $('layer').options) opt.disabled = !b && opt.value!=='a';
  if (!b) $('layer').value='a';
  const layer=$('layer').value, delta=layer==='delta', cells=layer==='b'?b:a;
  const depths=cells.map((p,i)=>delta ? (p && b[i] ? b[i][0]-p[0] : null) : p?.[0]??null);
  const peak=Math.max(...depths.map(Math.abs));
  const dx=canvas.width/cols, dy=canvas.height/rows;
  for(let i=0;i<cells.length;i++) {
    const row=Math.floor(i/cols), col=i%cols;
    const v=depths[i], f=Math.sqrt(Math.abs(v)/(peak||1));
    const x=col*dx, y=row*dy;
    ctx.fillStyle=v===null?'#354d58':delta ? 'hsl('+(v>0?22:202)+' 80% '+(96-57*f)+'%)'
      : v===0?'#dbd7c4':'hsl('+(175+36*f)+' 72% '+(89-64*f)+'%)';
    ctx.fillRect(x,y,dx,dy);
    if (!delta && cells[i] && row%3===0 && col%3===2) {
      const [,vx,vz]=cells[i];
      if (Math.hypot(vx,vz)<1e-7) continue;
      ctx.save();
      ctx.translate(x+dx/2,y+dy/2);
      ctx.rotate(Math.atan2(vz,vx));
      ctx.strokeStyle=f>.5?'#ffffffaa':'#063d59aa';
      ctx.lineWidth=2;
      ctx.beginPath();ctx.moveTo(-12,0);ctx.lineTo(12,0);ctx.lineTo(4,-5);
      ctx.moveTo(12,0);ctx.lineTo(4,5);ctx.stroke();ctx.restore();
    }
  }
  const i=sampleIndex??Math.floor(cells.length/2), col=i%cols, row=Math.floor(i/cols);
  const x=(col+.5)*dx, y=(row+.5)*dy;
  ctx.beginPath();ctx.arc(x,y,15,0,2*Math.PI);
  ctx.strokeStyle='#153441';ctx.lineWidth=8;ctx.stroke();
  ctx.strokeStyle='#ffd66f';ctx.lineWidth=4;ctx.stroke();
  ctx.fillStyle='#102d3bcc';ctx.fillRect(16,16,350,44);
  ctx.fillStyle='white';ctx.font='22px monospace';ctx.fillText('+X →   +Z ↓   2 m',25,45);
  ctx.fillRect(258,35,2*dx/pitch,4);
  text('legend',(savedGrid?'存档地图':frame!==null && frame+1!==shown.seq?'该步无留图，显示最新地图':'地图')+
    ' #'+shown.seq+' · '+sec(e.a.elapsed_s)+'　'+(delta?'蓝 − / 橙 +　±':'浅 → 深　0 – ')+short(peak)
    +' m　'+(delta?'':'箭头为流向　')+'灰黑缺测　'+ms(shown.map_ms));
  text('point','X '+short(e.x_m+(col-(cols-1)/2)*pitch)+'　Z '+short(e.z_m+(row-(rows-1)/2)*pitch)+' m');
  for (const [k,p] of [['A',a[i]],['B',b?.[i]]]) {
    if (!b && k==='B') continue;
    const line=document.createElement('div');
    line.textContent=k+'　'+(p?'深 '+short(p[0])+' m　流速 ('+short(p[1])+', '+short(p[2])+') m/s　床 '+short(p[3])+' m':'缺测');
    $('reading').append(line);
  }
}
async function init() {
  schema=await api('');
  for(const [id,s] of Object.entries(schema.sources)) $('source').add(new Option(s.name,id));
  $('source').value='6070-43';
  $('source').onchange=()=>text('sourceInfo',sourceInfo(schema.sources[$('source').value]));
  $('source').onchange();
  for (const mode of ['edit','view','compare']) $(mode).onclick=()=>submit({source:$('source').value,mode});
  for (const b of document.querySelectorAll('[data-op]')) b.onclick=()=>operate(b.dataset.op);
  for (const key of ['depth_m','vx_m_s','vz_m_s','stock_m3','injected_m3','mass_error']) {
    $('metric').add(new Option(schema.metrics[key].join(' '),key));
  }
  $('metric').onchange=renderFrame;
  $('raw').onclick=()=>{precise=!precise; text('raw',precise?'简洁显示':'原始精度'); renderFrame();};
  $('latest').onclick=()=>selectFrame(null);
  $('map').onclick=event=>{
    if (!grid) return;
    const rect=$('map').getBoundingClientRect();
    sampleIndex=Math.floor((event.clientY-rect.top)/rect.height*grid.rows)*grid.cols+
      Math.floor((event.clientX-rect.left)/rect.width*grid.cols);
    drawMap();
  };
  $('center').onclick=()=>{sampleIndex=null; drawMap();};
  $('layer').onchange=drawMap;
  $('copy').onclick=async()=>{
    try {
      await navigator.clipboard.writeText($('cmd').textContent);
      text('copy','已复制');setTimeout(()=>text('copy','复制命令'),1300);
    } catch {note('浏览器没有剪贴板权限，请手动复制命令');}
  };
  window.onhashchange=()=>{const id=location.hash.slice(1); if (id!==selected && /^[0-9a-f]{32}$/.test(id)) choose(id);};
  async function poll() {
    await refresh();
    setTimeout(poll,current?.status==='running'?500:1400);
  }
  poll();
}
init().catch(e=>note(e.message));
