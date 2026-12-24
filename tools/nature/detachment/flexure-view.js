const panelKeys=["baseline","spread","directed"];
const panelTitles=["无预损伤","等量分摊损伤","保留损伤方向"];
const figures=["海床竖向位移 · 米","受损岩层 · 当前档","起拔断口 · A 与 C"];
let source,damage,rise;
const units=(v,n=1)=>v.toFixed(n)+" m";
const base64=s=>Uint8Array.from(atob(s),c=>c.charCodeAt(0));

function changeLoad() {
  const k=+el("load").value;
  const stage=source.log[k-1],frame=source.frames[k-1];
  damage=frame ? base64(frame.damage) : new Uint8Array(source.m**3/2);
  rise=frame ? new Int32Array(base64(frame.rise).buffer) : new Int32Array(source.n**2);
  el("progress").textContent=k+" / "+source.frames.length;
  el("stats").textContent="单位浮力 "+(stage?.charge??0).toFixed(2)+" 吨力/m³　最高上拱 "+
    units(stage?.surfaceMax??0,2)+"　损伤单元 "+(stage?.damaged??0);
  el("focus").disabled=!damage.some(Boolean);
  slices();
}

function loadScene() {
  const target=cases.find(c=>c.seed===+state.seed && c.key===state.formation && c.duration===(state.mode==="slow"?8:0));
  if(target!==source) {
    source=target;
    el("load").value=el("load").max=source.log.length;
  }
  const onset=source.pair.findIndex(p=>p.onset);
  el("lift").querySelector("button").disabled=onset<0;
  if(onset<0 && state.lift==="onset") state.lift="6";
  const slot=state.lift==="onset" ? onset : source.pair.findIndex(p=>!p.onset && p.lift===+state.lift);
  const trial=source.pair[slot],reference=source.grids[slot][0];
  for(const [i,pane] of panes.entries()) {
    const record={n:source.n,ny:source.ny,step:source.step,grid:source.grids[slot][i]};
    record.field=decode(record);
    pane.record=record;
    if(!pane.cut.parentElement.matches("figure")) {
      const fig=document.createElement("figure"),caption=document.createElement("figcaption");
      caption.textContent=figures[i];
      pane.cut.setAttribute("aria-label",figures[i]);
      pane.cut.replaceWith(fig);
      fig.append(caption,pane.cut);
    }
    const {edgeM,taperShare,parts}=trial.variants[i];
    let changed=0;
    if(i && record.grid!==reference) for(let t=0;t<record.field.length;t++)
      changed+=+(record.field[t]!==panes[0].record.field[t]);
    const values=parts.length ? [units(edgeM,0),units(parts[0].nearFullM,0),(100*taperShare).toFixed(1)+"%",changed] : ["—","—","—",changed];
    pane.card.classList.toggle("attached",!parts.length);
    pane.card.querySelector(".status").textContent=!parts.length ? "未脱离" : i===0 ? "原始对照" : changed ? "与 A 比较" : "与 A 重合";
    pane.card.querySelectorAll("strong").forEach((v,j)=>v.textContent=values[j]);
    pane.mesh=skin(record,"body");
    pane.gpu.upload(pane.mesh.vertices);
  }
  el("compare").textContent="起拔浮力 "+trial.lift.toFixed(2)+" 吨力/m³　·　A 与 C 相差 "+trial.againstRaw.changed+" 格　·　B 与 C 相差 "+trial.againstEqual.changed+" 格";
  el("diff").disabled=!trial.againstRaw.changed;
  for(const id of ["seed","lift","mode","formation"]) for(const btn of el(id).querySelectorAll("button"))
    btn.setAttribute("aria-pressed",(btn.value||btn.textContent)===state[id]);
  changeLoad();draw();
}

function section({cut,key}) {
  const {n,ny,m}=source,z=+el("slice").value;
  const ctx=cut.getContext("2d"), f=Math.min(2,devicePixelRatio);
  const w=cut.clientWidth,h=cut.clientHeight;
  cut.width=Math.round(w*f);cut.height=Math.round(h*f);
  ctx.scale(f,f);
  ctx.fillStyle="#10232d";ctx.fillRect(0,0,w,h);
  if(key==="baseline") {
    const left=35,right=w-12,top=14,bottom=h-20;
    const max=Math.max(1,Math.ceil(Math.max(...source.log.map(a=>a.surfaceMax))));
    const min=Math.min(0,Math.floor(Math.min(...rise)/1000));
    const y=v=>bottom-(v-min)/(max-min)*(bottom-top);
    ctx.fillStyle="#abc5cf";ctx.font="12px sans-serif";
    for(const level of new Set([min,0,max/2,max])) {
      ctx.fillText(String(level),7,y(level)+4);
      ctx.strokeStyle=level===0 ? "#627d85" : "#2a414e";
      ctx.beginPath();ctx.moveTo(left,y(level));ctx.lineTo(right,y(level));ctx.stroke();
    }
    ctx.strokeStyle="#7ee0cd";ctx.lineWidth=2;ctx.beginPath();
    for(let x=0;x<n;x++) ctx.lineTo(left+x*(right-left)/(n-1),y(rise[n*z+x]/1000));
    ctx.stroke();
    return;
  }
  const size=Math.min(w/n,h/ny),left=(w-n*size)/2,top=(h-ny*size)/2;
  const a=panes[0].record.field,c=panes[2].record.field;
  ctx.beginPath();
  for(let y=0;y<ny;y++) for(let x=0;x<n;x++) {
    const i=(y*n+z)*n+x;
    if(!a[i]) continue;
    const X=left+x*size,Y=top+y*size;
    const ore=a[i]===2 || a[i]===4;
    const damageView=key==="spread";
    ctx.fillStyle=ore ? "#57c5b3" : "#dbb78d";
    ctx.globalAlpha=damageView ? .42 : c[i]>=3 ? 1 : .2;
    ctx.fillRect(X,Y,size+.3,size+.3);
    ctx.globalAlpha=1;
    if(damageView) {
      const j=(Math.floor(y*m/n)*m+Math.floor(z*m/n))*m+Math.floor(x*m/n);
      if(damage[j]) {
        ctx.fillStyle="rgba(254,95,72,"+(.25+.75*damage[j]/255)+")";
        ctx.fillRect(X,Y,size+.3,size+.3);
      }
    } else {
      if(a[i]!==c[i]) {
        ctx.fillStyle="#ffbe59";ctx.fillRect(X,Y,size+.3,size+.3);
      }
      if(a[i]<3) continue;
      for(const [d,s,t,u,v] of [[1,1,0,1,1],[-1,0,0,0,1],[n*n,0,1,1,1],[-n*n,0,0,1,0]]) {
        if(a[i+d]>=3) continue;
        ctx.moveTo(X+s*size,Y+t*size);ctx.lineTo(X+u*size,Y+v*size);
      }
    }
  }
  ctx.lineWidth=1.3;ctx.strokeStyle="#d6f4ff";ctx.stroke();
}

function locate(values,n) {
  const counts=new Float64Array(n);
  for(let i=0;i<values.length;i++) counts[Math.floor(i/n)%n]+=values[i];
  const z=counts.indexOf(Math.max(...counts));
  el("slice").value=Math.floor((z+.5)*source.n/n);
  el("mark").checked=true;
  slices();draw();
}
el("focus").onclick=()=>locate(damage,source.m);
el("diff").onclick=()=>locate(panes[0].record.field.map((v,i)=>+(v!==panes[2].record.field[i])),source.n);
el("load").oninput=changeLoad;
