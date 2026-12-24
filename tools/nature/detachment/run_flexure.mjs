import {mkdirSync,writeFileSync} from "node:fs";
import assert from "node:assert/strict";
import {seabed,detach,measure} from "./model.mjs";
import {flexure,transfer} from "./flexure.mjs";
import {difference,fractureGeometry} from "./cut_geometry.mjs";
import {encode,report} from "./report.mjs";

const out=new URL("../../../build/nature-detachment/",import.meta.url);
const records=[],views=[];

function describe(bed,rock,mask,lift) {
  const parts=measure(bed,rock,mask,lift);
  return {parts,...fractureGeometry(bed,rock,mask)};
}

function snapshot(rise,remaining) {
  // 海床位移按毫米记录。颜色表示每个粗单元九个方向中最大的损伤。
  const mm=Int32Array.from(rise,v=>Math.round(1000*v));
  const damage=new Uint8Array(remaining.length/9);
  for(let j=0;j<remaining.length;j++) {
    const i=Math.floor(j/9);
    damage[i]=Math.max(damage[i],Math.round(255*(1-remaining[j])));
  }
  return {rise:Buffer.from(mm.buffer).toString("base64"),damage:Buffer.from(damage).toString("base64")};
}

for(const step of [80,60]) for(const seed of [42,7,2026]) {
  const bed=seabed(seed,step);
  for(const key of ["flat","folded","diffuse"]) {
    const rock=bed[key],targets=[4,6].map(lift=>{
      const {mask,gain}=detach(bed,rock,lift);
      return {lift,mask,gain,origin:describe(bed,rock,mask,lift)};
    });
    for(const duration of [0,8]) {
      const frames=[];
      const solution=flexure(bed,rock,{duration,snapshot:step===60 ?
        (rise,retained)=>frames.push(snapshot(rise,retained)) : undefined});
      const {log,release,h,m}=solution;
      const last=log.at(-1);
      const {directed,spread,reduced,rough}=solution.damage??transfer(bed,rock,solution);
      assert.ok(log.every(row=>row.error<=1e-6 && Number.isFinite(row.peakGradient)));
      assert.equal(directed.reduce((s,v)=>s+v,0),reduced);
      assert.equal(spread.reduce((s,v)=>s+v,0),reduced);
      const first=release?describe(bed,rock,release,last.charge):null;
      const pair=[],grids=[],trials=targets.slice();
      if(release) {
        // 在 C 首次能脱离的同一载荷下，A 和 B 可能仍与海床相连。
        const {mask,gain}=detach(bed,rock,last.charge);
        trials.push({lift:last.charge,mask,gain,origin:describe(bed,rock,mask,last.charge),onset:true});
      }
      for(const {lift,mask,gain,origin,onset=false} of trials) {
        // 另两档复用首次裂损状态，作为相互独立的加载对照。
        const equal=detach(bed,rock,lift,spread);
        const oriented=onset ? {gain:last.gain,mask:release} : detach(bed,rock,lift,directed);
        assert.ok(equal.gain>=gain && oriented.gain>=gain);
        const variants=[origin,describe(bed,rock,equal.mask,lift),describe(bed,rock,oriented.mask,lift)];
        const againstRaw=difference(mask,oriented.mask),againstEqual=difference(equal.mask,oriented.mask);
        pair.push({lift,onset,variants,againstRaw,againstEqual});
        if(step===60) grids.push([mask,equal.mask,oriented.mask].map(v=>encode(rock,v)));
      }
      const record={step,seed,key,duration,h,m,log,reduced,obliqueBonds:rough,first,pair};
      records.push(record);
      if(step===60) views.push({...record,n:bed.n,ny:bed.ny,frames,grids});
      console.log(step,seed,key,duration,"载荷",last.charge,"顶面拱升 m",last.surfaceMax.toFixed(2),
        "损伤单元",last.damaged,"低 / 高档改动格数",...pair.map(p=>p.againstRaw.changed));
    }
  }
}
mkdirSync(out,{recursive:true});
writeFileSync(new URL("flexure.json",out),JSON.stringify(records,null,2));
writeFileSync(new URL("flexure-views.json",out),JSON.stringify(views));
report(out,views,"flexure");
