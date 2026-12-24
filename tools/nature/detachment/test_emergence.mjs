import assert from "node:assert/strict";
import {readFileSync} from "node:fs";
import {history} from "./emergence.mjs";

// 几个单元的受控样本。所有试件远离固定边界。
function sample(coords,strength,lift=6,steps=8) {
  const n=8,area=n*n,size=n**3;
  const bed={n,area,size,ny:n,step:60,strength:new Float32Array(size).fill(strength)};
  const rock=new Uint8Array(size);
  for(const [x,y,m] of coords) rock[3*n+x+y*area]=m;
  return history(bed,rock,rock.map(v=>+(v!==0)),lift,steps).history;
}

const roof=[[3,2,1],[3,3,2]];
const hanging=[[3,2,2],[3,3,1]];
const ledge=[[3,2,1],[4,2,1],[4,3,2],[4,4,2]];

// 本来压在浮石上的岩格受压，即使没有黏结也不能被穿过。
assert.equal(sample(roof,0).at(-1).metrics.cells,2);
const broken=sample(hanging,0);
assert.equal(broken[1].pieces.length,2);
assert.ok(broken[1].pieces.some(p=>p.sinks));
assert.ok(broken.slice(1).every(f=>f.pieces.find(p=>p.sinks).line===2));
assert.equal(sample(hanging,20).at(-1).metrics.cells,2);
// 两格总重量 4.7，升力 4，刚好需要浸没 0.7 格，水线停在第 3.3 格。
const stalled=sample(roof,0,4).at(-1);
assert.equal(stalled.clear,0);
assert.ok(!stalled.pieces[0].sinks);
assert.ok(Math.abs(stalled.pieces[0].line-3.3)<1e-10);
// 自由块整体平移不能造成内裂。两块隔空也不能借力。
assert.equal(sample([[3,2,2],[4,2,2]],0).at(-1).metrics.cells,2);
assert.equal(sample([[2,2,2],[5,2,1]],0).at(-1).clear,1);
for(const steps of [8,16]) {
  const frames=sample(ledge,3.2,6,steps);
  assert.equal(frames[1].pieces.length,1);
  assert.equal(frames.at(-1).metrics.cells,3);
  assert.equal(frames.at(-1).clear,3);
  assert.equal(frames.at(-1).pieces[1].ore,0);
  assert.equal(sample(ledge,4,6,steps).at(-1).pieces.length,1);
}
console.log("受压、悬挂、停升、平移、分块、出水崩落和步长对照通过");

// 跨阶段核账，直接使用产物，不依赖内存中保留的图和格号。
if(process.argv.includes("--audit")) {
  const load=name=>JSON.parse(readFileSync(new URL("../../../build/nature-detachment/"+name,import.meta.url)));
  const {records,density}=load("emergence.json");
  assert.deepEqual(records.map(({emergence,...origin})=>origin),load("results.json").records);
  const result={samples:records.length,splitInWater:0,splitDuringExit:0,shorter:0,same:0,taller:0};
  for(const r of records) {
    const frames=r.emergence.history, wet=frames[1], end=frames.at(-1);
    assert.equal(frames.length,r.emergence.steps+2);
    result.splitInWater+=+(wet.pieces.length>frames[0].pieces.length);
    result.splitDuringExit+=+(end.pieces.length>wet.pieces.length);
    const change=end.metrics.nearFullM-wet.metrics.nearFullM;
    result[change>0 ? "taller" : change<0 ? "shorter" : "same"]++;
    for(const [k,frame] of frames.entries()) {
      const sum=(pieces,key)=>pieces.reduce((n,p)=>n+p[key],0);
      assert.equal(frame.clear,sum(frame.pieces.filter(p=>p.canClear),"cells"));
      assert.equal(frame.metrics.cells,frame.pieces[frame.focus-1].cells);
      for(const p of frame.pieces) {
        const mass=p.ore*density.float+(p.cells-p.ore)*density.rock;
        assert.equal(p.canClear,p.ore*r.lift>=mass);
        assert.equal(p.sinks,p.ore*r.lift+p.cells*density.water<mass);
        if(p.sinks) assert.equal(p.limit,0);
      }
      if(k===0) continue;
      const prev=frames[k-1];
      assert.equal(frame.pieces[frame.focus-1].parent,prev.focus);
      prev.pieces.forEach((p,i)=>{
        const children=frame.pieces.filter(child=>child.parent===i+1);
        assert.equal(sum(children,"ore"),p.ore);
        assert.equal(sum(children,"cells"),p.cells);
        if(k>1) for(const q of children) {
          assert.ok(q.line>=p.line);
          if(p.sinks) assert.equal(q.line,p.line);
        }
      });
    }
  }
  console.log("起拔基线、断裂前后分块、浮石及水线核对通过",result);
}
