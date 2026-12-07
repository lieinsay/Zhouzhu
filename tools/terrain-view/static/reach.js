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
  const selector=el('station'),upstream=!!(before.upstream?.days[d] && after.upstream?.days[d]);
  selector.options[1].disabled=!upstream;
  if(!upstream && selector.value==='upstream')selector.value='site';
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
      ctx.strokeStyle='#f7cc73';ctx.lineWidth=1;
      for(const component of list)for(const poly of component.polygons) {
        ctx.beginPath();
        poly.forEach(([x,z],i)=>{const px=(x-bounds[0])/(bounds[2]-bounds[0])*canvas.width,py=(bounds[3]-z)/(bounds[3]-bounds[1])*canvas.height;
          if(i)ctx.lineTo(px,py);else ctx.moveTo(px,py);});
        ctx.closePath();ctx.stroke();
      }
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
  el('pool3d').hidden=!after.pool_web || (station==='upstream' && !after.upstream_station);
  if(after.pool_web){const u=new URL(after.pool_web);u.searchParams.set('day',d);
    if(station==='upstream')u.searchParams.set('station',String(after.upstream_station));
    el('pool3d').href=u;}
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
    el('rockLayers').replaceChildren();
    for(const layer of p.layers)row('rockLayers',[layer.material,fmt(layer.roof_m)+' m',fmt(layer.floor_m)+' m']);
  }
  const u=model.underground;el('undergroundPanel').hidden=!u;
  if(!u)return;
  el('undergroundCount').textContent='本岛有 '+u.covered+' 条覆土蓄水记录、'+u.open.length+' 条独立落水口至泉口的等效通路。';
  const chooser=el('undergroundPipe'),old=chooser.value;
  chooser.replaceChildren(...u.open.map(p=>new Option('通路 '+p.id,p.id)));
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
  el('original3d').search=new URLSearchParams({run:'seed42-terrain-v6-history',node:6068,island:1,year:0,day:d,seconds:27000});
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
  el('bank').textContent='在原上岸固定的 '+after.bed.stations+' 个位置，用 6.25 米短剖面量中点偏离两端连线的起伏。均方根从 '+
      fmt(before.bed.upper_bank_departure_m*100,2)+' 厘米变为 '+fmt(after.bed.upper_bank_departure_m*100,2)+' 厘米。120 米窗的地形高差分别为 '+
      fmt(before.bed.window_relief_m)+' 米和 '+fmt(after.bed.window_relief_m)+' 米。';
  el('backflow').textContent=comparison.map(([,m])=>{const v=m.days[d].sections[cut].velocity;
      return m.label+'西向过流 '+fmt(v.west.joined_q_m3s,4)+' m³/s，东向单侧落水 '+fmt(v.east.unjoined_q_m3s,4)+' m³/s';}).join('。')+'。';
  el('finding').textContent=after.finding||'';
  poolPanel(before,after,d);
  geologyPanel(after);
  const u=new URL(location.href);u.search=new URLSearchParams({day:d,base:before.source,case:after.source,cut,frame,layer,
    station:el('station').value,depth:el('poolDepth').value,flow:el('poolMode').value});history.replaceState(null,'',u);
}
function dates() {
  const current=el('day').value||query.get('day')||'94';
  const options=Object.keys(report.cases[+el('variant').value].days).filter(d=>d in report.cases[+el('reference').value].days);
  el('day').replaceChildren(...options.map(d=>new Option('第 '+d+' 天',d)));
  if (options.includes(current)) el('day').value=current;
  render();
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
  el('reference').onchange=el('variant').onchange=dates;
  for(const key of ['day','cut','frame','layer'])el(key).onchange=render;
  el('station').onchange=el('poolDepth').onchange=el('poolMode').onchange=render;
  el('rockSite').onchange=render;
  dates();
  if(location.hash==='#poolPanel' && !el('poolPanel').hidden)el('poolPanel').scrollIntoView();
}).catch(e=>{el('condition').textContent=e.message;});
