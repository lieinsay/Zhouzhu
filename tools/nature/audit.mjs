// 只审查已交付的群级折线。相交意味着需要细查，不直接推定实体碰撞。
import {createHash} from "node:crypto";
import {distance} from "./recipe.mjs";

const rad=Math.PI/180;
const dot=(a,b)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
function basis({lat,lon}) {
  const u=lon*rad,v=lat*rad,a=Math.cos(u),b=Math.sin(u),c=Math.cos(v),s=Math.sin(v);
  return {up:[c*a,c*b,s],east:[-b,a,0],south:[s*a,s*b,-c]};
}
function onSphere(frame,x,z,radius) {
  const len=Math.hypot(x,z),f=len?Math.sin(len/radius)/len:0,h=Math.cos(len/radius);
  return frame.up.map((w,i)=>w*h+f*(x*frame.east[i]+z*frame.south[i]));
}
const side=(a,b,c)=>(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);
const apart=(a,b,c,d)=>Math.min(a,b)>Math.max(c,d)||Math.min(c,d)>Math.max(a,b);

// 最远点对必在凸包上。量取原岛局部米制平面上的最大水平跨度，避免朝向影响结果。
function diameter(loops) {
  const points=[];
  for(const loop of loops)for(let k=0;k<loop.length;k+=4)points.push([loop[k],loop[k+1]]);
  points.sort((a,b)=>a[0]-b[0]||a[1]-b[1]);
  const chain=pts=>{
    const hull=[];
    for(const p of pts) {
      while(hull.length>1 && side(hull.at(-2),hull.at(-1),p)<=0)hull.pop();
      hull.push(p);
    }
    hull.pop();
    return hull;
  };
  const ends=chain(points).concat(chain(points.reverse()));
  let longest=0;
  for(let i=1;i<ends.length;i++)for(let j=0;j<i;j++)
    longest=Math.max(longest,(ends[i][0]-ends[j][0])**2+(ends[i][1]-ends[j][1])**2);
  return Math.sqrt(longest);
}

function crossing(a,b) {
  if(apart(a.x0,a.x1,b.x0,b.x1)||apart(a.y0,a.y1,b.y0,b.y1))return false;
  for(const [p,q] of a.edges)for(const [r,s] of b.edges) {
    if(apart(p[0],q[0],r[0],s[0])||apart(p[1],q[1],r[1],s[1]))continue;
    if(side(p,q,r)*side(p,q,s)<=0 && side(r,s,p)*side(r,s,q)<=0)return true;
  }
  const contains=(shape,[x,y])=>{
    let inside=false;
    for(const [p,q] of shape.edges)if((p[1]>y)!==(q[1]>y) && x<p[0]+(y-p[1])*(q[0]-p[0])/(q[1]-p[1]))inside=!inside;
    return inside;
  };
  return a.starts.some(p=>contains(b,p))||b.starts.some(p=>contains(a,p));
}
function project(shape,anchor,frame,radius) {
  const src=basis(anchor);
  return shape.islands.map(({id,loops})=>{
    const obj={id,edges:[],starts:[],x0:Infinity,x1:-Infinity,y0:Infinity,y1:-Infinity};
    for(const loop of loops) {
      let last;
      for(let k=0;k<loop.length;k+=4) {
        const p=onSphere(src,loop[k],loop[k+1],radius),scale=radius/dot(frame.up,p);
        if(!(scale>0))throw Error("轮廓超出共同切平面");
        const x=dot(frame.east,p)*scale,y=dot(frame.south,p)*scale,point=[x,y];
        obj.x0=Math.min(obj.x0,x);obj.x1=Math.max(obj.x1,x);obj.y0=Math.min(obj.y0,y);obj.y1=Math.max(obj.y1,y);
        if(last)obj.edges.push([last,point]);else obj.starts.push(point);
        last=point;
      }
      obj.edges.push([last,obj.starts.at(-1)]);
    }
    return obj;
  });
}

// 只在打开报告时度量。群心可能在岛群外，间隙必须从同一切平面上的两组折线量取。
export function shorelineGap(a,b,planet) {
  const g=planet.groups,r=planet.head.radius_km[0]*1000-planet.head.vertical[0];
  const pos=i=>({lat:g.lat[i],lon:g.lon[i]});
  const frame=basis(pos(Math.min(a.node,b.node)));
  const left=project(a,pos(a.node),frame,r),right=project(b,pos(b.node),frame,r);
  let best=Infinity,first,second;
  const test=(from,to)=>{
    for(const [p] of from.edges) {
      const dx=Math.max(0,to.x0-p[0],p[0]-to.x1),dy=Math.max(0,to.y0-p[1],p[1]-to.y1);
      if(dx*dx+dy*dy>=best)continue;
      for(const [u,v] of to.edges) {
        const x=p[0]-u[0],y=p[1]-u[1],s=v[0]-u[0],t=v[1]-u[1],n=s*s+t*t;
        const k=n?Math.max(0,Math.min(1,(s*x+t*y)/n)):0;
        best=Math.min(best,(x-s*k)**2+(y-t*k)**2);
      }
    }
  };
  for(const u of left)for(const v of right) {
    const dx=Math.max(0,u.x0-v.x1,v.x0-u.x1),dy=Math.max(0,u.y0-v.y1,v.y0-u.y1);
    if(dx*dx+dy*dy>=best)continue;
    const prev=best;
    if(crossing(u,v))best=0;
    else {test(u,v);test(v,u);}
    if(best<prev){first=u.id;second=v.id;}
  }
  return {node:b.node,first,second,meters:Math.sqrt(best)};
}

export function inspectCoast(shape,planet,job,record,others=[],load) {
  const {node}=shape,g=planet.groups;
  if(shape.id!==job.id || node!==record.node || shape.overview!==record.overview || shape.islands.length!==record.count)
    throw Error("验收对象与版本不符");
  const radius=planet.head.radius_km[0]*1000-planet.head.vertical[0];
  const anchor={lat:g.lat[node],lon:g.lon[node]},frame=basis(anchor);
  const caps=job.input.regions.flatMap((r,i)=>r.kind==="exclude"?[{id:i+1,up:basis(r).up,cos:Math.cos(r.radius*rad)}]:[]);
  const issues=[],islands=[],fingerprints=new Map();
  let extent=0;
  for(const {id,loops} of shape.islands) {
    if(id!==islands.length||!loops.length)throw Error("轮廓岛号或连通块异常");
    const h=[],code=createHash("sha256");
    let length=0,ax=0,ay=0,grid=0;
    const hits=new Set();
    for(const loop of loops) {
      if(loop.length<12 || loop.length%4)throw Error("岛 #"+id+" 轮廓不完整");
      const edges=[];
      for(let i=0;i<loop.length;i+=4) {
        const x=loop[i],z=loop[i+1],top=loop[i+2],bottom=loop[i+3],j=(i+4)%loop.length;
        if(![x,z,top,bottom].every(Number.isFinite)||top<=bottom)throw Error("岛 #"+id+" 岸线坐标或上下界异常 @"+i/4);
        h.push(top-bottom);
        extent=Math.max(extent,Math.hypot(x,z));
        const dx=loop[j]-x,dz=loop[j+1]-z,len=Math.hypot(dx,dz);
        if(len) {
          length+=len;ax+=(dx*dx-dz*dz)/len;ay+=2*dx*dz/len;
          if(dx===0||dz===0)grid+=len;
        }
        edges.push([dx,dz]);
        if(caps.length) {
          const p=onSphere(frame,x,z,radius);
          for(const c of caps)if(dot(c.up,p)>=c.cos&&!hits.has(c.id)) {
            hits.add(c.id);issues.push({island:id,x,z,reason:"轮廓采样点进入无岛区 #"+c.id});
          }
        }
      }
      code.update(JSON.stringify(edges));
    }
    if(!(length>0))throw Error("岛 #"+id+" 岸线退化");
    const key=code.digest("hex");
    if(fingerprints.has(key))issues.push({island:id,reason:"与岛 #"+fingerprints.get(key)+" 岸线边向量重复"});
    fingerprints.set(key,id);
    h.sort((a,b)=>a-b);
    const medianM=(h[(h.length-1)>>1]+h[h.length>>1])/2;
    const spanM=diameter(loops);
    if(medianM>spanM)issues.push({island:id,reason:"崖高中位数超过最大水平跨度，复核岩柱成因"});
    islands.push({id,points:h.length,perimeterM:length,minM:h[0],medianM,spanM,
      maxM:h.at(-1),axisDeg:(Math.atan2(ay,ax)/rad/2+180)%180,gridFraction:grid/length});
  }
  const here=project(shape,anchor,frame,radius);
  for(let i=0;i<here.length;i++)for(let j=0;j<i;j++)if(crossing(here[i],here[j]))
    issues.push({island:i,reason:"与本群岛 #"+j+" 的岸线投影相交"});
  const pairs=[];
  for(const other of others) {
    if(other.node===node||!other.audit)continue;
    const origin={lat:g.lat[other.node],lon:g.lon[other.node]};
    if(distance(anchor,origin)*rad*radius>extent+other.audit.extent+2)continue;
    const neighbor=project(load(other.node),origin,frame,radius);
    pairs.push(other.node);
    for(const a of here)for(const b of neighbor)if(crossing(a,b))
      issues.push({island:a.id,neighbor:other.node,reason:"与群 #"+other.node+" 岛 #"+b.id+" 岸线投影相交"});
  }
  const medians=islands.map(r=>r.medianM).sort((a,b)=>a-b);
  const summary={extent,medianM:(medians[(medians.length-1)>>1]+medians[medians.length>>1])/2,
    minM:Math.min(...islands.map(i=>i.minM)),maxM:Math.max(...islands.map(i=>i.maxM)),
    count:islands.length,warnings:issues.length,ms:record.ms,bytes:Buffer.byteLength(JSON.stringify(shape)),pairs:pairs.length};
  return {schema:3,id:job.id,planetHash:job.sha256,overview:record.overview,node,anchor,age:g.age[node],
    areaKm2:g.area_km2[node],summary,islands,issues,pairs};
}
