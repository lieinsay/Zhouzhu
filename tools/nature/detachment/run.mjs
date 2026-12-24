// 从项目根运行 node tools/nature/detachment/run.mjs。不读取或改写行星包。
import assert from "node:assert/strict";
import {mkdirSync,writeFileSync} from "node:fs";
import {seabed,detach,measure,density} from "./model.mjs";
import {history} from "./emergence.mjs";
import {report} from "./report.mjs";

// 小岩柱的最优解可以手算。不能只提走埋在岩层下的浮石。
function checkColumn() {
  const n=4, area=n*n, size=4*area;
  const bed={n,area,size,ny:4,step:60,strength:new Float32Array(size)};
  const rock=new Uint8Array(size);
  rock[5+area]=1;
  rock[5+2*area]=2;
  rock[5+3*area]=1;
  assert.equal(detach(bed,rock,2).mask.includes(1),false);
  const result=detach(bed,rock,4);
  assert.equal(result.gain,780);
  assert.deepEqual([...result.mask.keys()].filter(i=>result.mask[i]),[21,37]);
  assert.ok(measure(bed,rock,result.mask,4)[0].liftRatio<1);
  bed.strength.fill(10);
  assert.equal(detach(bed,rock,4).mask.includes(1),false);
}

function checkInputs({area,size,step,flat,folded,diffuse}) {
  let doubles=0,total=0,maxDepthError=0;
  for(let j=0;j<area;j++) {
    let a=0,b=0,c=0,runs=0,depthB=0,depthC=0;
    for(let i=j;i<size;i+=area) {
      assert.ok(!flat[i]===!diffuse[i] && !folded[i]===!diffuse[i],"对照海床不一致");
      const depth=Math.floor(i/area);
      if(flat[i]===2) a++;
      if(folded[i]===2) { b++; depthB+=depth; }
      if(diffuse[i]===2) {
        c++; depthC+=depth;
        if(diffuse[i-area]!==2) runs++;
      }
    }
    assert.ok(a===c && b===c,"同柱浮石量不一致");
    if(c>0) maxDepthError=Math.max(maxDepthError,step*Math.abs(depthB-depthC)/c);
    if(runs>1) doubles++;
    total+=c;
  }
  assert.ok(doubles>0,"缺少穿插对照");
  assert.ok(maxDepthError<=step/2,"起伏单层与穿插矿体的列均深度相差超过半格");
  return {oreCells:total,interleavedColumns:doubles,maxDepthError};
}

function overlap(a,b) {
  let common=0,union=0;
  for(let i=0;i<a.length;i++) {
    common+=a[i]&b[i];
    union+=a[i]|b[i];
  }
  return union ? common/union : null;
}

// 保存实际岩格和起拔结果，剖面及外表面读取同一份单元。按深度层行优先游程编码。
function encode(rock,mask) {
  const bytes=[];
  for(let i=0;i<rock.length;) {
    let count=1;
    while(count<255 && rock[i+count]===rock[i] && mask[i+count]===mask[i]) count++;
    bytes.push(count,rock[i]+2*mask[i]);
    i+=count;
  }
  return Buffer.from(bytes).toString("base64");
}

checkColumn();
const emergence=process.argv.includes("--emerge");
const records=[],views=[];
const seeds=[42,7,2026], lifts=[6,4], steps=[80,60];
for(const step of steps) for(const seed of seeds) {
  const bed=seabed(seed,step);
  const audit=checkInputs(bed);
  const reference=new Map();
  for(const key of ["diffuse","flat","folded"]) {
    const material=bed[key];
    assert.ok(!detach(bed,material,0).mask.includes(1),"零浮能时不应出岛");
    for(const lift of lifts) {
      const {gain,mask}=detach(bed,material,lift);
      const parts=measure(bed,material,mask,lift);
      const cells=parts.reduce((count,p)=>count+p.cells,0);
      assert.equal(cells,mask.reduce((s,v)=>s+v,0));
      if(key==="diffuse") reference.set(lift,mask);
      else assert.ok(parts.every(part=>part.sandwich===0));
      const entry={seed,step,lift,key,...audit,gain,parts,overlapWithC:overlap(mask,reference.get(lift))};
      let labels;
      if(emergence) {
        const {ids,...result}=history(bed,material,mask,lift);
        entry.emergence=result;
        labels=Buffer.from(ids.buffer).toString("base64");
        const last=result.history.at(-1);
        console.log(step,seed,key,lift,"浸没 / 离水块数",result.history[1].pieces.length,last.pieces.length,
          "可自承体积比",(last.clear/cells).toFixed(3),"追踪块近等宽段 m",last.metrics.nearFullM);
      }
      records.push(entry);
      if(step===60) views.push({...entry,n:bed.n,ny:bed.ny,grid:encode(material,mask),labels});
      const p=parts[0];
      if(!emergence) console.log(step,seed,key,lift,"块数",parts.length,"最大块岩石格",p?.rock??0,
        "近等宽段 m",p?.nearFullM??0,"离水升重比",p?.liftRatio.toFixed(3)??"—","中心偏距 m",p?.offsetM?.toFixed(1)??"—");
    }
  }
}
const out=new URL("../../../build/nature-detachment/",import.meta.url);
mkdirSync(out,{recursive:true});
writeFileSync(new URL(emergence?"emergence.json":"results.json",out),JSON.stringify({density,records},null,2));
report(out,views,emergence);
