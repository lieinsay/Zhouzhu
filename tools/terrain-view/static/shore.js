'use strict';
const $ = id => document.getElementById(id);
const params = new URLSearchParams(location.search);
let view = params.get('view') === 'bank' ? 'bank' : 'frame';
let layer = ['ground','classes'].includes(params.get('layer')) ? params.get('layer') : 'water';
let wiping = params.get('layout') === 'wipe', report;
const fmt = (v,d=1) => v.toLocaleString('zh-CN',{minimumFractionDigits:d,maximumFractionDigits:d});
const url = file => '/shore-data/' + file;
function draw() {
  if (!report) return;
  for (const key of ['before','after']) $(key).src = url(key+'-'+view+'-'+layer+'.png');
  for (const key of ['river','lake']) $(key).src = url(key+'-'+view+'.png');
  document.querySelectorAll('[data-view]').forEach(b=>b.setAttribute('aria-pressed',String(view===b.dataset.view)));
  document.querySelectorAll('[data-layer]').forEach(b=>b.setAttribute('aria-pressed',String(layer===b.dataset.layer)));
  $('maps').classList.toggle('wiping',wiping); $('wipe').setAttribute('aria-pressed',String(wiping));
  $('divider').hidden=!wiping; $('legend').hidden=layer!=='classes'; $('depthLegend').hidden=layer!=='water';
  $('scale').textContent=(view==='frame'?'登记透视机位 · 视场角 38°':'同一块地面 · 120 × 58.8 米')+
    (layer==='ground'?(view==='frame'?' · 等高距 5 米':' · 等高距 0.5 米'):'');
  const before=report.opening.before,after=report.opening.after;
  const area=x=>x.frame.retained.lake_wet_m2/10000;
  const identity=after.fixed_lake.present
    ? '原湖内固定点目前所在的蓄水体面积为 '+fmt(after.fixed_lake.area_m2/10000,2)+' 公顷。'
    : '改后，原湖内的固定点已离开蓄水盆。';
  const fixed=b=>fmt(b.sites.old_lake_interior.depth_range_m[0],2);
  const classNote=layer==='classes'?' 河道身份按水力单元登记，邻面可同样有水；颜色交界处可切到实测水深核对。':'';
  const transects=after.sites.upper_wet_transects;
  const local=view==='bank'?' 改后，上半幅的 '+transects.count+' 条横断线中，'+transects.mixed+' 条经过干湿边界，'+transects.entirely_wet+' 条全湿，'+transects.entirely_dry+' 条全干。':'';
  const wet=a=>a.connected_surface.find(s=>s.minimum_depth_m===.01).wet_area_in_frame_m2/10000;
  $('opening').textContent='按原画幅内完整三角面计，达到 8 公顷的湖盆在画内实际蓄水面积由 '+fmt(area(before),2)+' 变为 '+fmt(area(after),2)+' 公顷。'+identity+'同一测点当时的地表水深由 '+fixed(before)+' 变为 '+fixed(after)+' 米。画内水深超过 1 厘米的面积由 '+fmt(wet(before),2)+' 增至 '+fmt(wet(after),2)+' 公顷。'+local+classNote;
  const row=report.controls[view];
  $('range').textContent='河岸图高差 '+fmt(row.river.min_m,3)+' 至 '+fmt(row.river.max_m,3)+' 米，湖岸图 '+fmt(row.lake.min_m,3)+' 至 '+fmt(row.lake.max_m,3)+' 米。两图共用对称色标，零附近 1 厘米内呈线性，两侧按对数展开。';
  const q=new URLSearchParams({view,layer,layout:wiping?'wipe':'pair'});
  history.replaceState(null,'','?'+q);
}
function readReport(data) {
  report=data;
  const names=['改前 · 初始岩面','第二阶段风化前','第二阶段风化后','河床下切后','河道输沙后','湖底落沙后','改前 · 最终地形'];
  function row(label,coarse,fine,strong) {
    const tr=$('stages').insertRow();tr.classList.toggle('important',strong);
    for (const value of [label,fmt(1000*coarse,2),fmt(1000*fine,2)]) tr.insertCell().textContent=value;
  }
  names.forEach((n,i)=>row(n,data.stages['8'][i],data.stages['16'][i],i===2));
  const b=data.beds;
  row('只修风化 · 最终地形',b.weather.departure_m,b['weather-fine'].departure_m,false);
  row('风化与河湖岸全部开启 · 最终地形',b.after.departure_m,b.fine.departure_m,true);
  const pitch=k=>[...new Set(b[k].old_level.pitch_m)].join('、');
  $('pitch').textContent='旧岸西段的齿距从 '+pitch('before')+' 米变成 '+pitch('before-fine')+' 米。上方同层石灰岩在旧法中按顶点一次判干湿，本段先出现高低齿，后来落下的砂砾降低了齿高。改后两档在固定参考点的绝对床高仍差 '+fmt(100*Math.abs(b.after.site_height_m-b.fine.site_height_m),2)+' 厘米。';
  if(Number.isFinite(b.after.window_relief_m))
    $('pitch').append(' 整个 120 米窗口的地面高差，旧粗档为 '+fmt(b.before.window_relief_m,2)+' 米，改后粗、细档分别为 '+fmt(100*b.after.window_relief_m,1)+' 和 '+fmt(100*b.fine.window_relief_m,1)+' 厘米。两档对这块地面有多平仍有分歧。');
  const river=b.river.river,lake=b.lake.lake;
  $('sediment').textContent='在独立的全岛试算中，河弯侵蚀 '+fmt((river.eroded_rock_m3+river.eroded_loose_solid_m3)/10000,1)+' 万立方米，其中 '+fmt(river.settled_solid_m3/10000,1)+' 万立方米在岛内落下，本批床沙转到内岸 '+fmt(river.inner_bar_solid_m3,0)+' 立方米。湖浪搬走 '+fmt(lake.eroded_loose_solid_m3,0)+' 立方米已登记砂砾，湖内沉积 '+fmt(lake.settled_solid_m3,0)+' 立方米。';
  fetch('/api/catalog').then(r=>r.json()).then(catalog=>{
    const available=new Set(catalog.shore_controls);
    for (const [kind,title,budget] of [['river','河岸',river],['lake','湖岸',lake]]) {
      if (!available.has('shore-'+kind)||!available.has('shore-weather')) continue;
      const line=document.createElement('p');
      line.append(title+'全岛单次柱高下降最大的测点（'+fmt(budget.peak_cut_m,2)+' 米）　');
      for (const [source,label] of [['shore-weather','作用前的对照床面'],['shore-'+kind,'单开'+title+'的床面']]) {
        const a=document.createElement('a');a.textContent=label+' ↗';
        a.href='/?'+new URLSearchParams({source,node:6068,island:1,station:'custom',mode:'base',x:budget.peak_x,z:budget.peak_z,span:180});
        line.append(a,'　');
      }
      $('bankSites').append(line);
    }
  }).catch(()=>{});
  for(const [id,run] of [['oldWater','v4'],['newWater','v5']])
    $(id).href='http://127.0.0.1:8652/water.html?run=seed42-terrain-'+run+'&node=6068&island=1&day=85&seconds=27000&station=4';
  draw();
}
document.querySelectorAll('[data-view]').forEach(b=>b.onclick=()=>{view=b.dataset.view;draw();});
document.querySelectorAll('[data-layer]').forEach(b=>b.onclick=()=>{layer=b.dataset.layer;draw();});
$('wipe').onclick=()=>{wiping=!wiping;draw();};
$('split').oninput=()=>$('maps').style.setProperty('--split',$('split').value+'%');
const maps=$('maps');
function moveDivider(e) {
  const rect=maps.getBoundingClientRect();
  $('split').value=String(100*(e.clientX-rect.left)/rect.width);
  maps.style.setProperty('--split',$('split').value+'%');
}
maps.onmousedown=e=>{if(e.button===1)e.preventDefault();};
maps.onauxclick=e=>{if(e.button===1)e.preventDefault();};
maps.onpointerdown=e=>{
  if(!report || (e.button!==1 && !(wiping && e.button===0)))return;
  e.preventDefault();
  if(!wiping){wiping=true;draw();}
  maps.setPointerCapture(e.pointerId);moveDivider(e);
};
maps.onpointermove=e=>{if(maps.hasPointerCapture(e.pointerId))moveDivider(e);};
maps.onpointerup=e=>{if(maps.hasPointerCapture(e.pointerId))maps.releasePointerCapture(e.pointerId);};
fetch(url('report.json')).then(r=>{if(!r.ok)throw Error('当前登记的源包与对比记录不匹配');return r.json();})
  .then(readReport).catch(e=>{$('opening').textContent=e.message;});
