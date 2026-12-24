// 出海前瞬间的离散试验。深度向下，单位 m。没有岛的目标轮廓、厚度或出岛数。
// 数值仅用于同条件对照，不能充当正式生成器参数。
const length = 5760;
export const density = {rock:2.7, float:2, water:1}; // t/m³

// 同一连续场可在不同格距下独立取样。热源沿海底裂隙分布，另有斜交弱带。
export function seabed(seed, step) {
  let state = seed;
  const rand = () => (state = (Math.imul(1664525,state) + 1013904223) >>> 0) / 2**32;
  const phase = () => 2*Math.PI*rand();
  const p = Array.from({length:12},phase);
  const angle = phase(), co = Math.cos(angle), si = Math.sin(angle);
  const vents = Array.from({length:7}, (_,j) => ({
    x:(j-3)*350 + 240*(rand()-.5), z:1200*(rand()-.5), y:650*(rand()-.5),
    dx:460+480*rand(), dz:380+600*rand(), dy:230+300*rand()
  }));
  const faults = Array.from({length:5}, () => {
    const a = phase();
    return [Math.cos(a),Math.sin(a),1.6*rand()-.8,3000*(rand()-.5)];
  });
  const n = length/step, ny = n/2, area = n*n, size = area*ny;
  if (!Number.isInteger(ny) || n<12 || n>120) throw Error("实验格距不适用");
  // 0 海水，1 普通岩层，2 浮石。每列存量相同，区别在埋深和是否穿插。
  const flat = new Uint8Array(size), folded = new Uint8Array(size), diffuse = new Uint8Array(size);
  const strength = new Float32Array(size);
  for (let j=0;j<area;j++) {
    const x=(j%n+.5)*step-length/2, z=(Math.floor(j/n)+.5)*step-length/2;
    const u=x*co+z*si, v=z*co-x*si;
    const h=1450+110*Math.sin(x/790+p[0])+75*Math.cos(z/540+p[1]);
    const upper=300+95*Math.sin(u/650+p[2])+55*Math.cos(v/380+p[3])+22*Math.sin((x+z)/171+p[4]);
    let count=0, depthSum=0;
    for (let k=0;k<ny;k++) {
      const i=k*area+j, y=(k+.5)*step;
      if (y<upper) continue;
      const du=u+90*Math.sin(v/191+y/222+p[5]);
      const dv=v+115*Math.cos(u/318-y/173+p[6]);
      const dy=y-h+150*Math.sin(u/238+v/196+p[7])+73*Math.cos(v/124+p[8]);
      let heat=0;
      for (const vent of vents) {
        const r=((du-vent.x)/vent.dx)**2 + ((dv-vent.z)/vent.dz)**2 + ((dy-vent.y)/vent.dy)**2;
        if(r<6) heat+=Math.exp(-r);
      }
      const pocket=Math.sin(x/171+y/81+p[9])*Math.cos(z/137-y/96+p[10]);
      const ore=heat+.27*pocket>.50;
      diffuse[i]=ore ? 2 : 1;
      flat[i]=folded[i]=1;
      if (ore) { count++; depthSum+=k; }
      let distance=Infinity;
      for (const [nx,nz,dip,offset] of faults)
        distance=Math.min(distance,Math.abs(nx*x+nz*z+dip*(y-h)-offset));
      // MPa。断层弱化，围岩层理强度随深度变化。
      strength[i]=(2.4+.7*Math.sin((y-h)/134+p[11]))*(.2+.8*Math.min(1,distance/130));
    }
    if(!count) continue;
    // A 沿缓变层位，B 沿原矿体的列均深度，C 原样。格心深度为 (k+.5) × step。
    for(const [field,start] of [[flat,Math.round(h/step-count/2)],
         [folded,Math.round(depthSum/count-(count-1)/2)]]) {
      for(let k=start;k<start+count;k++) {
        const i=k*area+j;
        if(k<0 || k>=ny || field[i]!==1) throw Error("分层对照超出岩柱");
        field[i]=2;
      }
    }
  }
  return {seed,step,n,ny,area,size,strength,flat,folded,diffuse};
}

// Dinic。源侧为一起向上移动的单元。整数容量便于逐项复核切断代价。
export class Cut {
  constructor(size) {
    this.s=size;
    this.t=size+1;
    this.head=new Int32Array(size+2).fill(-1);
    this.to=new Int32Array(20*size);
    this.next=new Int32Array(this.to.length);
    this.capacity=new Int32Array(this.to.length);
    this.edges=0;
  }
  link(i,j,forward,back=0) {
    const e=this.edges;
    this.to[e]=j; this.next[e]=this.head[i]; this.head[i]=e;
    this.to[e+1]=i; this.next[e+1]=this.head[j]; this.head[j]=e+1;
    this.capacity[e]=forward; this.capacity[e+1]=back;
    this.edges+=2;
  }
  solve() {
    const {s,t,to,head,next,capacity}=this;
    const level=new Int32Array(t+1), queue=new Int32Array(t+1), current=new Int32Array(t+1);
    function send(i,limit) {
      if(i===t) return limit;
      let left=limit;
      for(let e=current[i];e!==-1;e=current[i]=next[e]) {
        const j=to[e];
        if(!capacity[e] || level[j]!==level[i]+1) continue;
        const delta=send(j,Math.min(left,capacity[e]));
        capacity[e]-=delta; capacity[e^1]+=delta;
        left-=delta;
        if(!left) break;
      }
      return limit-left;
    }
    let flow=0;
    for(;;) {
      level.fill(-1); level[s]=0;
      queue[0]=s;
      let last=1;
      for(let h=0;h<last && level[t]===-1;h++) {
        const i=queue[h];
        for(let e=head[i];e!==-1;e=next[e]) {
          const j=to[e];
          if(capacity[e] && level[j]===-1) {
            level[j]=level[i]+1;
            queue[last++]=j;
          }
        }
      }
      if(level[t]===-1) return {flow,mask:Uint8Array.from(level.subarray(0,s),l=>+(l>=0))};
      current.set(head);
      flow+=send(s,1e9);
    }
  }
}

// 单位水平面积、单位试探位移的功，以 0.1 吨力/m² 计。只模拟竖直起拔。
// 轴向和面对角键分担强度，水平断面每格切断 1 根轴向键和 4 根斜键。
export const halfStencil=[[1,0,0],[0,1,0],[0,0,1],[1,1,0],[-1,1,0],
                   [1,0,1],[-1,0,1],[0,1,1],[0,-1,1]];
export function bondCapacity(strength,material,i,j,axial) {
  const contact=material[i]!==material[j] ? .45 : 1;
  return Math.round(Math.min(strength[i],strength[j])*contact*10000/9.81*(axial ? .5 : .125));
}

export function detach(bed, material, lift, loss=null) {
  const {n,ny,area,size,strength,step}=bed;
  const g=new Cut(size);
  const fixed=1e9;
  let available=0;
  for(let i=0;i<size;i++) {
    const m=material[i];
    if(!m) continue;
    const x=i%n, z=Math.floor(i/n)%n, y=Math.floor(i/area);
    const charge=m===2 ? lift-density.float : -density.rock;
    const net=Math.round(10*step*(charge+density.water));
    if(!x || !z || x===n-1 || z===n-1 || y===ny-1) {
      g.link(i,g.t,fixed);
    } else if(net>0) {
      g.link(g.s,i,net);
      available+=net;
    } else g.link(i,g.t,-net);
    let link=i*halfStencil.length;
    for(const [dx,dz,dy] of halfStencil) {
      const reduction=loss ? loss[link++] : 0;
      if(x+dx<0 || x+dx>=n || z+dz<0 || z+dz>=n || y+dy>=ny) continue;
      const j=i+dx+dz*n+dy*area;
      if(!material[j]) continue;
      const axial=Math.abs(dx)+Math.abs(dz)+dy===1;
      const bond=bondCapacity(strength,material,i,j,axial)-reduction;
      if(bond<0) throw Error("损伤超过原连接强度");
      // 下格不能穿过未脱离的上格。沿向上的路径必须把上方岩柱一同带走。
      g.link(i,j,bond,dy && axial ? fixed : bond);
    }
  }
  if(available>=fixed || g.edges>g.to.length) throw Error("超出小样规模");
  const {mask,flow}=g.solve();
  // 独立按选区边界累计原容量。每对残量的和不变，但单向键没有反向容量，
  // 所以按原始网络的端点类型恢复费用。
  let cost=0;
  for (let i=0;i<size;i++) {
    if(!material[i]) continue;
    const loaded=mask[i];
    const push=material[i]===2 ? lift-density.float : -density.rock;
    const net=Math.round(10*step*(push+density.water));
    const pinned=i%n===0 || i%n===n-1 || Math.floor(i/n)%n===0 || Math.floor(i/n)%n===n-1 || i>=size-area;
    if(pinned && loaded) throw Error("固定边界移动");
    if(!pinned) cost+=loaded ? Math.max(0,-net) : Math.max(0,net);
    if(!loaded) continue;
    for(let e=g.head[i];e!==-1;e=g.next[e]) {
      const j=g.to[e];
      if(j>=size || mask[j]) continue;
      if(i-j===area) throw Error("上升路径穿过围岩");
      const sum=g.capacity[e]+g.capacity[e^1];
      cost+=j-i===area ? sum-fixed : sum/2;
    }
  }
  if(cost!==flow) throw Error("断面代价与最大流不符");
  return {mask,gain:available-flow};
}

// 面连通分块。每块单独核算离水后的承载余量，不能让两座分离的岛共享浮力。
export function measure(bed, material, mask, lift) {
  const {n,ny,size,area,step}=bed;
  const seen=new Uint8Array(size), queue=new Int32Array(size);
  const parts=[];
  for(let start=0;start<size;start++) {
    if (!mask[start] || seen[start]) continue;
    let cells=1, ore=0, weight=0, mx=0, mz=0, bx=0, bz=0;
    let lo=ny,hi=0;
    const slices=new Array(ny).fill(0);
    const columns=new Set(), layers=new Map();
    queue[0]=start;
    seen[start]=1;
    for(let h=0;h<cells;h++) {
      const i=queue[h], x=i%n, z=Math.floor(i/n)%n, y=Math.floor(i/area);
      const floating=material[i]===2;
      const mass=floating ? density.float : density.rock;
      weight+=mass;
      mx+=mass*x; mz+=mass*z;
      if(floating) {
        ore++; bx+=x; bz+=z;
        if(!mask[i-area] || material[i-area]!==2)
          layers.set(i%area,(layers.get(i%area)??0)+1);
      }
      columns.add(i%area);
      slices[y]++;
      lo=Math.min(lo,y); hi=Math.max(hi,y);
      for(const j of [i-1,i+1,i-n,i+n,i-area,i+area]) {
        if(!mask[j] || seen[j]) continue;
        seen[j]=1;
        queue[cells++]=j;
      }
    }
    let near=0,run=0;
    for(const slice of slices) {
      run=slice>=.95*columns.size ? run+1 : 0;
      near=Math.max(near,run);
    }
    parts.push({
      cells, ore, rock:cells-ore, sandwich:[...layers.values()].filter(count=>count>1).length,
      footprint:columns.size,
      volumeKm3:cells*(step/1000)**3, heightM:(hi-lo+1)*step, nearFullM:near*step,
      liftRatio:lift*ore/weight,
      offsetM:ore ? step*Math.hypot(bx/ore-mx/weight,bz/ore-mz/weight) : null,
      slices
    });
  }
  return parts.sort((a,b)=>b.cells-a.cells);
}
