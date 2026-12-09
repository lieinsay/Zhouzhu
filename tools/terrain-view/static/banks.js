'use strict';
const $=id=>document.getElementById(id);
const query=new URLSearchParams(location.search),format=(x,n=2)=>Number(x).toLocaleString('zh-CN',{maximumFractionDigits:n});
let report,site,scale=1,offset=[0,0],generation=0,photos={},drag=null,variant='',pendingDay=null;
const images=new Map();
function picture(name) {
  const url='/data/'+variant+'/'+name+'?sha='+report.assets[name];
  if(!images.has(url))images.set(url,new Promise((resolve,reject)=>{
    const img=new Image();img.onload=()=>resolve(img);img.onerror=()=>{images.delete(url);reject(Error('源图载入失败，请刷新该页'));};img.src=url;
  }));
  return images.get(url);
}
function place(c,point){return [(point[0]-site.width/2)*scale+site.width/2+offset[0],(point[1]-site.height/2)*scale+site.height/2+offset[1]];}
function draw(){
  if(!site)return;
  for(const side of ['old','new']){
    const canvas=$(side),ctx=canvas.getContext('2d');canvas.width=site.width;canvas.height=site.height;
    ctx.fillStyle='#dfdfd0';ctx.fillRect(0,0,canvas.width,canvas.height);
    const [left,top]=place(canvas,[0,0]);if(photos[side])ctx.drawImage(photos[side],left,top,site.width*scale,site.height*scale);
    for(const line of site.lines){
      if(line.kind===0?!$('axis').checked:!$('guide').checked)continue;
      ctx.beginPath();ctx.strokeStyle=line.kind===0?'#702f52':'#a34f0a';ctx.lineWidth=line.kind===0?1.8:1.4;
      if(line.ribbon && side==='old'){
        ctx.fillStyle='#934617';for(const p of line.old){const [x,y]=place(canvas,p);ctx.fillRect(x-1.7,y-1.7,3.4,3.4);}continue;
      }
      for(const [i,p] of line[side].entries()){const [x,y]=place(canvas,p);if(i)ctx.lineTo(x,y);else ctx.moveTo(x,y);}
      if(line.closed)ctx.closePath();ctx.stroke();
    }
    if(site.marker){
      const [x,y]=place(canvas,site.marker);ctx.beginPath();ctx.arc(x,y,5.5,0,2*Math.PI);ctx.strokeStyle='#fff3d5';ctx.lineWidth=2.5;ctx.stroke();
      ctx.strokeStyle='#563f26';ctx.lineWidth=1;ctx.stroke();
    }
    const desired=site.span/(6*scale),magnitude=10**Math.floor(Math.log10(desired));
    const step=([5,2,1].find(v=>v*magnitude<=desired)||1)*magnitude;
    ctx.font='14px sans-serif';const x=15,y=canvas.height-18,w=step/site.span*canvas.width*scale;
    ctx.fillStyle='rgba(248,248,233,.85)';ctx.fillRect(x-5,y-22,Math.max(w,50)+11,30);
    ctx.fillStyle='#293e32';ctx.fillText((site.id==='original'?'约 ':'')+format(step,2)+' m',x,y-5);ctx.fillRect(x,y,w,3);
  }
}
function plot(section,day){
  $('sectionPlot').hidden=!section;if(!section)return;
  const c=$('cross'),w=c.clientWidth||600,h=185,dpr=devicePixelRatio||1;c.width=w*dpr;c.height=h*dpr;
  const ctx=c.getContext('2d');ctx.scale(dpr,dpr);ctx.clearRect(0,0,w,h);
  const groups=[['原床面',section.old,'#9f754d'],['曲线源床面',section.new,'#215f4c']];
  if($('layer').value==='water' && section.days?.[day]){
    groups.push(['原水面',section.days[day].old,'#719cc6'],['新水面',section.days[day].new,'#155b93']);
  }else if($('layer').value==='slice')groups.push(['切面高程',section.x.map(()=>site.datum),'#247399']);
  const values=groups.flatMap(g=>g[1]).filter(Number.isFinite);if(!values.length)return;
  const lo=Math.min(...values),hi=Math.max(...values),X=v=>62+(v-section.x[0])/(section.x.at(-1)-section.x[0])*(w-82),
        Y=v=>h-24-(v-lo)/(hi-lo||1)*(h-48);
  ctx.font='12px sans-serif';ctx.fillStyle='#556259';ctx.strokeStyle='#d5dccd';
  for(const f of [0,.5,1]){const v=lo+(hi-lo)*f,y=Y(v);ctx.beginPath();ctx.moveTo(56,y);ctx.lineTo(w-15,y);ctx.stroke();ctx.fillText(format(v,2),0,y+4);}
  for(const [name,series,color] of groups){ctx.strokeStyle=color;ctx.lineWidth=name==='原床面'?3:1.6;ctx.setLineDash(name==='原床面'?[5,3]:[]);ctx.beginPath();
    let active=false;series.forEach((v,i)=>{if(v==null){active=false;return;}if(active)ctx.lineTo(X(section.x[i]),Y(v));else ctx.moveTo(X(section.x[i]),Y(v));active=true;});ctx.stroke();}
  ctx.setLineDash([]);ctx.fillText(format(section.x[0],1)+' m',56,h-5);ctx.fillText(format(section.x.at(-1),1)+' m',w-51,h-5);
  $('crossnote').textContent='横轴为横穿岸边的距离，纵轴为高程（米）。棕色虚线为参考床面，绿色为曲线源床面，蓝色为所选水面。';
}
async function render(){
  if(!report)return;
  const seq=++generation;site=report.sites.find(s=>s.id===$('site').value)||report.sites[0];
  const layer=$('layer').value,day=$('day').value;
  $('day').disabled=layer!=='water';$('legend').hidden=layer==='bed';
  const resource=side=>layer==='water'?site.dates[day]?.[side]:site.images[side+'_'+layer];
  $('frame').textContent=pendingDay?'第 '+pendingDay+' 天的实水尚在复算，当前显示水平切岸。':layer==='water'?'岛历第 '+day+' 天 07:30。两边各从第零天按同一场雨雪求水。':
    layer==='slice'?'水平切面高程 '+format(site.datum,3)+' 米。蓝色标出低于该高程的地面，用来单独看岸形。':'裸床面取自生成器。两边使用同一相机、光照和颜色。';
  $('reading').textContent=site.note||({
    original:'反馈截图的原机位。把成形岸线和地形河心都关掉，可以直接看实际湿面。',
    upper:'原截图上方的 120 米岸段，河道、洼地和坡面薄水在这里可能相邻。',
    lower:'原机位画面下缘的独立湿边，与上方中段河岸隔着窄埂。第 72、74、79、85、94 天均有实际水面，可单独核对涨退水岸形与窄埂滞水。',
    river:'原调查窗中，按成形期有地表通流的岸线登记选点。水边会随当天水位移动。',
    axis:'地形河心取自谷底与汇流点。沿途实际有多少水，查看各日水面。',
    lake:'已登记湖盆的完整范围，水位由库存决定。低水时露出的部分在实际水面中显示为岸。',
    bend:'有来去水的弯岸，按物源支持的控制点定位。可对照裸床、切岸和实际涨退水。',
    lakeshore:'放大一个湖岸控制点。成形岸线用于生成床面，日常水边随湖面升降。',
    rock:'露岩岸。只把能用邻近同岩性剖面交叉核对的岩面曲率用于试算，未查明的硬折仍待验。'
  }[site.id]||'');
  const measured=site.readings?.[layer==='water'?day:'slice'],edges=site.edge_steps?.[day];let notes=[];
  if(measured?.old?.turn_p95!=null && measured?.new?.turn_p95!=null && layer!=='bed')notes.push(
    '在同一组世界坐标，每隔 1 米取水边交点，分别向两边量 2 米。转角的 95 分位由 '+format(measured.old.turn_p95,1)+'° 变为 '+format(measured.new.turn_p95,1)+'°'
    +(measured.new.turn_max!=null?'（最大转角 '+format(measured.old.turn_max,1)+'° 变为 '+format(measured.new.turn_max,1)+'°）':'')
    +'，新床面找到 '+measured.new.found+'/'+measured.new.samples+' 个交点'
    +(measured.new.multiple?'（其中 '+measured.new.multiple+' 条剖面存在多处干湿交点）':'')+'。');
  if(layer==='water' && edges)notes.push('画面内沿水量单元边一侧深过 1 厘米、另一侧干燥的边长由 '+format(edges.old,1)+' 米变为 '+format(edges.new,1)+' 米。这些位置还要分别辨认跌水和分面截断。');
  if(!notes.length)notes.push('橙线是成形岸线，橙点是登记断面，紫线是地形河心。关闭引导线后仍可检查真实水边。');
  $('material').textContent=notes.join(' ');
  plot(site.section,day);
  const u=new URL(location.href);u.search=new URLSearchParams({trial:variant,site:site.id,layer:pendingDay?'water':layer,day:pendingDay||day||'85',guide:$('guide').checked?'1':'0',axis:$('axis').checked?'1':'0'});history.replaceState(null,'',u);
  try{
    const [old,next]=await Promise.all([picture(resource('old')),picture(resource('new'))]);
    if(seq!==generation)return;photos={old,new:next};draw();
  }catch(e){if(seq===generation)$('frame').textContent=e.message;}
}
function load(data,first){
  const chosen=first?query.get('site'):$('site').value,day=pendingDay||(first?query.get('day'):$('day').value)||'85';
  report=data;$('site').replaceChildren(...data.sites.map(s=>new Option(s.label,s.id)));
  $('site').value=data.sites.some(s=>s.id===chosen)?chosen:'original';
  $('day').replaceChildren(...[72,74,79,85,94].map(d=>{
    const option=new Option('第 '+d+' 天'+(data.days.includes(d)?'':'（待回放）'),d);option.disabled=!data.days.includes(d);return option;
  }));
  $('day').value=[72,74,79,85,94].includes(Number(day))?day:'85';
  $('layer').querySelector('[value="water"]').disabled=!data.days.length;
  if(first){$('layer').value=['water','bed','slice'].includes(query.get('layer'))?query.get('layer'):'water';
    $('guide').checked=query.get('guide')==='1';$('axis').checked=query.get('axis')==='1';}
  if(pendingDay && data.days.includes(Number(pendingDay))){$('layer').value='water';pendingDay=null;}
  if($('layer').value==='water' && !data.days.includes(Number($('day').value))){pendingDay=$('day').value;$('layer').value='slice';}
  const s=data.source;
  $('stock').textContent='这份源床面'+(s.ribbons?.length?'沿 '+s.ribbons.length+' 段岸坡的实测断面生成连续曲线，并':'')+'在 '+s.active_bends+' 处做了局部曲线约束。覆土移走 '+format(s.cut_m3,3)+' 立方米，填入 '+format(s.fill_m3,3)+' 立方米。'+
    (s.ribbons?.length?'断面之间的岩面也在同岩层实测高程范围内重新分配，最大岩面高差变化 '+format(s.max_rock_change_m,2)+' 米。':'')+
    (s.rock_faces?'另在 '+s.rock_faces+' 个有剖面依据的原面内重建岩面。':'');
  $('limits').textContent='自然水边的规则锯齿、三角水片和缺少成因的硬折，均保留为网页验收项。'+
    (!data.days.length?'源床面与同高程切岸已就绪，实际水面会在对应回放完成后开放。':'已登记的实际水情为第 '+data.days.join('、')+' 天。');
  $('signature').textContent='参考床面 '+s.bed+'　曲线床面 '+s.topo_sha256;$('record').href='/data/'+variant+'/report.json';
  render();
}
async function read(first=false){
  try{const choices=await (await fetch('/api/variants',{cache:'no-cache'})).json();
    const pick=variant||query.get('trial');variant=choices.some(s=>s.id===pick)?pick:choices[0].id;
    $('variant').replaceChildren(...choices.map(s=>new Option(s.label,s.id)));$('variant').value=variant;
    const selected=variant,r=await fetch('/data/'+selected+'/report.json',{cache:'no-cache'});if(!r.ok)throw Error('尚未取得已登记的曲线源');
    const data=await r.json();if(variant!==selected)return;
    if(first||!report||data.source.topo_sha256!==report.source.topo_sha256||data.days.join()!==report.days.join()||data.revision!==report.revision)load(data,first);
  }catch(e){$('frame').textContent=e.message;}
}
for(const id of ['old','new']){
  const c=$(id);const point=e=>{const r=c.getBoundingClientRect();return [(e.clientX-r.left)/r.width*site.width,(e.clientY-r.top)/r.height*site.height];};
  c.addEventListener('pointerdown',e=>{if(!site||(e.button!==0&&e.button!==1))return;e.preventDefault();drag={id:e.pointerId,p:point(e),offset:offset.slice()};c.setPointerCapture(e.pointerId);});
  c.addEventListener('pointermove',e=>{if(!drag||drag.id!==e.pointerId)return;const p=point(e);offset=[drag.offset[0]+p[0]-drag.p[0],drag.offset[1]+p[1]-drag.p[1]];draw();});
  for(const name of ['pointerup','pointercancel','lostpointercapture'])c.addEventListener(name,()=>{drag=null;});
  c.addEventListener('auxclick',e=>e.preventDefault());
  c.addEventListener('wheel',e=>{if(!site)return;e.preventDefault();const p=point(e),next=Math.min(6,Math.max(1,scale*Math.exp(-e.deltaY*.0015)));
    offset=next===1?[0,0]:p.map((x,i)=>{const m=i?site.height/2:site.width/2;return x-m-(x-m-offset[i])*next/scale;});scale=next;draw();},{passive:false});
}
$('reset').onclick=()=>{scale=1;offset=[0,0];draw();};
$('variant').onchange=()=>{variant=$('variant').value;photos={};scale=1;offset=[0,0];pendingDay=null;read();};
$('site').onchange=()=>{scale=1;offset=[0,0];photos={};render();};
for(const k of ['day','layer'])$(k).onchange=()=>{pendingDay=null;
  if($('layer').value==='water' && !report.days.includes(Number($('day').value)))$('day').value=String(report.days.at(-1));render();};
for(const k of ['guide','axis'])$(k).onchange=()=>{draw();render();};
read(true);setInterval(()=>{if(!document.hidden && (!report || report.days.length<5))read();},15000);
