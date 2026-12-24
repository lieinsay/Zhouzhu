// 原位载荷扫描。沿用起拔的材料与断键强度，解除围岩约束。坐标按 X、Z、向下深度排列。
import {Cut, bondCapacity, density, halfStencil, measure} from "./model.mjs";

const immersed=(depth,line)=>Math.max(0,Math.min(1,depth+1-line));

// 计算自由块的瞬时整体加速度。在质心坐标系中重力不产生力矩。
// 均质立方格的自身惯量为 m/6（边长为 1 格）。只将刚体运动的竖直分量投影到断键模型。
function relativeLoads(bed,rock,cells,lift,line) {
  const {n,area}=bed;
  let mass=0,support=0,cx=0,cz=0,cd=0;
  const load=new Float64Array(cells.length);
  for(let j=0;j<cells.length;j++) {
    const i=cells[j], ore=rock[i]===2, depth=Math.floor(i/area);
    const m=ore ? density.float : density.rock;
    mass+=m; cx+=m*(i%n); cz+=m*(Math.floor(i/n)%n); cd+=m*depth;
    load[j]=(ore ? lift : 0)+density.water*immersed(depth,line);
    support+=load[j];
  }
  cx/=mass; cz/=mass; cd/=mass;
  let xx=mass/6,zz=mass/6,dd=mass/6,xz=0,xd=0,zd=0,tx=0,tz=0;
  for(let j=0;j<cells.length;j++) {
    const i=cells[j], x=i%n-cx, z=Math.floor(i/n)%n-cz, d=Math.floor(i/area)-cd;
    const m=rock[i]===2 ? density.float : density.rock;
    xx+=m*(z*z+d*d); zz+=m*(x*x+d*d); dd+=m*(x*x+z*z);
    xz-=m*x*z; xd-=m*x*d; zd-=m*z*d;
    tx-=z*load[j]; tz+=x*load[j];
  }
  // 消去深度轴的角加速度分量，再求另外两轴。
  xx-=xd*xd/dd; zz-=zd*zd/dd; xz-=xd*zd/dd;
  const det=xx*zz-xz*xz;
  const ax=(tx*zz-tz*xz)/det, az=(tz*xx-tx*xz)/det;
  for(let j=0;j<cells.length;j++) {
    const i=cells[j], x=i%n-cx, z=Math.floor(i/n)%n-cz;
    const m=rock[i]===2 ? density.float : density.rock;
    load[j]-=m*(support/mass+az*x-ax*z);
  }
  return load;
}

// 不允许相邻岩格上下穿透。上升侧相对另一侧所做的功必须大于断面阻力。
function fracture(bed,rock,cells,lift,line,index) {
  const {step,area,n,strength}=bed;
  if(cells.length<=1) return null;
  const loads=relativeLoads(bed,rock,cells,lift,line);
  const cut=new Cut(cells.length);
  let sum=0, rounded=0,available=0;
  for(let k=0;k<cells.length;k++) {
    index[cells[k]]=k+1;
    // 累计取整保持每块的竖直合力严格为零。
    sum+=loads[k]*step*10;
    const force=Math.round(sum)-rounded;
    rounded+=force;
    if(force>0) { cut.link(cut.s,k,force); available+=force; }
    if(force<0) cut.link(k,cut.t,-force);
  }
  if(rounded!==0 || available>=1e9) throw Error("自由块合力或容量异常");
  if(available) for(let k=0;k<cells.length;k++) {
    const i=cells[k];
    for(const [dx,dz,dy] of halfStencil) {
      const j=i+dx+dz*n+dy*area;
      if(!index[j]) continue;
      const axial=Math.abs(dx)+Math.abs(dz)+dy===1;
      const capacity=bondCapacity(strength,rock,i,j,axial);
      cut.link(k,index[j]-1,capacity,axial && dy ? 1e9 : capacity);
    }
  }
  for(const i of cells) index[i]=0;
  if(!available) return null;
  const {flow,mask}=cut.solve();
  return flow<available ? mask : null;
}

// 断开后，切割两侧分别按六面连通性找子块。重新编号后不再跨断口传力。
function groups(bed,cells,index,side) {
  const {n,area}=bed;
  const result=[];
  const dirs=[1,-1,n,-n,area,-area];
  for(let j=0;j<cells.length;j++) index[cells[j]]=side ? 1+side[j] : 1;
  for(const i of cells) {
    const id=index[i];
    if(!id) continue;
    const part=[i];
    index[i]=0;
    for(let j=0;j<part.length;j++) {
      for(const step of dirs) {
        const next=part[j]+step;
        if(index[next]===id) { index[next]=0; part.push(next); }
      }
    }
    result.push(part);
  }
  return result;
}

function piece(bed,rock,cells,lift,born) {
  const slices=new Int32Array(bed.ny);
  let ore=0;
  for(const i of cells) {
    ore+=+(rock[i]===2);
    slices[Math.floor(i/bed.area)]++;
  }
  const mass=ore*density.float+(cells.length-ore)*density.rock;
  const dry=ore*lift;
  // 没有惯性冲出水面的假定。升力不足时，用每个水平层的排水量解出停升水线。
  let limit=bed.ny;
  const wet=dry+cells.length*density.water;
  if(wet<=mass) {
    // 即使完全浸没也没有上升余量。只在出生水线做一次自由断裂检查。
    limit=0;
  } else if(dry<mass) {
    let budget=cells.length-(mass-dry)/density.water;
    for(let k=0;k<bed.ny;k++) {
      if(!slices[k]) continue;
      if(budget<=slices[k]) { limit=k+Math.max(0,budget)/slices[k]; break; }
      budget-=slices[k];
    }
  }
  return {cells,ore,mass,limit,born,canClear:dry>=mass,sinks:wet<mass};
}

export function emerge(bed,rock,mask,lift,steps=8) {
  if(!Number.isInteger(steps) || steps<1) throw Error("需要正整数档数");
  const index=new Int32Array(bed.size);
  const source=[];
  let top=bed.ny,base=0;
  for(let i=0;i<mask.length;i++) if(mask[i]) {
    const depth=Math.floor(i/bed.area);
    if(!rock[i] || !depth || depth===bed.ny-1 || i%bed.n===0 || i%bed.n===bed.n-1 ||
       Math.floor(i/bed.n)%bed.n===0 || Math.floor(i/bed.n)%bed.n===bed.n-1)
      throw Error("起拔体必须在固定边界以内");
    source.push(i);
    top=Math.min(top,depth); base=Math.max(base,depth+1);
  }
  if(!source.length) throw Error("缺少起拔体");
  let blocks=groups(bed,source,index).map(c=>piece(bed,rock,c,lift,top));
  const frames=[blocks];
  for(let k=0;k<=steps;k++) {
    const target=top+(base-top)*k/steps;
    const pending=blocks.slice();
    blocks=[];
    while(pending.length) {
      const part=pending.pop();
      const line=Math.max(part.born,Math.min(part.limit,target));
      const split=part.line===line ? null : fracture(bed,rock,part.cells,lift,line,index);
      if(!split) {
        blocks.push({...part,line});
        continue;
      }
      const children=groups(bed,part.cells,index,split);
      if(children.length<2) throw Error("无效的断裂面");
      for(const child of children) pending.push(piece(bed,rock,child,lift,line));
    }
    blocks.sort((a,b)=>b.cells.length-a.cells.length || a.cells[0]-b.cells[0]);
    frames.push(blocks);
  }
  return {top,base,frames};
}

// 末态按体积从大到小编号。沿最大可承重块回溯同一个祖先，避免每帧换岛。
// 无一块能离水时仍跟踪最大残块，另记承重失败。
export function history(bed,rock,mask,lift,steps=8) {
  const {top,base,frames}=emerge(bed,rock,mask,lift,steps);
  const last=frames.at(-1);
  const track=Math.max(0,last.findIndex(p=>p.canClear));
  const anchor=last[track].cells[0];
  const count=mask.reduce((s,v)=>s+v,0);
  const labels=new Uint32Array(bed.size);
  const history=[];
  for(const [k,blocks] of frames.entries()) {
    const previous=labels.slice();
    labels.fill(0);
    let clear=0,matched=0;
    const pieces=blocks.map((p,j)=>{
      const parent=previous[p.cells[0]];
      for(const i of p.cells) {
        if(!mask[i] || labels[i] || previous[i]!==parent) throw Error("岩格重复、越界或跨断口重连");
        labels[i]=j+1;
        matched++;
      }
      if(p.canClear) clear+=p.cells.length;
      return {parent,cells:p.cells.length,ore:p.ore,canClear:p.canClear,sinks:p.sinks,
        line:p.line??null,limit:p.limit,ratio:p.ore*lift/p.mass};
    });
    if(matched!==count) throw Error("脱离体体积不守恒");
    const focus=labels[anchor];
    const retained=Uint8Array.from(labels,id=>+(id===focus));
    const parts=measure(bed,rock,retained,lift);
    if(parts.length!==1 || parts[0].cells!==pieces[focus-1].cells) throw Error("主块连通性异常");
    const {slices,...metrics}=parts[0];
    history.push({focus,metrics,clear,pieces});
  }
  // 原始索引顺序，只存脱离单元的末态编号。利用 parent 即可复原任意档位。
  const ids=new Uint16Array(count);
  if(last.length>65535) throw Error("末态块数超限");
  let pos=0;
  for(const id of labels) if(id) ids[pos++]=id;
  return {top,base,steps,history,ids};
}
