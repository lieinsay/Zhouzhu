const panelKeys=["start","wet","current"];
const panelTitles=["刚脱离海床","完全浸没 · 自由受力","逐步离水"];
function pct(count,total) {
  const value=100*count/total;
  if(value>0 && value<.1) return "<0.1%";
  if(value>99.9 && value<100) return ">99.9%";
  return value.toFixed(1)+"%";
}
const tracked=v=>v===3 || v===4;

// 先沿末态编号向前追溯母块，再按指定档位区分仍相连、自承、依水支撑和下沉。
function stageField(source,k) {
  const history=source.emergence.history;
  const frame=history[k];
  const parent=history.at(-1).pieces.map((p,i)=>{
    let id=i+1;
    for(let j=history.length-1;j>k;j--) id=history[j].pieces[id-1].parent;
    return id;
  });
  const field=decode(source);
  const ids=new Uint16Array(field.length);
  const labels=atob(source.labels);
  let pos=0,count=0;
  for(let i=0;i<field.length;i++) {
    if(field[i]<3) { field[i]=0; continue; }
    const id=parent[(labels.charCodeAt(pos)+256*labels.charCodeAt(pos+1))-1];
    pos+=2;
    ids[i]=id;
    if(id===frame.focus) count++;
    else field[i]=frame.pieces[id-1].canClear ? 5 : frame.pieces[id-1].sinks ? 7 : 6;
  }
  if(pos!==labels.length || count!==frame.metrics.cells) throw Error("追踪体积不一致");
  return {...source,field,ids,frame,line:frame.pieces[frame.focus-1].line};
}

function section({cut,record,tag}) {
  const {n,ny,field,line,ids}=record,z=Number(el("slice").value);
  const w=cut.clientWidth,h=cut.clientHeight;
  const f=Math.min(2,devicePixelRatio);
  cut.width=Math.round(w*f);cut.height=Math.round(h*f);
  const ctx=cut.getContext("2d");
  ctx.scale(f,f);
  const unit=Math.min((w-8)/n,(h-10)/ny);
  const left=(w-n*unit)/2,top=(h-ny*unit)/2;
  const colors={3:"#dbb78d",4:"#57c5b3",5:"#719fee",6:"#ffad68",7:"#ff7890"};
  ctx.fillStyle="#10212a";ctx.fillRect(0,0,w,h);
  const water=line===null ? 0 : top+line*unit;
  ctx.fillStyle="#163746";ctx.fillRect(0,water,w,h-water);
  ctx.beginPath();
  for(let y=0;y<ny;y++) for(let x=0;x<n;x++) {
    const i=(y*n+z)*n+x;
    if(!field[i]) continue;
    const X=left+x*unit,Y=top+y*unit;
    ctx.fillStyle=colors[field[i]];
    ctx.fillRect(X,Y,unit+.25,unit+.25);
    if(!tracked(field[i])) continue;
    for(const [d,s,t,u,v] of [[1,1,0,1,1],[-1,0,0,0,1],[n*n,0,1,1,1],[-n*n,0,0,1,0]]) {
      if(tracked(field[i+d])) continue;
      ctx.moveTo(X+s*unit,Y+t*unit);ctx.lineTo(X+u*unit,Y+v*unit);
    }
  }
  ctx.strokeStyle="#e9ffff";ctx.lineWidth=1.3;ctx.stroke();
  // 颜色相同的其他子块也可能互不相连，沿真实分块边界画出断口。
  ctx.beginPath();
  for(let y=0;y<ny;y++) for(let x=0;x<n;x++) {
    const i=(y*n+z)*n+x;
    if(field[i]<5) continue;
    const X=left+(x+1)*unit,Y=top+(y+1)*unit;
    if(field[i+1]>=5 && ids[i]!==ids[i+1]) { ctx.moveTo(X,Y);ctx.lineTo(X,Y-unit); }
    if(field[i+n*n]>=5 && ids[i]!==ids[i+n*n]) { ctx.moveTo(X,Y);ctx.lineTo(X-unit,Y); }
  }
  ctx.strokeStyle="#172532";ctx.lineWidth=1;ctx.stroke();
  if(line!==null) {
    ctx.beginPath();ctx.moveTo(0,water);ctx.lineTo(w,water);
    ctx.strokeStyle="#8fdffc";ctx.setLineDash([6,4]);ctx.stroke();
  }
  ctx.fillStyle="#d3eeef";ctx.font="bold 13px sans-serif";ctx.fillText(tag,12,h-12);
}

function loadScene() {
  const source=cases.find(c=>c.seed===+state.seed && c.lift===+state.lift && c.key===state.formation);
  const {history,steps}=source.emergence;
  const progress=Number(el("progress").value);
  const initial=source.parts.reduce((s,p)=>s+p.cells,0);
  for(const [i,pane] of panes.entries()) {
    const k=[0,1,1+progress][i];
    if(pane.source===source && pane.k===k && pane.mode===state.mode) continue;
    pane.source=source; pane.k=k; pane.mode=state.mode;
    pane.record=stageField(source,k);
    const {metrics:p,pieces,focus}=pane.record.frame;
    const text=pane.card.querySelector(".status");
    const part=pieces[focus-1];
    const stopped=!part.canClear && part.line!==null && part.line>=part.limit;
    text.classList.toggle("fail",!part.canClear);
    text.textContent=i===0 ? "起拔基准" : part.sinks ? "完全浸没仍会下沉" : stopped ? "停升 · 仍需海水支撑" :
      !part.canClear ? "自重超出升力" : i===2 && progress===steps ? "可独立承重" : "仍在水中";
    const values=[pct(p.cells,initial),p.nearFullM+" m",p.liftRatio.toFixed(3),pieces.length];
    pane.card.querySelectorAll("strong").forEach((e,j)=>e.textContent=values[j]);
    pane.mesh=skin(pane.record,state.mode);
    pane.gpu.upload(pane.mesh.vertices);
  }
  for(const id of ["seed","lift","formation","mode"]) for(const btn of el(id).querySelectorAll("button"))
    btn.setAttribute("aria-pressed",(btn.value||btn.textContent)===state[id]);
  const {metrics,pieces,focus,clear}=history[1+progress];
  const rest=clear-(pieces[focus-1].canClear ? metrics.cells : 0);
  const sunk=pieces.reduce((s,p,i)=>s+(i+1!==focus && p.sinks ? p.cells : 0),0);
  const fractions=[metrics.cells,rest,initial-metrics.cells-rest-sunk,sunk];
  el("step").textContent="水线档位 "+progress+" / "+steps;
  const additional=pieces.length-history[1].pieces.length;
  el("outcome").textContent="离水阶段新增 "+additional+" 块 · 共 "+pieces.filter(p=>p.canClear).length+" 块可自承";
  el("volumes").querySelectorAll("b").forEach((e,i)=>e.textContent=pct(fractions[i],initial));
  document.querySelectorAll(".strip i").forEach((e,i)=>e.style.width=100*fractions[i]/initial+"%");
  draw();slices();
}

el("progress").oninput=loadScene;
el("locate").onclick=()=>{
  const {field,n}=panes[2].record;
  const counts=new Uint32Array(n);
  for(let i=0;i<field.length;i++) if(tracked(field[i])) counts[Math.floor(i/n)%n]++;
  el("slice").value=counts.indexOf(Math.max(...counts));
  el("mark").checked=true;
  slices();draw();
};
