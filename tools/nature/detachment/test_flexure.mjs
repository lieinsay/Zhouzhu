import assert from "node:assert/strict";
import {readFileSync,writeFileSync,mkdirSync} from "node:fs";
import {flexure,transfer} from "./flexure.mjs";
import {difference,fractureGeometry} from "./cut_geometry.mjs";
import {seabed,detach} from "./model.mjs";

// 对称、均质、无损伤小试件。固定面不能移动，零载不产生位移。
const n=12,ny=6,area=n*n,size=ny*area;
const bed={n,ny,area,size,step:60,strength:new Float32Array(size).fill(2.4)};
const rock=new Uint8Array(size).fill(1);
rock.fill(0,0,area);
for(let x=4;x<8;x++) for(let z=4;z<8;z++) rock[3*area+z*n+x]=2;
const options={h:120,steps:4,checkRelease:false};
const solve=(load,duration)=>flexure(bed,rock,{...options,load,duration});
assert.ok(solve(0,4).u.every(v=>v===0));
const elastic=solve(.1,0),twice=solve(.2,0),slow=solve(.1,4);
assert.ok(slow.history.every(v=>v===1));
const w=elastic.m+1;
for(let i=0;i<elastic.u.length;i++) {
  const j=Math.floor(i/3);
  if(j%w===0 || j%w===w-1 || Math.floor(j/w)%w===0 || Math.floor(j/w)%w===w-1 ||
      j>=elastic.depth*w*w) assert.equal(slow.u[i],0);
}
const peak=f=>f.log.at(-1).surfaceMax;
assert.ok(peak(elastic)>0);
assert.ok(Math.abs(peak(twice)/peak(elastic)-2)<1e-5);
// 参考松弛时间为 1，四档后向欧拉的总位移比为 1 + (1+2+3+4)/4。
assert.ok(Math.abs(peak(slow)/peak(elastic)-3.5)<1e-5);

// 平底直壁、单一台阶不能伪装成持续后退的断面。
for(const step of [60,80]) {
  const n=56,area=n*n,ny=28,size=ny*area,material=new Uint8Array(size).fill(1,area);
  const profile=inset=>{
    const mask=Uint8Array.from(material,(v,i)=>{
      const x=i%n,z=Math.floor(i/n)%n,y=Math.floor(i/area);
      const edge=5+inset(y);
      return +(v && y<=17 && x>=edge && x<n-edge && z>=edge && z<n-edge);
    });
    return fractureGeometry({n,area,ny,size,step},material,mask);
  };
  const prism=profile(()=>0);
  assert.equal(prism.edgeM,17*step);
  assert.equal(prism.taper,0);
  assert.equal(profile(y=>y>9?4:0).taper,0);
  const slope=profile(y=>y-1);
  assert.equal(slope.edgeM,step);
  assert.ok(slope.taper>0);
}

const sample=seabed(42,80),material=sample.diffuse;
const still=flexure(sample,material,{load:0,steps:1});
const {directed}=transfer(sample,material,still);
assert.ok(!directed.some(Boolean));
assert.deepEqual(detach(sample,material,4,directed),detach(sample,material,4));
const ramp=flexure(sample,material);
assert.ok(ramp.release && ramp.damage.reduced>0 && ramp.damage.rough>0);
const {directed:oriented,spread}=ramp.damage;
let changed=0;
for(let i=0;i<oriented.length;i+=9) {
  let a=0,b=0;
  for(let j=i;j<i+9;j++) {
    a+=oriented[j]; b+=spread[j]; changed+=+(oriented[j]!==spread[j]);
  }
  assert.equal(a,b);
}
assert.ok(changed>0);
console.log("零载、固定边界、弹性比例、蠕变、断面形状和逐格损失对照通过");

if(process.argv.includes("--audit")) {
  const read=name=>JSON.parse(readFileSync(new URL("../../../build/nature-detachment/"+name,import.meta.url)));
  const baseline=read("results.json").records;
  const all=read("flexure.json");
  const unique=new Set();
  assert.equal(all.length,36);
  for(const row of all) {
    const {step,seed,key,duration,log,pair}=row;
    unique.add([step,seed,key,duration].join("/"));
    assert.ok(log.every((a,i)=>a.error<=1e-6 && (!i||a.damaged>=log[i-1].damaged)));
    assert.ok(log.slice(0,-1).every(a=>!a.gain));
    assert.equal(!!row.first,log.at(-1).gain>0);
    for(const trial of pair) {
      const [a,b,c]=trial.variants;
      if(trial.onset) {
        assert.deepEqual(c,row.first);
        assert.equal(trial.lift,log.at(-1).charge);
      } else {
        const prior=baseline.find(p=>p.step===step&&p.seed===seed&&p.key===key&&p.lift===trial.lift);
        assert.deepEqual(a.parts,prior.parts);
      }
      for(const v of [a,b,c]) {
        assert.ok(v.taper>=0 && v.taper<=v.sides);
        assert.equal(v.edgeM,v.perimeter?step*v.wall/v.perimeter:0);
      }
      if(!trial.againstRaw.changed) assert.deepEqual(a,c);
      if(!trial.againstEqual.changed) assert.deepEqual(b,c);
    }
  }
  assert.equal(unique.size,all.length);
  console.log("起拔基线、首次脱离、断口读数和两种加载方式核对通过");
}

// 只对穿插矿体加密。改变加载步数时保持总历时与最大载荷不变。
if(process.argv.includes("--refine")) {
  const checks=[];
  for(const seed of [42,7,2026]) {
    const b=seabed(seed,60), rock=b.diffuse;
    const base=[4,6].map(l=>detach(b,rock,l).mask);
    for(const [h,steps] of [[240,16],[120,8]]) {
      const f=flexure(b,rock,{h,steps}),last=f.log.at(-1);
      const results=base.map((mask,j)=>{
        const lift=[4,6][j],cut=detach(b,rock,lift,f.damage.directed).mask;
        const a=fractureGeometry(b,rock,mask),c=fractureGeometry(b,rock,cut);
        return {lift,edgeChangeM:c.edgeM-a.edgeM,taperChange:c.taperShare-a.taperShare,
          delta:difference(mask,cut)};
      });
      checks.push({seed,h,steps,last,results});
      console.log(seed,h,steps,"顶面拱升 m",last.surfaceMax.toFixed(2),"断口变化格数",...results.map(r=>r.delta.changed));
    }
  }
  const out=new URL("../../../build/nature-detachment/",import.meta.url);
  mkdirSync(out,{recursive:true});
  writeFileSync(new URL("flexure-check.json",out),JSON.stringify(checks,null,2));
}
