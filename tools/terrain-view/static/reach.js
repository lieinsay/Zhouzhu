'use strict';
const el = id => document.getElementById(id);
const fmt = (n,digits=2) => n==null?'—':n.toLocaleString('zh-CN',{maximumFractionDigits:digits});
const query = new URLSearchParams(location.search);
let report;
function row(id,values) {
  const tr=el(id).insertRow();
  for (const value of values) tr.insertCell().textContent=value;
}
function poolPanel(before,after,d) {
  const selector=el('station');
  for(const option of selector.options)option.disabled=!(before[option.value]?.days[d] && after[option.value]?.days[d]);
  if(selector.selectedOptions[0]?.disabled)selector.value=[...selector.options].find(o=>!o.disabled)?.value||'site';
  const station=selector.value;
  const has=before[station]?.days[d] && after[station]?.days[d];
  el('poolPanel').hidden=!has;if(!has)return;
  const level=el('poolDepth').value,mode=el('poolMode').value,notes=[];
  const shared={levels:'common',valley_arms:'common_valley_arms',cell_route:'common_cell_route',water_only:'common_water_without_flow_test'};
  el('poolRows').replaceChildren();
  for(const [side,m] of [['Before',before],['After',after]]) {
    const s=m[station],r=s.days[d],list=r[mode]?.[level]||[],p=list[0];
    el('pool'+side+'Name').textContent=m.label;
    const image=el('pool'+side),canvas=el('outline'+side),bounds=s.display;
    const draw=()=>{
      canvas.width=image.naturalWidth;canvas.height=image.naturalHeight;
      const ctx=canvas.getContext('2d');ctx.clearRect(0,0,canvas.width,canvas.height);
      if(!list.length || !canvas.width || !canvas.height)return;
      // Color only the outside of the measured footprint. Stroking each
      // triangle would display triangulation diagonals as water boundaries.
      const mask=document.createElement('canvas');mask.width=canvas.width;mask.height=canvas.height;
      const ink=mask.getContext('2d');ink.fillStyle='#f7cc73';ink.beginPath();
      for(const component of list)for(const poly of component.polygons) {
        poly.forEach(([x,z],i)=>{const px=(x-bounds[0])/(bounds[2]-bounds[0])*canvas.width,py=(bounds[3]-z)/(bounds[3]-bounds[1])*canvas.height;
          if(i)ink.lineTo(px,py);else ink.moveTo(px,py);});
        ink.closePath();
      }
      ink.fill();ctx.save();
      for(const [x,y] of [[-1,0],[1,0],[0,-1],[0,1]])ctx.drawImage(mask,x,y);
      ctx.globalCompositeOperation='destination-out';ctx.drawImage(mask,0,0);ctx.restore();
    };
    image.onload=draw;
    const url='/reach-data/'+r.map+'?sha='+m.assets[r.map];
    if(image.getAttribute('src')!==url)image.src=url;else if(image.complete)draw();
    const q=r.gates.gate_east_m3s;
    row('poolRows',[m.label,p?fmt(p.x_span_m,1)+' m':'未证实',p?fmt(p.width_quartiles_m[1])+' m':'—',
        p?fmt(p.area_m2,1)+' m²':'—',p?String(p.cell_count):'—',fmt(q[0],3)+' / '+fmt(q[1],3)+' m³/s']);
    const common=s[shared[mode]]?.[level]?.[0];
    const observed=Object.keys(s.days).join('、');
    notes.push(m.label+'（第 '+observed+' 天）'+(common?'有 '+fmt(common.x_span_m,1)+' 米':'未证实同址连续深段'));
  }
  const same=commonWetArea(before[station].days[d][mode]?.[level]||[],after[station].days[d][mode]?.[level]||[]);
  el('poolOverlap').textContent='两份床面在同一地面位置均符合所选条件的深水面积为 '+fmt(same,1)+' 平方米。';
  el('poolShared').textContent='把同一坐标在这些观测日的水深相交后，'+notes.join('，')+'。面积达到 8 公顷的湖盆另计，面积单独不能判定它与河流是否连通。';
  const key=station==='site'?'original':station;
  const distances=[before,after].flatMap(model=>{
    const branches=model.geology?.main_rock_storage?.filter(v=>v.registered_stations?.[key]);
    if(!branches?.length)return [];
    const nearest=Math.min(...branches.map(v=>v.registered_stations[key].distance_m));
    return [model.label+' '+fmt(nearest,1)+' 米'];
  });
  el('riverDistance').hidden=!distances.length;
  el('riverDistance').textContent='黄圈到各自床面上最近一条地形主支的距离为 '+distances.join('，')+'。';
  for(const [id,model] of [['pool3dBefore',before],['pool3d',after]]){
    const link=el(id);link.hidden=!model.pool_web || station==='lower' || (station==='upstream' && !model.upstream_station);
    if(link.hidden)continue;
    const u=new URL(model.pool_web);u.searchParams.set('day',d);
    if(station==='upstream')u.searchParams.set('station',String(model.upstream_station));
    link.href=u;
  }
}

function mainPools(models,d) {
  el('trunkStations').replaceChildren();
  for(const m of models)for(const river of m.days[d].island.rivers){
    const tr=el('trunkStations').insertRow();tr.insertCell().textContent=m.label;
    const cell=tr.insertCell(),label=river.rank+' 号';
    const source=m.pool_web||(m.source==='terrain-sample-v6-history'?'http://127.0.0.1:8657/water.html?run=seed42-terrain-v6-history&node=6068&island=1&year=0&seconds=27000':null);
    if(source){
      const url=new URL(source);url.searchParams.delete('station');url.searchParams.set('day',d);
      url.searchParams.set('catchment',river.rank);url.searchParams.set('view','region');
      const a=document.createElement('a');a.href=url;a.textContent=label+' ↗';cell.append(a);
    }else cell.textContent=label;
    tr.insertCell().textContent=fmt(river.length_m/1000,2)+' km';
    for(const p of river.stations)tr.insertCell().textContent=p.width_m>0?fmt(p.width_m)+' × '+fmt(p.max_depth_m):'中心线处无连续湿带';
  }
  el('mainPoolPanel').hidden=!models.some(m=>m.main_pools?.[d]);
  el('mainPoolRows').replaceChildren();
  for(const model of models) {
    const measured=model.main_pools?.[d];if(!measured)continue;
    for(const level of [3,4]) {
      const matches=measured.filter(v=>v.level_m===level),best=matches[0];
      row('mainPoolRows',[model.label,level+' m',matches.length+' 处',best?fmt(best.length_m,1)+' m':'未证实',
        best?fmt(best.entry_face_q_m3s,3)+' / '+fmt(best.exit_face_q_m3s,3)+' m³/s':'—',
        best?best.entry_xz.map(v=>fmt(v,1)).join(' / '):'—',best?fmt(best.mesh_edge_p50_m)+' m':'—']);
    }
  }
}

function drawRock(canvas,points,abscissa,roof) {
  if(!points.length || !canvas.clientWidth)return;
  const w=canvas.clientWidth,h=220,ratio=devicePixelRatio||1;
  canvas.width=Math.round(w*ratio);canvas.height=Math.round(h*ratio);
  const c=canvas.getContext('2d');c.scale(ratio,ratio);c.clearRect(0,0,w,h);
  const x0=abscissa[0],x1=abscissa[abscissa.length-1];
  const low=Math.floor(Math.min(...points.map(p=>p.rock),...(roof||[])))-1,high=Math.ceil(Math.max(...points.map(p=>p.bed)))+1;
  const X=x=>50+(x-x0)/(x1-x0||1)*(w-64),Y=y=>h-28-(y-low)/(high-low)*(h-44);
  c.font='12px sans-serif';c.fillStyle='#53645a';c.strokeStyle='#d1d8c9';
  for(const a of [0,.5,1]){const v=low+a*(high-low),y=Y(v);c.beginPath();c.moveTo(48,y);c.lineTo(w-12,y);c.stroke();c.fillText(fmt(v,1),0,y+4);}
  function line(values,color,dash=[]) {
    c.strokeStyle=color;c.lineWidth=2;c.setLineDash(dash);c.beginPath();
    values.forEach((v,i)=>{if(i)c.lineTo(X(abscissa[i]),Y(v));else c.moveTo(X(abscissa[i]),Y(v));});c.stroke();
  }
  c.fillStyle='#d5bd86';c.beginPath();
  points.forEach((p,i)=>i?c.lineTo(X(abscissa[i]),Y(p.bed)):c.moveTo(X(abscissa[i]),Y(p.bed)));
  for(let i=points.length-1;i>=0;i--)c.lineTo(X(abscissa[i]),Y(points[i].rock));c.closePath();c.fill();
  line(points.map(p=>p.bed),'#3a6255');line(points.map(p=>p.rock),'#705d46');
  if(roof)line(roof,'#326c8c',[5,4]);c.setLineDash([]);
  c.fillStyle='#53645a';c.fillText(fmt(x0)+' m',47,h-6);c.fillText(fmt(x1)+' m',w-58,h-6);
}
function geologyPanel(model) {
  el('rockPanel').hidden=!model.geology;
  if(model.geology){
    const picker=el('rockSite');
    for(const opt of picker.options)opt.disabled=!(opt.value in model.geology.sections);
    if(!(picker.value in model.geology.sections))picker.value='pool';
    const part=model.geology.sections[el('rockSite').value],p=part.point;
    drawRock(el('rockChart'),part.cross_section.map(v=>({bed:v.bed_m,rock:v.rock_m})),part.cross_section.map(v=>v.z_m-p.z_m));
    el('rockReading').textContent='绿线是源床面，棕线是基岩，夹层是覆土。固定测点的覆土厚 '+fmt(p.soil_m,3)+' 米，其中河流直接沉积后留在原地的有 '+fmt(p.alluvium_m,3)+' 米。按所在三角面最低顶点对应的溢口，测点能蓄水约 '+fmt(p.storage_depth_m,2)+' 米。';
    if(p.spill_exits?.length){
      const first=p.spill_exits[0];
      el('rockReading').textContent+=' 追到的溢口在（'+fmt(first.x_m)+', '+fmt(first.z_m)+'），高程 '+fmt(first.bed_m)+' 米，覆土厚 '+fmt(first.soil_m)+' 米。';
    }
    if(p.rock_only_spill_m!=null)el('rockReading').textContent+=' 在原网格单独取基岩求出口，岩石本身能在当前床面以上留住 '+
        fmt(p.retention_above_present_bed_without_cover_m,2)+' 米水。';
    el('rockLayers').replaceChildren();
    for(const layer of p.layers)row('rockLayers',[layer.material,fmt(layer.roof_m)+' m',fmt(layer.floor_m)+' m']);
  }
  const u=model.underground;el('undergroundPanel').hidden=!u;
  if(!u)return;
  el('undergroundCount').textContent='本岛有 '+u.covered+' 条覆土蓄水记录、'+u.open.length+' 条独立落水口至泉口的等效通路。';
  const chooser=el('undergroundPipe'),old=chooser.value;
  chooser.replaceChildren(...u.open.map(p=>new Option('通路 '+p.id,p.id)));
  chooser.parentElement.hidden=!u.open.length;el('undergroundChart').hidden=!u.open.length;
  if(u.open.some(p=>String(p.id)===old))chooser.value=old;
  const show=()=>{
    const p=u.open.find(t=>String(t.id)===chooser.value);
    if(!p){el('undergroundReading').textContent='没有可调查的独立落水口。';return;}
    drawRock(el('undergroundChart'),p.stations.map(v=>({bed:v.surface,rock:v.rock})),p.stations.map(v=>v.distance_m),
             p.interior_stations?p.stations.map(v=>v.roof_bound_m):null);
    el('undergroundReading').textContent='等效断面边长 '+fmt(p.side_m)+' 米，等效长度 '+fmt(p.surface_reference_m)+' 米。'+
      (p.interior_stations?'沿这条平面走向，要求中间 '+p.interior_stations+' 个站点均在岩面以下，连到两端至少需要 '+fmt(p.minimum_length_m)+' 米。虚线表示这个长度下界，洞壁和断面内部仍待生成。':'原档只有两个端点，中途埋深未知。');
  };
  chooser.onchange=show;show();
}
function render() {
  const before=report.cases[+el('reference').value],after=report.cases[+el('variant').value];
  const d=el('day').value,cut=el('cut').value,frame=el('frame').value,layer=el('layer').value;
  const whole=el('original3d');
  const u3d=new URL(after.pool_web||'http://127.0.0.1:8657/water.html?run=seed42-terrain-v6-history&node=6068&island=1&year=0&seconds=27000');
  u3d.searchParams.set('day',d);u3d.searchParams.delete('station');whole.href=u3d;
  whole.textContent=after.pool_web?'右图的整岛精确水情 ↗':'原样板的整岛精确水情 ↗';
  el('sections').replaceChildren();el('areas').replaceChildren();
  const comparison=[['before',before],['after',after]];
  for (const [side,model] of comparison) {
    el(side+'Name').textContent=model.label;
    const asset=model.source+'-'+d+'-'+frame+'-'+layer+'.png';
    el(side).src='/reach-data/'+asset+'?sha='+model.assets[asset];
    const date=model.days[d],s=date.sections[cut],v=s.velocity.east;
    const passes=z=>Object.values(date.routes[z]).some(Boolean);
    row('sections',[model.label,fmt(v.joined_q_m3s,3)+' m³/s',fmt(v.shared_area_m2)+' m²',
        fmt(v.normal_velocity_m_s,3)+' m/s',fmt(s.max_depth_m)+' m',fmt(s.longest_wet_m['0.01'])+' m',
        ['1.0','3.0','4.0'].map(z=>Number(z)+' m '+(passes(z)?'通':'断')).join(' / ')]);
    row('areas',[model.label,...['0.01','1.0','3.0','4.0'].map(z=>fmt(date.island.river_area_m2[z],1)+' m²')]);
  }
  el('condition').textContent='第 '+d+' 天当地降水 '+fmt(before.days[d].rain_mm)+' 毫米。两幅图使用同一相机和水深色标。';
  const rims=comparison.filter(([,m])=>m.days[d].island.rim_surface_out_m3s!=null)
    .map(([,m])=>m.label+' '+fmt(m.days[d].island.rim_surface_out_m3s,2)+' m³/s');
  el('rimFlow').hidden=!rims.length;el('rimFlow').textContent='此时全岛所有地表出口合计流出 '+rims.join('，')+'。';
  el('bank').textContent='在原上岸固定的 '+after.bed.stations+' 个位置，用 6.25 米短剖面量中点偏离两端连线的起伏。均方根从 '+
      fmt(before.bed.upper_bank_departure_m*100,2)+' 厘米变为 '+fmt(after.bed.upper_bank_departure_m*100,2)+' 厘米。120 米窗的地形高差分别为 '+
      fmt(before.bed.window_relief_m)+' 米和 '+fmt(after.bed.window_relief_m)+' 米。';
  el('backflow').textContent=comparison.map(([,m])=>{const v=m.days[d].sections[cut].velocity;
      return m.label+'西向过流 '+fmt(v.west.joined_q_m3s,4)+' m³/s，东向单侧落水 '+fmt(v.east.unjoined_q_m3s,4)+' m³/s';}).join('。')+'。';
  el('finding').textContent=after.finding||'';
  poolPanel(before,after,d);
  mainPools([before,after],d);
  geologyPanel(after);
  const u=new URL(location.href);u.search=new URLSearchParams({day:d,base:before.source,case:after.source,cut,frame,layer,
    station:el('station').value,depth:el('poolDepth').value,flow:el('poolMode').value,rock:el('rockSite').value});history.replaceState(null,'',u);
}
function dates() {
  const current=el('day').value||query.get('day')||'94';
  const options=Object.keys(report.cases[+el('variant').value].days).filter(d=>d in report.cases[+el('reference').value].days);
  el('day').replaceChildren(...options.map(d=>new Option('第 '+d+' 天',d)));
  if (options.includes(current)) el('day').value=current;
  render();
}
function storageChecks(checks) {
  if(!checks?.length)return;
  el('storagePanel').hidden=false;
  const select=el('storageSite');select.replaceChildren(...checks.map((s,i)=>new Option(s.label,String(i))));
  const show=()=>{
    el('storageRows').replaceChildren();
    for(const run of checks[+select.value].runs) {
      const value=run.levels['3.0'];if(!value)continue;
      row('storageRows',[run.label,value.mesh_edge_area_median_m==null?'—':fmt(value.mesh_edge_area_median_m)+' m',
        fmt(value.original_wet_area_m2,1)+' m²',fmt(value.overlapping_storage_m2,1)+' m²',
        value.maximum_storage_depth_upper_m<.01?'小于 1 cm':fmt(value.maximum_storage_depth_upper_m,2)+' m']);
    }
  };
  select.onchange=show;show();
}
fetch('/reach-data/report.json').then(r=>{if(!r.ok)throw Error('尚未登记相同天气的主槽对照');return r.json();}).then(data=>{
  report=data;
  for (const [i,m] of data.cases.entries()) {
    el('reference').add(new Option(m.label,String(i)));el('variant').add(new Option(m.label,String(i)));
  }
  const selected=data.cases.findIndex(c=>c.source===query.get('case')),base=data.cases.findIndex(c=>c.source===query.get('base'));
  el('variant').value=String(selected>=0?selected:1);if(base>=0)el('reference').value=String(base);
  for(const key of ['cut','frame','layer'])if([...el(key).options].some(o=>o.value===query.get(key)))el(key).value=query.get(key);
  for(const [key,param] of [['station','station'],['poolDepth','depth'],['poolMode','flow']])
    if([...el(key).options].some(o=>o.value===query.get(param)))el(key).value=query.get(param);
  const rock=query.get('rock')||(el('station').value==='site'?'pool':el('station').value);
  if([...el('rockSite').options].some(o=>o.value===rock))el('rockSite').value=rock;
  el('reference').onchange=el('variant').onchange=dates;
  for(const key of ['day','cut','frame','layer'])el(key).onchange=render;
  el('station').onchange=()=>{el('rockSite').value=el('station').value==='site'?'pool':el('station').value;render();};
  el('poolDepth').onchange=el('poolMode').onchange=render;
  el('rockSite').onchange=render;
  storageChecks(data.footprint_checks);dates();
  const section=location.hash.slice(1);
  if(['poolPanel','mainPoolPanel','storagePanel','rockPanel','undergroundPanel'].includes(section) && !el(section).hidden)el(section).scrollIntoView();
}).catch(e=>{el('condition').textContent=e.message;});
