const panelKeys=["flat","folded","diffuse"];
const panelTitles=["缓变单层","起伏单层","穿插矿体"];
function section({cut,record,tag}) {
  const {n,ny,field}=record, z=Number(el("slice").value);
  const ctx=cut.getContext("2d");
  const w=cut.clientWidth, h=cut.clientHeight;
  const f=Math.min(2,devicePixelRatio);
  cut.width=Math.round(w*f); cut.height=Math.round(h*f);
  ctx.scale(cut.width/n,cut.height/ny);
  const palette=["#14384a","#424f58","#24645f","#dbb78d","#57c5b3"];
  ctx.beginPath();
  for(let y=0;y<ny;y++) for(let x=0;x<n;x++) {
    const i=(y*n+z)*n+x;
    ctx.fillStyle=palette[field[i]];
    ctx.fillRect(x,y,1.05,1.05);
    if(field[i]<3) continue;
    for(const [d,s,t,u,v] of [[1,1,0,1,1],[-1,0,0,0,1],[n*n,0,1,1,1],[-n*n,0,0,1,0]]) {
      if(field[i+d]>=3) continue;
      ctx.moveTo(x+s,y+t); ctx.lineTo(x+u,y+v);
    }
  }
  ctx.lineWidth=1.4*n/w;ctx.strokeStyle="#e9ffff";ctx.stroke();
  ctx.setTransform(f,0,0,f,0,0);
  ctx.fillStyle="#0b161de6";ctx.fillRect(8,h-31,24,23);
  ctx.fillStyle="#f7fbfa";ctx.font="bold 13px sans-serif";ctx.fillText(tag,15,h-15);
}
// 只统计脱离后确实被两段浮石夹住的岩石，不把还在海床中的夹层计入。
function mostInclusions({n,ny,field}) {
  let best=-1,site=0;
  for(let z=0;z<n;z++) {
    let count=0;
    for(let x=0;x<n;x++) {
      let layers=0;
      for(let y=0;y<ny;y++) {
        const i=(y*n+z)*n+x;
        if(field[i]===4 && field[i-n*n]!==4) layers++;
      }
      if(layers>1) count++;
    }
    if(count>best) { best=count; site=z; }
  }
  return site;
}

function loadScene() {
  for(const pane of panes) {
    const record=cases.find(c=>c.seed===+state.seed && c.lift===+state.lift && c.key===pane.key);
    pane.record={...record,field:decode(record)};
    const p=record.parts[0];
    const text=pane.card.querySelector(".status");
    text.classList.toggle("fail",!p || p.liftRatio<1);
    text.textContent=!p ? "未脱离" : p.liftRatio<1 ? "离水后升力不足" : "升力足以负担自重";
    const values=p ? [p.nearFullM+" m",p.sandwich,p.liftRatio.toFixed(3),p.offsetM.toFixed(1)+" m"] : Array(4).fill("—");
    pane.card.querySelectorAll("strong").forEach((e,i)=>e.textContent=values[i]);
    pane.mesh=skin(pane.record,state.mode);
    pane.gpu.upload(pane.mesh.vertices);
  }
  for(const id of ["seed","lift","mode"]) for(const btn of el(id).querySelectorAll("button"))
    btn.setAttribute("aria-pressed",(btn.value||btn.textContent)===state[id]);
  const percent=p=>(p.record.overlapWithC*100).toFixed(1)+"%";
  el("overlap").textContent="脱离岩体的空间重合度　 A 与 C  "+percent(panes[0])+"　 ·　 B 与 C  "+percent(panes[1]);
  draw();slices();
}
el("locate").onclick=()=>{
  el("slice").value=mostInclusions(panes[2].record);
  el("mark").checked=true;
  slices();draw();
};
