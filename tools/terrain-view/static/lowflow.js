'use strict';
const el = id => document.getElementById(id);
const fmt = (n,p=1) => Number(n).toLocaleString('zh-CN',{maximumFractionDigits:p});
const query = new URLSearchParams(location.search);
let report;
const names = {empty:'原开局',land:'接入上年雨雪'};
function addRow(table,fields) {
  const row = table.insertRow();
  for (const value of fields) row.insertCell().textContent = value;
  return row;
}
function flow(s) {
  const q = s.east_m3s - s.west_m3s;
  if (q === 0) return '0 L/s';
  const magnitude = Math.abs(q);
  return (magnitude<1 ? fmt(1000*magnitude,magnitude<.001?3:1)+' L/s' : fmt(magnitude,2)+' m³/s') + (q>0?' 向东':' 向西');
}
function connection(row) {
  const r=row.routes['0.01'];
  return r.east && r.west ? '双向均有通路' : r.east ? '向东贯通' : r.west ? '向西贯通' : '未贯通';
}
function throughWidth(section,depth) {
  return Math.max(section.through.east.longest_wet_m[depth],section.through.west.longest_wet_m[depth]);
}
function daily(data) {
  if (!data) return;
  el('dailyPanel').hidden=false;
  const svg=el('inflowChart'), NS='http://www.w3.org/2000/svg';
  function draw(tag,props,text) {
    const node=document.createElementNS(NS,tag);
    for(const [key,value] of Object.entries(props)) node.setAttribute(key,value);
    if(text!==undefined) node.textContent=text;
    svg.append(node);
  }
  const peak=Math.max(...data.land.map(r=>r.surface_in),...data.empty.map(r=>r.surface_in));
  const top=Math.max(1,Math.ceil(peak/10000)*10000);
  const first=data.days[0],last=data.days.at(-1);
  const x=d=>74+(d-first)/(last-first)*765,y=q=>132-112*q/top;
  for(const volume of [0,top/2,top]) {
    draw('line',{x1:74,x2:839,y1:y(volume),y2:y(volume),stroke:'#c9d6ce'});
    draw('text',{x:66,y:y(volume)+4,'text-anchor':'end',fill:'#4d6459','font-size':12},fmt(volume,0));
  }
  for(const d of [first,55,61,67,last]) draw('text',{x:x(d),y:151,'text-anchor':'middle',fill:'#4d6459','font-size':12},'第 '+d+' 天');
  for(const [k,color,dashes] of [['land','#25859a',''],['empty','#a87348','6 3']]) {
    draw('polyline',{points:data[k].map(r=>x(r.day)+','+y(r.surface_in)).join(' '),fill:'none',stroke:color,'stroke-width':2.6,'stroke-dasharray':dashes});
  }
  const min=k=>Math.min(...data[k].map(r=>r.surface_in));
  el('dailyResult').textContent='这 25 天中，地表来水最少的一天，原开局有 '+fmt(min('empty'),1)+' m³，接入上年雨雪后有 '+fmt(min('land'),0)+' m³。下表另列每天 07:30 穿过所选断面的实测流量。';
}
function ledger() {
  const day = el('budgetDay').value;
  const cold=report.empty.days[day], warm=report.land.days[day];
  const labels={initial:'开始时地表存水',input:'区内收到的产流与直接降水',surface_in:'四周地表流入',ground_in:'区内泉口回补',
    surface_out:'四周地表流出',ground_out:'进入有记录的地下通路',seep:'其他河床下渗',evap:'水面蒸发',final:'次日地表存水'};
  el('ledger').replaceChildren();
  for (const [key,name] of Object.entries(labels)) addRow(el('ledger'),[name,fmt(cold.budget[key],1),fmt(warm.budget[key],1)]);
  const receivers=cold.springs.receivers;
  if (receivers.length===1) {
    const p=receivers[0], distance=Math.hypot(p.xz_m[0]-23900,p.xz_m[1]+32289)/1000;
    el('spring').textContent='原开局有 '+fmt(p.local_recharge_m3,1)+' m³ 渗入通向岛缘泉口的含水层。泉口距原测点约 '+fmt(distance,1)+
      ' 公里，这一天从整片含水层放出 '+fmt(p.store_release_m3,0)+' m³。该泉口所在格有 '+fmt(p.island_exit_m3,0)+
      ' m³ 地表水直接流出岛缘。同一天，岛上内陆泉口合计回补地表 '+fmt(cold.springs.all_release_m3-cold.springs.rim_release_m3,0)+' m³。';
  } else { el('spring').textContent='原开局区内的水渗入 '+receivers.length+' 处有记录的地下储水区。'; }
}
function render() {
  const day=el('day').value, cut=el('cut').value;
  const cold=report.empty.days[day], warm=report.land.days[day];
  el('rain').textContent='降水 '+fmt(cold.rain_mm,2)+' 毫米'+(cold.days_without_rain?' · 已连续 '+cold.days_without_rain+' 天无雨':'');
  const mapped=report.map_days.includes(+day);
  el('maps').hidden=el('mapKey').hidden=!mapped;
  if(mapped) for (const k of Object.keys(names)) el(k+'Map').src='/lowflow-data/'+k+'-'+day+'-frame-water.png';
  el('status').textContent='上一个岛年共 '+report.land.previous_days+' 天，实有降水 '+fmt(report.land.previous_rain_mm,0)+
    ' 毫米。两栏在游戏里的日期和天气相同。'+(mapped?'':'这一天有测流记录，可在三维水系查看水面。');
  el('waterView').href='http://127.0.0.1:8657/water.html?'+new URLSearchParams({run:'seed42-terrain-v6-history',node:6068,island:1,day,seconds:27000,station:4});
  el('widths').replaceChildren();el('history').replaceChildren();
  for(const k of Object.keys(names)) {
    const row=report[k].days[day],s=row.sections[cut];
    addRow(el('widths'),[names[k],flow(s),fmt(100*s.max_depth_m,1)+' cm',fmt(throughWidth(s,'0.01'))+' m',
      fmt(throughWidth(s,'0.3'))+' m',connection(row)]);
  }
  for(const d of report.dates) {
    const a=report.empty.days[d],b=report.land.days[d];
    const row=addRow(el('history'),[d+' 天',a.days_without_rain+' 天',flow(a.sections[cut]),flow(b.sections[cut]),
      fmt(100*b.sections[cut].max_depth_m)+' cm',connection(b)]);
    row.setAttribute('aria-current',String(+day===d));
  }
  if (warm.budget) el('budgetDay').value=day;
  ledger();
  const validation=report.physical_history||[];
  el('carryPanel').hidden=!validation.length;el('physical').replaceChildren();
  for(const row of validation) {
    const s=row.reach.sections[cut];
    addRow(el('physical'),[row.lead_days+' 天',flow(s),fmt(100*s.max_depth_m)+' cm',fmt(throughWidth(s,'0.01'))+' m',connection(row.reach)]);
  }
  window.history.replaceState(null,'','?'+new URLSearchParams({day,section:cut}));
}
fetch('/lowflow-data/report.json').then(r=>{
  if(!r.ok) throw Error('本机床面、天气或检查点与枯水实测未匹配。');
  return r.json();
}).then(data=>{
  report=data;
  daily(data.dry_daily);
  if(data.small_island) {
    const small=data.small_island,m=small.measurements;
    el('otherIsland').hidden=false;
    el('otherResult').textContent='在已发布的 6068 群按面积选取最小的副岛，选中了 '+small.island+' 号岛（'+fmt(small.area_km2,2)+
      ' 平方公里）。第 72 天 07:30，原开局全岛沿岛缘的地表出流为 '+fmt(1000*m.empty.rim_surface_out_m3s,2)+
      ' 升/秒，接入同一份上年雨雪后为 '+fmt(1000*m.land.rim_surface_out_m3s,2)+' 升/秒。这里量的是整圈岛缘，1 号岛表格量的是一条河的断面。';
  }
  for(const d of data.dates) el('day').add(new Option('第 '+d+' 天',d));
  for(const x of data.cut_eastings_m) el('cut').add(new Option('X = '+x+' m',x));
  for(const d of data.dates.filter(d=>data.empty.days[d].budget && data.land.days[d].budget)) el('budgetDay').add(new Option('第 '+d+' 天至次日 07:30',d));
  el('day').value=data.dates.includes(+query.get('day'))?query.get('day'):'72';
  el('cut').value=data.cut_eastings_m.includes(+query.get('section'))?query.get('section'):'23900';
  el('day').onchange=el('cut').onchange=render;
  el('budgetDay').onchange=ledger;
  render();
}).catch(e=>el('status').textContent=e.message);
