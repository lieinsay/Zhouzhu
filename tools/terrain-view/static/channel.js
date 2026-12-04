'use strict';
const el=id=>document.getElementById(id);
const fmt=(n,d=1)=>Number(n).toLocaleString('zh-CN',{minimumFractionDigits:d,maximumFractionDigits:d});
const initial=new URLSearchParams(location.search);
let day=[72,74,79,85,94].includes(Number(initial.get('day')))?Number(initial.get('day')):85;
let layer=initial.get('layer')==='ground'?'ground':'water',report;
let baseline=initial.get('ref')==='v4'&&day===85?'v4':'v5';
function cells(body,values){
  const row=body.insertRow();for(const x of values)row.insertCell().textContent=x;return row;
}
function markSection(which,key){
  if(!report)return;
  const canvas=el(which+'Marks'),image=el(which),w=image.clientWidth,h=image.clientHeight;
  if(!w||!h)return;
  const scale=Math.min(2,devicePixelRatio||1);canvas.width=Math.round(w*scale);canvas.height=Math.round(h*scale);
  if(!el('showCut').checked)return;
  const c=canvas.getContext('2d');c.scale(scale,scale);
  const cam=report.camera, e=cam.eye,cs=Math.cos(cam.yaw),sn=Math.sin(cam.yaw),sp=Math.sin(cam.pitch),cp=Math.cos(cam.pitch);
  const f=(cam.rect[3]-cam.rect[1])/(2*Math.tan(Math.PI*cam.vertical_fov_degrees/360));
  const project=(x,y,z)=>{
    x-=e[0];y-=e[1];z-=e[2];const depth=-sn*cp*x-sp*y-cs*cp*z;
    return [w*(.5+f*(cs*x-sn*z)/(depth*(cam.rect[2]-cam.rect[0]))),
            h*(.5-f*(-sn*sp*x+cp*y-cs*sp*z)/(depth*(cam.rect[3]-cam.rect[1])))];
  };
  const old=which==='before'&&baseline==='v4';
  const s=(old?report.v4.opening:report[which].days[day]).sections[key],p=s.profile;
  c.beginPath();c.moveTo(...project(+key,p[0][2],p[0][0]));
  for(const r of p)c.lineTo(...project(+key,r[3],r[1]));
  c.strokeStyle='#273e34';c.lineWidth=1.6;c.stroke();c.setLineDash([4,4]);c.strokeStyle='#f8f3c9';c.stroke();c.setLineDash([]);
  if(Math.max(s.east_m3s,s.west_m3s)<(old?report.v4:report[which]).river_min_m3s)return;
  const z=s.positions_m[1],row=p.find(r=>z>=r[0]&&z<=r[1]);if(!row)return;
  const t=(z-row[0])/(row[1]-row[0]),y=(1-t)*row[2]+t*row[3],a=project(+key,y,z);
  c.beginPath();c.arc(a[0],a[1],4,0,2*Math.PI);c.fillStyle='#ffdc73';c.fill();c.strokeStyle='#273e34';c.stroke();
}
function profile(old,current){
  const canvas=el('profile'),rect=canvas.getBoundingClientRect(),ratio=Math.min(2,window.devicePixelRatio||1);
  canvas.width=Math.round(rect.width*ratio);canvas.height=Math.round(rect.height*ratio);
  const p=canvas.getContext('2d');p.scale(ratio,ratio);
  const w=rect.width,h=rect.height,lo=old[0][0],hi=old.at(-1)[1];
  const heights=[...old,...current].flatMap(r=>[r[2],r[3],r[2]+Math.max(0,r[4],r[6]),r[3]+Math.max(0,r[5],r[7])]);
  const floor=Math.floor(Math.min(...heights)),top=Math.max(floor+1,Math.ceil(Math.max(...heights)));
  const X=x=>50+(x-lo)/(hi-lo)*(w-65),Y=y=>h-29-(y-floor)/(top-floor)*(h-48);
  p.font='12px "Microsoft YaHei",sans-serif';p.fillStyle='#50655b';
  for(let n=0;n<=3;n++){const y=floor+(top-floor)*n/3;p.fillText(fmt(y,1),0,Y(y)+3);
    p.strokeStyle='#dee3db';p.beginPath();p.moveTo(X(lo),Y(y));p.lineTo(X(hi),Y(y));p.stroke();}
  p.fillText('床高 m',1,12);p.fillText(String(lo)+' m',X(lo),h-5);p.textAlign='right';p.fillText(String(hi)+' m',X(hi),h-5);p.textAlign='left';
  function line(data,color,dashed,wet){
    p.beginPath();p.strokeStyle=color;p.lineWidth=wet?2:1.5;p.setLineDash(dashed?[5,3]:[]);
    for(const r of data){
      let [a,b,u,v]=r;
      if(wet){
        // Draw both hydraulic sides of the actual interface when they disagree.
        for(const [da,db] of [[r[4],r[5]],[r[6],r[7]]]){
          if(Math.max(da,db)<=0)continue;
          const t=da===db?0:da/(da-db),start=da>0?0:t,end=db>0?1:t;
          p.moveTo(X(a+(b-a)*start),Y(u+da+(v+db-u-da)*start));
          p.lineTo(X(a+(b-a)*end),Y(u+da+(v+db-u-da)*end));
        }
      }else{p.moveTo(X(a),Y(u));p.lineTo(X(b),Y(v));}
    }
    p.stroke();p.setLineDash([]);
  }
  line(old,'#a87348',true,false);line(current,'#365845',false,false);line(current,'#25859a',false,true);
}
function draw(){
  if(!report)return;
  const key=el('section').value,old=report.before.days[day],now=report.after.days[day];
  if(day!==85)baseline='v5';
  el('baseline').value=baseline;el('baseline').disabled=day!==85;
  const reference=baseline==='v4'?report.v4.opening:old;
  for(const k of ['before','after']){
    const url=k==='before'&&baseline==='v4'?'/channel-data/v4-85-frame-'+layer+'.png':
      '/channel-data/'+k+'-'+(layer==='ground'?85:day)+'-frame-'+layer+'.png';
    if(el(k).getAttribute('src')!==url)el(k).src=url;
  }
  for(const k of ['before','after'])markSection(k,key);
  document.querySelectorAll('[data-day]').forEach(b=>b.setAttribute('aria-pressed',String(+b.dataset.day===day)));
  document.querySelectorAll('[data-layer]').forEach(b=>b.setAttribute('aria-pressed',String(b.dataset.layer===layer)));
  el('depthLegend').hidden=layer==='ground';
  el('weather').textContent='第 '+day+' 天降水 '+fmt(now.rain_mm,1)+' mm'+(layer==='ground'?'　·　等高距 5 m':'');
  const wet=(row)=>row.wet_m2['0.01']/10000;
  const currents=now.sections[key],ref=reference.sections[key];
  const established=Math.max(currents.east_m3s,currents.west_m3s)>=report.after.river_min_m3s;
  el('frameSummary').textContent='画内水深超过 1 cm 的面积从 '+fmt(wet(reference),2)+' 变为 '+fmt(wet(now),2)+' 公顷。'+
    (established?'所选断面净过流从每秒 '+fmt(ref.net_m3s,2)+' 变为 '+fmt(currents.net_m3s,2)+' 立方米。':
    '候选在所选断面的过流低于河流识别值，保留本日实际水深和露出的河床。');
  const tbody=el('sectionRows');tbody.replaceChildren();
  const variants=[['退回的 v5',old,report.before.river_min_m3s],['候选 v6',now,report.after.river_min_m3s]];
  if(day===85)variants.unshift(['旧河谷 v4',report.v4.opening,report.v4.river_min_m3s]);
  if(report.fine.days[day])variants.push(['候选独立细档',report.fine.days[day],report.after.river_min_m3s]);
  for(const [name,row,threshold] of variants){
    const s=row.sections[key],b=s.central_80_bounds_m,large=Math.max(s.east_m3s,s.west_m3s)>=threshold;
    cells(tbody,[name,fmt(s.net_m3s,3),large?fmt(s.positions_m[1],0):'—',large&&b?fmt(s.central_80_m,0)+' m（边界 '+fmt(b[0],0)+'～'+fmt(b[1],0)+' m）':'低于河流识别流量',fmt(s.wet_width_1cm_m,1)+' m']);
  }
  el('oldBedKey').textContent=baseline+' 床面';profile(reference.sections[key].profile,now.sections[key].profile);
  el('stations').textContent='固定 X = '+key+' m，纵坐标为世界 Z（米）。正净流量表示向东。';
  const history=el('history');history.replaceChildren();
  for(const d of report.dates){const a=report.before.days[d],b=report.after.days[d],s=b.sections[key];
    const present=Math.max(s.east_m3s,s.west_m3s)>=report.after.river_min_m3s;
    cells(history,[d+' 天',fmt(s.net_m3s,3),present?fmt(s.positions_m[1],0)+' m':'低于河流识别流量',fmt(wet(a),2)+' → '+fmt(wet(b),2)]).setAttribute('aria-current',String(d===day));}
  window.history.replaceState(null,'','?'+new URLSearchParams({day,layer,section:key,ref:baseline}));
}
document.querySelectorAll('[data-day]').forEach(b=>b.onclick=()=>{day=+b.dataset.day;draw();});
document.querySelectorAll('[data-layer]').forEach(b=>b.onclick=()=>{layer=b.dataset.layer;draw();});
el('section').onchange=draw;window.addEventListener('resize',draw);
el('baseline').onchange=()=>{baseline=el('baseline').value;draw();};
for(const k of ['before','after'])el(k).onload=()=>markSection(k,el('section').value);
el('showCut').onchange=()=>{for(const k of ['before','after'])markSection(k,el('section').value);};
fetch('/channel-data/report.json').then(r=>{if(!r.ok)throw Error('当前本机源包与河槽测量记录不匹配');return r.json();}).then(data=>{
  report=data;const keys=Object.keys(report.after.days[85].sections);
  const bank=data.current_bank;
  el('bankResult').textContent='开局主河上岸另取 '+bank.points+' 个真实水边位置，按 6.25 米的短断面量地面中点起伏。构造期风化前为 '+
    fmt(1000*bank.departure_m[0],1)+' 毫米，风化后为 '+fmt(100*bank.departure_m[1],1)+' 厘米，成熟岸坡仍有 '+
    fmt(100*bank.departure_m.at(-1),1)+' 厘米。这段岸的中位覆土厚 '+fmt(bank.current_cover_p10_p50_p90_m[1],2)+' 米，规则齿形仍待修正。';
  for(const k of keys)el('section').add(new Option('X = '+k+' m',k));
  el('section').value=keys.includes(initial.get('section'))?initial.get('section'):'23900';draw();
}).catch(e=>el('frameSummary').textContent=e.message);
