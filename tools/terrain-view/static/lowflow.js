'use strict';
const el = id => document.getElementById(id);
const fmt = (n,p=1) => Number(n).toLocaleString('zh-CN',{maximumFractionDigits:p});
const query = new URLSearchParams(location.search);
let report;
const names = {empty:'原开局',land:'接入上年雨雪'};
function sourceImage(img,name,sha) {
  const url='/lowflow-data/'+name+'-frame-water.png?sha='+encodeURIComponent(sha);
  if(img.getAttribute('src')!==url)img.src=url;
}
function addRow(table,fields) {
  const row = table.insertRow();
  for (const value of fields) row.insertCell().textContent = value;
  return row;
}
function flow(s) {
  return signedFlow(s.east_m3s-s.west_m3s);
}
function signedFlow(q) {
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
function drawCuts() {
  if(!report) return;
  const day=el('day').value,key=el('cut').value,points=report.projected_cuts?.[key];
  for(const mode of Object.keys(names)) {
    const img=el(mode+'Map'),canvas=el(mode+'Cut'),w=img.clientWidth,h=img.clientHeight;
    const scale=Math.min(2,devicePixelRatio||1);
    canvas.width=Math.round(w*scale);canvas.height=Math.round(h*scale);
    if(!points || !w || !h || !el('showCut').checked) continue;
    const ctx=canvas.getContext('2d');ctx.scale(scale,scale);
    function line(min,max,color,width,dash) {
      ctx.beginPath();ctx.strokeStyle=color;ctx.lineWidth=width;ctx.setLineDash(dash);
      for(let i=1;i<points.length;i++) {
        const a=points[i-1],b=points[i],lo=Math.max(min,a[0]),hi=Math.min(max,b[0]);
        if(hi<=lo)continue;
        function pixel(z) {
          const f=(z-a[0])/(b[0]-a[0]);
          const value=j=>a[j]+f*(b[j]-a[j]);
          return [w*(.5+value(1)/value(3)),h*(.5+value(2)/value(3))];
        }
        ctx.moveTo(...pixel(lo));ctx.lineTo(...pixel(hi));
      }
      ctx.stroke();
    }
    line(-Infinity,Infinity,'rgba(252,253,239,.85)',3,[]);
    line(-Infinity,Infinity,'#25473e',1.4,[5,4]);
    for(const band of Object.values(report[mode].days[day].sections[key].through)) {
      if(band.band_1cm_z_m) line(...band.band_1cm_z_m,'#de842e',4,[]);
    }
  }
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
  el('maps').hidden=el('mapKey').hidden=el('markToggle').hidden=!mapped;
  if(mapped) for (const k of Object.keys(names)) sourceImage(el(k+'Map'),k+'-'+day,report[k].days[day].map_sha256);
  el('status').textContent='上一个岛年共 '+report.land.previous_days+' 天，实有降水 '+fmt(report.land.previous_rain_mm,0)+
    ' 毫米。两栏在游戏里的日期和天气相同。'+(mapped?'':'这一天有测流记录，可在三维水系查看水面。');
  const target=report.three_d?.days?.[day]?.camera_target;
  if(target) el('status').textContent+='三维页的“反馈截图原位”是相机定位点，该点当天水深 '+fmt(100*target.depth_m,1)+' 厘米。跨谷测线另量河道里的流水。';
  el('waterView').href='http://127.0.0.1:8657/water.html?'+new URLSearchParams({run:'seed42-terrain-v6-history',node:6068,island:1,day,seconds:27000,station:4});
  const whole=new URL(el('waterView').href);whole.searchParams.delete('station');el('wholeView').href=whole.href;
  el('widths').replaceChildren();el('history').replaceChildren();
  for(const k of Object.keys(names)) {
    const row=report[k].days[day],s=row.sections[cut];
    addRow(el('widths'),[names[k],flow(s),fmt(100*s.max_depth_m,1)+' cm',fmt(throughWidth(s,'0.01'))+' m',
      fmt(throughWidth(s,'0.3'))+' m',connection(row)]);
  }
  const peaks=report.cut_eastings_m.map(x=>{
    const paths=warm.sections[x].through;
    const h=Math.max(paths.east.max_depth_m,paths.west.max_depth_m);
    return h===0?'未贯通':h>=1?fmt(h,2)+' 米':fmt(100*h,1)+' 厘米';
  });
  el('alongRiver').textContent='接入上年雨雪后，从西向东每隔 100 米量一次，贯通水带内的最深处依次为 '+peaks.join('、')+'。';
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
  window.history.replaceState(null,'','?'+new URLSearchParams({day,section:cut})+location.hash);
  drawCuts();
}
fetch('/lowflow-data/report.json').then(r=>{
  if(!r.ok) throw Error('本机床面、天气或检查点与枯水实测未匹配。');
  return r.json();
}).then(data=>{
  report=data;
  daily(data.dry_daily);
  if(data.three_d) {
    const days=Object.keys(data.three_d.days);
    if(days.length) el('checkedViews').textContent='第 '+days.join('、')+' 天，调查帧与三维直接跳日的 '+fmt(data.three_d.days[days[0]].cell_count,0)+' 个单元和湿面数据逐字节相同。';
  }
  const yearTrial=data.physical_history?.find(row=>row.map_sha256);
  if(yearTrial) {
    el('yearImages').hidden=false;
    sourceImage(el('landYearCompare'),'land-72',data.land.days[72].map_sha256);
    sourceImage(el('yearCompare'),'year-72',yearTrial.map_sha256);
    if(yearTrial.next_day_budget) {
      const b=yearTrial.next_day_budget;
      el('yearBudget').hidden=false;
      el('yearBudget').textContent='把完整上一年的存水带入以后，第 72 天到次日 07:30，这段河谷从四周流入 '+fmt(b.surface_in,0)+
        ' 立方米，流出 '+fmt(b.surface_out,0)+' 立方米，区内泉口回补 '+fmt(b.ground_in,1)+' 立方米，渗入有记录通路 '+fmt(b.ground_out,1)+' 立方米。';
      if(yearTrial.opening)el('yearBudget').textContent+='同一次回放到了第 85 天，画内深过 1 厘米的湿面为 '+
        fmt(yearTrial.opening.wet_area_1cm_m2/10000,2)+' 公顷，中段净过流 '+signedFlow(yearTrial.opening.net_m3s)+'。';
    }
  }
  if(data.independent_fine) {
    const fine=data.independent_fine,f=fine.sections['23900'],c=data.land.days[72].sections['23900'];
    const paired=fine.paired_coarse;
    el('finePanel').hidden=false;
    el('fineResult').textContent='两档用同一份天气，都按第 69 至 72 天各早晨的连续回放测量。把调查窗网距从 12.5 米减到 6.25 米，原断面的净流量由 '+(paired?signedFlow(paired.net_m3s):flow(c))+' 变为 '+flow(f)+
      '，最深处由 '+fmt(100*(paired?paired.peak.depth_m:c.max_depth_m))+' 厘米变为 '+fmt(100*f.max_depth_m)+' 厘米。单岛床面文件由 '+fmt(fine.coarse_bed_bytes/1e6,2)+
      ' 增至 '+fmt(fine.bed_bytes/1e6,2)+' MB。';
    if(paired?.through_1cm_m!=null) el('fineResult').textContent+='深过 1 厘米的贯通水带由 '+fmt(paired.through_1cm_m)+' 米宽变为 '+fmt(throughWidth(f,'0.01'))+' 米宽。';
    if(fine.deep_point) {
      const pt=fine.deep_point,delta=(m)=>(m<0?'低':'高')+fmt(100*Math.abs(m),1)+' 厘米';
      const stage=pt.coarse.stage_m==null?'该点在粗档为干地。':'水面比粗档'+delta(pt.fine.stage_m-pt.coarse.stage_m)+'。';
      el('fineBed').textContent='圆圈所在的同一坐标，粗档水深 '+fmt(100*pt.coarse.depth_m,1)+' 厘米，细档 '+fmt(100*pt.fine.depth_m,1)+' 厘米。'+
        (paired?'两个断面最深点相距 '+fmt(Math.abs(paired.peak.z_m-pt.z_m),1)+' 米。':'')+
        '圈内细档源床面比粗档'+delta(pt.fine.bed_m-pt.coarse.bed_m)+'，'+stage+
        '这里连在一起、深过半米的水面在调查框内有 '+fmt(pt.deep_patch.area_m2,1)+' 平方米。';
      if(pt.deep_patch.wet_source_vertices!=null)el('fineBed').textContent+='这片水域有 '+pt.deep_patch.wet_source_vertices+' 个原生网点深过半米。';
      const a=pt.coarse.column,b=pt.fine.column;
      if(a && b) {
        el('fineBed').textContent+='同一根岩土柱的基岩面比粗档'+delta(b.rock_m-a.rock_m)+'，覆盖层由 '+
          fmt(100*a.soil_m,1)+' 变为 '+fmt(100*b.soil_m,1)+' 厘米。';
        if(a.alluvium_m!=null && b.alluvium_m!=null) el('fineBed').textContent+='其中已登记的河积物由 '+fmt(100*a.alluvium_m,1)+' 变为 '+fmt(100*b.alluvium_m,1)+' 厘米。';
      }
      for(const side of ['coarse','fine']) {
        const point=pt[side].screen_fraction,mark=el(side+'Point');
        if(point) {mark.style.left=point[0]*100+'%';mark.style.top=point[1]*100+'%';mark.hidden=false;}
      }
    }
    sourceImage(el('coarseCompare'),'land-72',data.land.days[72].map_sha256);
    sourceImage(el('fineCompare'),'fine-72',fine.map_sha256);
    if(fine.formation_stages) {
      const names={registered:'登记岩面',initial:'时段起点',earlycreep:'前半段坡面输土后',weather:'风化后',incision:'河道下切后',
        bankwork:'河岸侧蚀后',dryload:'陆面输沙后',basin_candidate:'洼地初分来沙',basin_routed:'连通低地重新分沙',
        basin_fill:'洼地泥沙落床后',point_bar:'河道沙洲搬运后',lakefill:'洼地、沙洲及湖岸处理结束',latecreep:'后半段坡面输土后',repose:'松土滑落后'};
      el('stagePanel').hidden=false;
      const stage=(side,name)=>fine.formation_stages[side].find(p=>p.epoch===0 && p.phase===name);
      if(stage('fine','basin_routed')) {
        el('formationCause').hidden=false;
        el('formationCause').textContent='第一时段陆面输沙结束时，这个位置的覆土在两档分别为 '+fmt(100*stage('coarse','dryload').soil_m,2)+' 和 '+
          fmt(100*stage('fine','dryload').soil_m,2)+' 厘米。随后洼地初分泥沙厚 '+fmt(100*stage('coarse','basin_candidate').proposed_deposit_m,1)+
          ' / '+fmt(100*stage('fine','basin_candidate').proposed_deposit_m,1)+' 厘米，沿相连水底重新分配后实际落下 '+
          fmt(100*stage('coarse','basin_routed').proposed_deposit_m,1)+' / '+fmt(100*stage('fine','basin_routed').proposed_deposit_m,1)+' 厘米。';
        const a=stage('coarse','basin_candidate').supply,b=stage('fine','basin_candidate').supply;
        if(a && b) {
          el('stageInputs').textContent='这一时段落沙前，床面到溢口的高差为 '+fmt(100*(a.spill_m-a.bed_m),2)+' / '+
            fmt(100*(b.spill_m-b.bed_m),2)+' 厘米。粗细两档中，该柱分别代表 '+fmt(a.area_m2,2)+' / '+fmt(b.area_m2,2)+
            ' 平方米，沿水路分到它的年平均水量为 '+fmt(a.annual_surface_m3,1)+' / '+fmt(b.annual_surface_m3,1)+
            ' 立方米。整个成形时段送到这处的固体泥沙为 '+fmt(a.incoming_solid_m3,2)+' / '+fmt(b.incoming_solid_m3,2)+' 立方米。';
          const coarseArea=fine.deep_point.coarse.column.hectare,fineArea=fine.deep_point.fine.column.hectare;
          if(coarseArea && fineArea)el('stageInputs').textContent+='在最终床面上，周围同一公顷的河积物体积为 '+
            fmt(coarseArea.alluvium_bulk_m3,1)+' / '+fmt(fineArea.alluvium_bulk_m3,1)+' 立方米。';
        }
      }
      fine.formation_stages.coarse.forEach((p,i)=>{
        const other=fine.formation_stages.fine[i];
        const thickness=v=>fmt(100*v.soil_m,1)+' cm'+(v.proposed_deposit_m==null?'':'（拟落 '+fmt(100*v.proposed_deposit_m,1)+' cm）');
        addRow(el('stageRows'),[(p.phase==='registered'?'':'时段 '+(p.epoch+1)+' · ')+names[p.phase],thickness(p),thickness(other)]);
      });
    }
  }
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
  for(const k of Object.keys(names)) {
    el(k+'Map').onload=drawCuts;
    el(k+'Map').onerror=()=>{el('status').textContent='当前图像与登记读数没有配对成功。刷新本页可重新读取这次实测。';};
  }
  el('showCut').onchange=drawCuts;window.addEventListener('resize',drawCuts);
  render();
  const anchor=location.hash.slice(1);
  if(['finePanel','carryPanel'].includes(anchor) && !el(anchor).hidden) {
    const detail=el(anchor).querySelector('details:not([hidden])');
    if(detail) detail.open=true;
    el(anchor).scrollIntoView();
  }
}).catch(e=>el('status').textContent=e.message);
