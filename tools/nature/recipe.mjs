// 服务和界面共用的自然规则。角度均为度，方向北、东为正。
export const globals = {
  tilt: {name:"轴倾角", unit:"°", min:0, max:75, initial:34, key:"s01.planet.axial_tilt_deg", effect:"日照季差、带界季移与各季降水"},
  trade: {name:"信风速度", unit:"m/s", min:2, max:16, initial:8, key:"s02.wind.trade_speed", effect:"环流、板块辐合纹理与水汽输送"},
  lapse: {name:"温度直减率", unit:"°C/km", min:2, max:10, initial:6, key:"s04.climate.lapse_c_per_km", effect:"浮高每升高 1 km 的温度降幅"}
};
export const kinds={activity:"板块丰度",exclude:"无岛区 · 禁止群心",require:"至少一群"};
export const regionColors={activity:"#88f1ca",exclude:"#ff896f",require:"#ffd675",storm:"#cca1ff"};
export const fixedStorm={lat:37.5,lon:-10,radius:4,speed:25};

function keys(value,allowed,name) {
  if (!value || typeof value!=="object" || Array.isArray(value)) throw Error(name+" 应为对象");
  for(const k of Object.keys(value)) if(!allowed.includes(k)) throw Error(name+" 不支持字段 "+k);
}
function number(v,min,max,name) {
  if(!Number.isFinite(v)||v<min||v>max) throw Error(name+" 须在 "+min+" 至 "+max+" 之间");
  return v;
}
export function distance(a,b) {
  if(Math.abs(a.lat)===90 || Math.abs(b.lat)===90) return Math.abs(a.lat-b.lat);
  const d=Math.PI/180;
  const delta=(b.lon-a.lon)%360;
  const h=Math.sin((b.lat-a.lat)*d/2)**2+Math.cos(a.lat*d)*Math.cos(b.lat*d)*Math.sin(delta*d/2)**2;
  return 2*Math.asin(Math.sqrt(Math.min(1,Math.max(0,h))))/d;
}

export function recipe(raw) {
  keys(raw,["seed","tilt","trade","lapse","storm","regions"],"行星参数");
  if(!Number.isInteger(raw.seed) || raw.seed<0 || raw.seed>0xffffffff) throw Error("种子须为 0 至 4294967295 的整数");
  const out={seed:raw.seed};
  for(const [key,g] of Object.entries(globals))
    out[key]=number(raw[key]===undefined?g.initial:raw[key],g.min,g.max,g.name);
  out.storm=null;
  if(raw.storm!==undefined && raw.storm!==null) {
    const s=raw.storm;
    keys(s,["lat","lon","radius","speed"],"定点永暴");
    out.storm={lat:number(s.lat,-85,85,"永暴纬度"),lon:number(s.lon,-180,180,"永暴经度"),
      radius:number(s.radius,1,20,"永暴角半径"),speed:number(s.speed,5,50,"永暴峰值风速")};
  }
  const regions=raw.regions===undefined?[]:raw.regions;
  if(!Array.isArray(regions)||regions.length>16) throw Error("最多可设 16 个球面区域");
  out.regions=regions.map((r,i)=>{
    const prefix="区域 #"+(i+1);
    const activity=r?.kind==="activity";
    keys(r,activity?["kind","lat","lon","radius","factor"]:["kind","lat","lon","radius"],prefix);
    if(!Object.hasOwn(kinds,r.kind) || typeof r.kind!=="string") throw Error(prefix+" 类型无效");
    const cap={kind:r.kind,lat:number(r.lat,-90,90,prefix+" 纬度"),lon:number(r.lon,-180,180,prefix+" 经度"),
      radius:number(r.radius,activity?2:.25,180,prefix+" 角半径")};
    if(activity) cap.factor=number(r.factor,.1,4,prefix+" 中心倍率");
    return cap;
  });
  return out;
}

export function conflicts(input) {
  const issues=[];
  input.regions.forEach((cap,i)=>{
    if(cap.kind!=="exclude") return;
    if(cap.radius===180) issues.push("区域 #"+(i+1)+" 覆盖全球，与岛群总数冲突");
    input.regions.forEach((other,j)=>{
      if(other.kind==="require" && distance(cap,other)+other.radius<=cap.radius)
        issues.push(`区域 #${j+1} 要求至少一群，却完全落入无岛区 #${i+1}。请移动中心或调整半径。`);
    });
  });
  return issues;
}

export function configText(defaults,input) {
  const values=new Map(Object.entries(globals).map(([k,g])=>[g.key,input[k]]));
  const s=input.storm;
  values.set("s02.storm.lat_deg",s?.lat??0);
  values.set("s02.storm.lon_deg",s?.lon??0);
  values.set("s02.storm.radius_deg",s?.radius??0);
  values.set("s02.wind.g_vortex_speed",s?.speed??0);
  const lines=defaults.trimEnd().split(/\r?\n/).map(line=>{
    const [table,type,key]=line.split("\t");
    if(!values.has(key)) return line;
    const v=values.get(key);
    values.delete(key);
    return [table,type,key,v].join("\t");
  });
  if(values.size) throw Error("默认表缺少 "+Array.from(values.keys()).join("、"));
  if(input.regions.length) {
    const code={activity:0,exclude:1,require:2};
    const caps=input.regions.flatMap(r=>[code[r.kind],r.lat,r.lon,r.radius,r.factor??1]);
    lines.push("planet\tvec\ts03.regions\t"+caps.join(","));
  }
  return lines.join("\n")+"\n";
}

// 在发布的 float32 经纬度上独立复核，不以绘制出的像素位置代替大圆距离。
export function verifyInput(planet,input) {
  const {head,groups:g}=planet;
  if(head.atlas[0]!==2 || input.seed!==planet.seed || head.tilt_deg[0]!==input.tilt ||
    head.g_storm.some((v,i)=>v!==[input.storm?.lat??0,input.storm?.lon??0,input.storm?.radius??0][i]))
    throw Error("种子、规则、轴倾角或永暴中心与输入不符");
  const counts=input.regions.map((r,j)=>{
    let inside=0;
    for(let i=0;i<planet.count;i++) if(distance(r,{lat:g.lat[i],lon:g.lon[i]})<=r.radius) inside++;
    if((r.kind==="exclude" && inside!==0)||(r.kind==="require" && inside<1))
      throw Error(`区域 #${j+1} 违反约束，圈内有 ${inside} 个群心`);
    return inside;
  });
  return counts;
}
