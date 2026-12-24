// 海床慢加载试件。三维弹簧格的结点存三向位移，坐标依次为 X、Z、向下深度。
// 以下刚度、摩擦和加载档位只用于对照。单位 m、MPa、t。
import {density,halfStencil,bondCapacity,detach} from "./model.mjs";

const gravity=.00981; // 1 t/m³ 的 1 m 柱重折算为 MPa
const modulus=12000;
const friction=.5;
const planes=halfStencil.map(dir=>dir.map(c=>c/Math.hypot(...dir)));

// 充能从零增加，初始浸水自重已平衡。最先能托住自身的上覆柱给出首次可能脱离的下限。
// 在此之前，任一竖直上行选区都是若干个净升力非正的柱段。
function aggregate(bed,rock,h) {
  const {n,ny,area,step}=bed, stride=h/step, m=n/stride, depth=ny/stride;
  if(!Number.isInteger(stride) || !Number.isInteger(depth) || depth<3) throw Error("拱升网格不能整分海床");
  const count=m*m*depth;
  const weight=new Float64Array(count), ore=new Float64Array(count);
  const pressure=new Float64Array(count), strength=new Float64Array(count);
  let limit=Infinity;
  for(let j=0;j<area;j++) {
    const col=Math.floor((j%n)/stride)+m*Math.floor(j/n/stride);
    let mass=0,stones=0;
    for(let k=0;k<ny;k++) {
      const i=k*area+j;
      if(!rock[i]) continue;
      const v=col+Math.floor(k/stride)*m*m;
      const load=(rock[i]===2 ? density.float : density.rock)-density.water;
      weight[v]++;
      pressure[v]+=gravity*step*(mass+.5*load);
      strength[v]+=bed.strength[i];
      mass+=load;
      if(rock[i]===2) {
        ore[v]++;
        limit=Math.min(limit,mass/++stones);
      }
    }
  }
  for(let v=0;v<count;v++) if(weight[v]) {
    pressure[v]/=weight[v]; strength[v]/=weight[v];
    weight[v]/=stride**3; ore[v]/=stride**3;
  }
  return {m,depth,count,weight,ore,pressure,strength,limit:Number.isFinite(limit)?limit:0};
}

// 每立方体的十二条棱和十二条面对角线。共享边按贡献个数分摊。
function lattice(grid,h) {
  const {m,depth,count,weight,ore}=grid, w=m+1, nodes=w*w*(depth+1);
  const cellNodes=new Int32Array(count*8);
  const fixed=new Uint8Array(nodes), rhs=new Float64Array(3*nodes);
  for(let v=0;v<nodes;v++) {
    const x=v%w,z=Math.floor(v/w)%w;
    fixed[v]=+(x===0 || z===0 || x===m || z===m || v>=w*w*depth);
  }
  for(let i=0;i<count;i++) {
    const v=i%m+w*(Math.floor(i/m)%m)+w*w*Math.floor(i/(m*m));
    for(let c=0;c<8;c++) {
      const node=v+(c&1)+w*((c>>1)&1)+w*w*(c>>2);
      cellNodes[8*i+c]=node;
      if(!fixed[node]) rhs[3*node+2]-=gravity*h*ore[i]/8;
    }
  }
  // 预登记每根弹簧。刚度归一到单元面积，轴向伸长给出力，刚体转动的一阶伸长为零。
  const links=[],cornerLinks=[];
  for(let a=0;a<8;a++) for(let b=a+1;b<8;b++) {
    const dir=[0,1,2].map(k=>((b>>k)&1)-((a>>k)&1));
    const norm=Math.hypot(...dir);
    if(norm<1.5) cornerLinks.push([a,b,...dir,.25]); // 斜键两个端点投影各除以 √2
  }
  const index=new Map();
  const slots=new Int32Array(24*count);
  for(let i=0;i<count;i++) if(weight[i]) {
    for(let k=0;k<cornerLinks.length;k++) {
      const [a,b,dx,dz,dy,s]=cornerLinks[k];
      const u=cellNodes[8*i+a],v=cellNodes[8*i+b], id=u*nodes+v;
      if(!index.has(id)) {
        index.set(id,links.length);
        links.push([u*3,v*3,dx,dz,dy,s*modulus/(2.5*h)]);
      }
      slots[24*i+k]=index.get(id);
    }
  }
  const data=Array.from({length:6},(_,k)=>Float64Array.from(links,v=>v[k]));
  const [u,v,dx,dz,dy,k0]=data, bonds=new Float64Array(u.length);
  const diag=new Float64Array(rhs.length), contribution=new Float64Array(u.length);
  // 单元内各弹簧共用松弛时间，黏性伸长可用八角点的历史位移等价表示。
  // Maxwell 串联元件后向欧拉，弹性增量比率 1/(1+dt/tau)。dt=0 退化为纯弹性。
  const memory=new Float64Array(24*count), ratio=new Float64Array(count);
  const external=new Float64Array(rhs.length);
  function update(retention,charge,dt) {
    contribution.fill(0); diag.fill(0);
    for(let i=0;i<external.length;i++) external[i]=charge*rhs[i];
    for(let j=0;j<count;j++) if(weight[j]) {
      const tau=grid.strength[j]/2.4;
      ratio[j]=tau/(tau+dt);
      const w=weight[j]*retention[j]*ratio[j];
      for(let k=0;k<24;k++) {
        const e=slots[24*j+k];
        contribution[e]+=w;
        if(!dt) continue;
        const a=24*j+3*cornerLinks[k][0],b=24*j+3*cornerLinks[k][1];
        const f=w*k0[e]*(dx[e]*(memory[a]-memory[b])+dz[e]*(memory[a+1]-memory[b+1])+dy[e]*(memory[a+2]-memory[b+2]));
        external[u[e]]+=dx[e]*f; external[v[e]]-=dx[e]*f;
        external[u[e]+1]+=dz[e]*f; external[v[e]+1]-=dz[e]*f;
        external[u[e]+2]+=dy[e]*f; external[v[e]+2]-=dy[e]*f;
      }
    }
    for(let e=0;e<u.length;e++) {
      const k=k0[e]*contribution[e];
      bonds[e]=k;
      for(const i of [u[e],v[e]]) {
        diag[i]+=k*dx[e]*dx[e];diag[i+1]+=k*dz[e]*dz[e];diag[i+2]+=k*dy[e]*dy[e];
      }
    }
    for(let j=0;j<diag.length;j++) {
      diag[j]=fixed[Math.floor(j/3)] || !diag[j] ? 0 : 1/diag[j];
      if(!diag[j]) external[j]=0;
    }
  }
  function apply(x,y) {
    y.fill(0);
    for(let e=0;e<u.length;e++) {
      const a=u[e],b=v[e];
      const f=bonds[e]*(dx[e]*(x[a]-x[b])+dz[e]*(x[a+1]-x[b+1])+dy[e]*(x[a+2]-x[b+2]));
      y[a]+=dx[e]*f;y[b]-=dx[e]*f;
      y[a+1]+=dz[e]*f;y[b+1]-=dz[e]*f;
      y[a+2]+=dy[e]*f;y[b+2]-=dy[e]*f;
    }
    for(let i=0;i<y.length;i++) if(!diag[i]) y[i]=0;
  }
  return {update,apply,diag,external,cellNodes,memory,ratio};
}

// 对角预条件共轭梯度。只计入已平衡的载荷档。
function balance({external,apply,diag},u) {
  const n=u.length, r=new Float64Array(n), p=new Float64Array(n), ap=new Float64Array(n);
  apply(u,ap);
  let source=0,residual=0;
  for(let i=0;i<n;i++) {
    const f=external[i];
    r[i]=f-ap[i];p[i]=r[i]*diag[i];
    source+=f*f*diag[i]; residual+=r[i]*p[i];
  }
  let iterations=0;
  while(residual>source*1e-12) {
    if(++iterations>800) throw Error("岩层变形未收敛");
    apply(p,ap);
    let dot=0,next=0;
    for(let i=0;i<n;i++) dot+=p[i]*ap[i];
    if(!(dot>0)) throw Error("弹簧格刚度异常");
    const alpha=residual/dot;
    for(let i=0;i<n;i++) {
      u[i]+=alpha*p[i];r[i]-=alpha*ap[i];
      next+=r[i]*r[i]*diag[i];
    }
    for(let i=0;i<n;i++) p[i]=diag[i]*r[i]+(next/residual)*p[i];
    residual=next;
  }
  return {iterations,error:source?Math.sqrt(residual/source):0};
}

// 单元中心的小应变应力。拉为正，初始有效围压抑制张开与摩擦滑移。
// 每个方向独立记录承载比例的历史最小值，下一载荷档按均值降低单元刚度。
function advance(grid,{cellNodes,memory,ratio},h,u,history,retention) {
  const {count,weight,pressure,strength}=grid;
  const mod=modulus/(2.5*4*h);
  let damaged=0,maximum=0,peakStrain=0,peakGradient=0;
  for(let i=0;i<count;i++) if(weight[i]) {
    let xx=0,zz=0,yy=0,xz=0,xy=0,zy=0;
    for(let c=0;c<8;c++) {
      const k=3*cellNodes[8*i+c];
      const x=(c&1)?1:-1,z=(c&2)?1:-1,y=(c&4)?1:-1;
      const j=24*i+3*c;
      const a=ratio[i]*(u[k]-memory[j]),b=ratio[i]*(u[k+1]-memory[j+1]),d=ratio[i]*(u[k+2]-memory[j+2]);
      memory[j]=u[k]-a; memory[j+1]=u[k+1]-b; memory[j+2]=u[k+2]-d;
      xx+=a*x; zz+=b*z; yy+=d*y;
      xz+=a*z+b*x; xy+=a*y+d*x; zy+=b*y+d*z;
      for(let bit=1;bit<=4;bit*=2) if(!(c&bit)) {
        const l=3*cellNodes[8*i+c+bit];
        peakGradient=Math.max(peakGradient,Math.hypot(u[l]-u[k],u[l+1]-u[k+1],u[l+2]-u[k+2])/h);
      }
      maximum=Math.max(maximum,-u[k+2]);
    }
    peakStrain=Math.max(peakStrain,Math.hypot(xx,zz,yy,xz/Math.SQRT2,xy/Math.SQRT2,zy/Math.SQRT2)/(4*h));
    const trace=mod*(xx+zz+yy)-pressure[i];
    xx=trace+2*mod*xx; zz=trace+2*mod*zz; yy=trace+2*mod*yy;
    xz*=mod;xy*=mod;zy*=mod;
    let kept=0;
    for(let q=0;q<planes.length;q++) {
      const [x,z,y]=planes[q];
      const a=xx*x+xz*z+xy*y,b=xz*x+zz*z+zy*y,d=xy*x+zy*z+yy*y;
      const normal=a*x+b*z+d*y;
      const shear=Math.sqrt(Math.max(0,a*a+b*b+d*d-normal*normal));
      const demand=Math.max(normal,shear-friction*Math.max(0,-normal));
      const id=i*9+q;
      if(demand>strength[i]) history[id]=Math.min(history[id],strength[i]/demand);
      kept+=history[id];
    }
    retention[i]=kept/9;
    if(kept<9) damaged++;
  }
  return {damaged,maximum,peakStrain,peakGradient};
}

// 顶面取岩柱第一格的上表面，使用八个弹簧结点的位移插值。
function surface(bed,rock,model) {
  const {n,step,area}=bed,{h,m,u}=model;
  const rise=new Float32Array(area);
  const w=m+1;
  for(let j=0;j<area;j++) {
    let i=j;
    while(i<rock.length && !rock[i]) i+=area;
    if(i>=rock.length) continue;
    const x=(j%n+.5)*step/h,z=(Math.floor(j/n)+.5)*step/h,y=Math.floor(i/area)*step/h;
    const q=Math.floor(x)+w*(Math.floor(z)+w*Math.floor(y));
    let d=0;
    for(let c=0;c<8;c++) {
      const a=c&1,b=(c>>1)&1,t=c>>2;
      d-=u[3*(q+a+w*(b+w*t))+2]*(1-Math.abs(x%1-a))*(1-Math.abs(z%1-b))*(1-Math.abs(y%1-t));
    }
    rise[j]=d;
  }
  return rise;
}

export function flexure(bed,rock,{h=240,steps=8,load=4,duration=8,checkRelease=true,snapshot}={}) {
  if(!Number.isInteger(steps) || steps<1 || !(load>=0 && duration>=0)) throw Error("无效加载方案");
  const grid=aggregate(bed,rock,h);
  const solver=lattice(grid,h);
  const u=new Float64Array(solver.external.length);
  const history=new Float32Array(9*grid.count).fill(1), retention=new Float64Array(grid.count).fill(1);
  const log=[];
  const model={h,m:grid.m,depth:grid.depth,log,history,u,weight:grid.weight};
  for(let k=1;k<=steps;k++) {
    const charge=load*k/steps;
    solver.update(retention,charge,duration/steps);
    const result=balance(solver,u);
    const stats=advance(grid,solver,h,u,history,retention);
    const rise=surface(bed,rock,model);
    const row={charge,surfaceMax:Math.max(...rise),...result,...stats};
    log.push(row);
    snapshot?.(rise,history);
    // 首次可挣脱就停止加载，不再让已脱离的部分继续经受海床约束。
    if(checkRelease && charge>=grid.limit) {
      const damage=transfer(bed,rock,model);
      const cut=detach(bed,rock,charge,damage.directed);
      row.gain=cut.gain;
      if(cut.gain>0) return {...model,damage,release:cut.mask};
    }
  }
  return model;
}

// 在细格连接中点三线性插值，网格外视作未损伤。每根键只存一次。
// 对照组在同一细格发出的各键间按原强度分摊损失，累计取整保证总量相等。
export function transfer(bed,rock,model) {
  const {m,h,history}=model;
  const {size,n,area,ny,step,strength}=bed;
  const stride=h/step, loss=new Float32Array(size*9);
  for(let i=0;i<history.length;i++) {
    if(history[i]===1) continue;
    const q=i%9,j=Math.floor(i/9);
    const [dx,dz,dy]=halfStencil[q];
    const x0=(j%m+.5)*stride-.5-.5*dx;
    const z0=(Math.floor(j/m)%m+.5)*stride-.5-.5*dz;
    const y0=(Math.floor(j/(m*m))+.5)*stride-.5-.5*dy;
    for(let y=Math.max(0,Math.floor(y0-stride)+1);y<Math.min(ny,y0+stride);y++)
      for(let z=Math.max(0,Math.floor(z0-stride)+1);z<Math.min(n,z0+stride);z++)
        for(let x=Math.max(0,Math.floor(x0-stride)+1);x<Math.min(n,x0+stride);x++)
          loss[(y*area+z*n+x)*9+q]+=(1-history[i])*(1-Math.abs(y-y0)/stride)*
            (1-Math.abs(z-z0)/stride)*(1-Math.abs(x-x0)/stride);
  }
  const directed=new Uint16Array(size*9), spread=new Uint16Array(size*9);
  const capacity=new Int32Array(9);
  let reduced=0,rough=0;
  for(let i=0;i<size;i++) {
    if(!rock[i]) continue;
    let affected=false;
    for(let q=0;q<9;q++) if(loss[9*i+q]>0) { affected=true;break; }
    if(!affected) continue;
    const x=i%n,z=Math.floor(i/n)%n;
    let total=0,damage=0;
    for(let q=0;q<9;q++) {
      const [dx,dz,dy]=halfStencil[q];
      const j=i+dx+n*dz+area*dy;
      const valid=x+dx>=0 && x+dx<n && z+dz>=0 && z+dz<n && rock[j];
      capacity[q]=valid ? bondCapacity(strength,rock,i,j,Math.abs(dx)+Math.abs(dz)+dy===1) : 0;
      total+=capacity[q];
      const d=Math.round(loss[9*i+q]*capacity[q]);
      directed[9*i+q]=d;
      damage+=d;
      if(d && dy && (dx || dz)) rough++;
    }
    if(!damage) continue;
    let partial=0,issued=0;
    for(let q=0;q<9;q++) {
      partial+=capacity[q];
      const d=Math.round(damage*partial/total)-issued;
      spread[9*i+q]=d;
      issued+=d;
    }
    if(damage!==issued) throw Error("方向对照强度损失不守恒");
    reduced+=damage;
  }
  return {directed,spread,reduced,rough};
}
