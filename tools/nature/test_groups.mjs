// 第三步的独立空目录检查。所有旧输入只读。--replay 额外重建历史 6067 / 6068。
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import {createHash} from "node:crypto";
import {spawnSync} from "node:child_process";
import {setTimeout as wait} from "node:timers/promises";
import {Workspace,here,repo} from "./workspace.mjs";
import {Groups} from "./groups.mjs";
import {decode} from "./terrain.mjs";

const build=path.join(repo,"build");
const root=fs.mkdtempSync(path.join(build,"nature3-test-"));
const sample=process.env.NATURE_P1??path.join(build,"p1-20261223/d-all");
const hash=path=>createHash("sha256").update(fs.readFileSync(path)).digest("hex");
const cameras=JSON.parse(fs.readFileSync(path.join(here,"p1-cameras.json")));
const ws=new Workspace(root);
const groups=new Groups(ws,sample);
console.log("独立输出",root);
function command(args) {
  const result=spawnSync(ws.exe,args,{timeout:480000,windowsHide:true,encoding:"utf8"});
  assert.equal(result.status,0,result.stderr);
}
function inspect(group,node,id) {
  const source=path.join(group,"watershed");
  const out=path.join(root,node+"-"+id+".json");
  command(["nature-view","--mode","inspect","--config",path.join(source,"config.tsv"),"--source",source,
    "--seed","42","--node",String(node),"--island",String(id),"--out",out]);
  return JSON.parse(fs.readFileSync(out));
}
async function prepare(info,rebuild=false) {
  groups.launch(info,rebuild);
  while(groups.active()) await wait(100);
  const {ready,task}=groups.status(info);
  assert.equal(task.state,"ready",task.error);
  return ready;
}
async function mesh(info,body) {
  const file=await groups.view(info,body);
  const {meta,data,indices}=decode(fs.readFileSync(file).buffer);
  assert.ok(indices.every(v=>v<meta.vertices));
  for(let i=meta.ground;i<indices.length;i+=3) {
    const depths=[0,1,2].map(k=>data[indices[i+k]*10+8]);
    assert.ok(Math.max(...depths)>0 && depths.every(Number.isFinite));
    if(body.mode==="overview") assert.ok(Math.min(...depths)>0);
  }
  return {file,meta,data,indices};
}
const p1=groups.information("p1",6068);
const fixed=await prepare(p1);
const overview=(await mesh(p1,{mode:"overview"})).meta;
assert.equal(overview.islands.length,39);
const original=overview.islands[1];
assert.equal(original.rimProfile,undefined,"固定样本沿用冻结岛底");
assert.equal(original.rivers,76);
assert.equal(original.stations,28464);
assert.equal(original.lakes,30);
assert.ok(original.wetFaces>0);
console.log("P1",fixed.lists,original.wetFaces);
for(const [key,depth] of [["pool",4.78927],["inlet",1.38934],["bay",1.43583],["cliff",0]]) {
  const point=cameras.points.find(s=>s.key===key);
  const result=JSON.parse(fs.readFileSync(await groups.view(p1,{mode:"point",island:1,...point})));
  assert.ok(Math.abs(result.depth-depth)<.00001);
  console.log(key,result.depth);
}
const request={mode:"window",island:1,...cameras.points[1]};
const start=await mesh(p1,request);
const initial=hash(start.file);
fs.appendFileSync(start.file,"corrupted");
assert.equal(hash((await mesh(p1,request)).file),initial);
const job=ws.start({seed:42});
while(ws.active) await wait(100);
assert.equal(job.status,"ready",job.error);
const records=[];
for(const node of [3680,1233,3969]) {
  const info=groups.information(job.id,node);
  const r=await prepare(info);
  const group=await mesh(info,{mode:"overview"});
  const {meta}=group;
  const a=r.analysis;
  const sum=key=>a.islands.reduce((s,i)=>s+i[key],0);
  const stats={node,count:r.count,layout:a.layout,ms:r.ms,layoutSeconds:a.layoutSeconds,nativeSeconds:a.nativeSeconds,
    totalSeconds:a.totalSeconds,shared:sum("shared"),nativeOnly:sum("nativeOnly"),finalOnly:sum("finalOnly"),
    heightError:a.islands.reduce((s,i)=>s+i.shared*(i.meanHeightDelta??0),0)/sum("shared"),
    rivers:meta.islands.reduce((s,i)=>s+i.rivers,0),lakes:meta.islands.reduce((s,i)=>s+i.lakes,0),
    surfaces:r.lists,overview:r.overview};
  assert.equal(meta.islands.length,r.count);
  assert.ok(meta.islands.every(i=>i.rimProfile==="RIM1"),"自然岛群应从岛体档读回新岛缘");
  if(node===3680) {
    const scene=await mesh(info,{mode:"whole",island:4});
    assert.equal(scene.meta.rimProfile,"RIM1");
    const island=meta.islands[4],rim=new Set();
    // 顶底按偶奇顶点成对。只在顶底相接的侧壁三角形量崖高。
    for(let k=island.first;k<island.first+island.count;k+=3) {
      const tri=group.indices.subarray(k,k+3);
      if(tri.some(i=>i%2) && tri.some(i=>!(i%2)))for(const i of tri)rim.add(i&~1);
    }
    const heights=Array.from(rim,i=>group.data[i*10+1]-group.data[i*10+11]);
    assert.ok(heights.length>0 && Math.min(...heights)>28 && Math.max(...heights)-Math.min(...heights)>island.step);
    assert.ok(Math.max(...heights)<1000,"防止恢复连续的千米直壁");
  }
  assert.equal(a.allCenters,8000);
  records.push(stats);
  console.log(stats);
}
const repeat=groups.information(job.id,3680);
const before=groups.record(repeat);
const compare=await prepare(repeat,true);
assert.deepEqual(before.lists,compare.lists);
assert.equal(before.overview,compare.overview);
assert.equal(before.analysis.layout,compare.analysis.layout);
assert.notEqual(before.run,groups.record(repeat).run);
const changed=JSON.parse(fs.readFileSync(path.join(repeat.root,before.run,"group","analysis.json")));
assert.equal(changed.node,3680);
fs.writeFileSync(path.join(root,"results.json"),JSON.stringify(records,null,2));
console.log("换序后重建同群与视图缓存一致");
if(process.argv.includes("--replay")) {
  for(const node of [6067,6068]) {
    const folder=path.join(root,"replay-"+node);
    command(["group","--config",path.join(sample,"watershed","config.tsv"),"--seed","42","--node",String(node),
      "--visit-bytes","536870912","--hydro-island","all","--calendar-day","85.3125","--out",folder]);
    if(node===6067) {
      const outlet=inspect(folder,node,8).outlets.find(r=>r.reach===0);
      assert.ok(outlet.clearance>=outlet.required);
      console.log("原失败河口",outlet);
    } else {
      const expected=JSON.parse(fs.readFileSync(sample+".sha256.json"));
      const different=Object.keys(expected).filter(name=>hash(path.join(folder,name))!==expected[name]);
      assert.deepEqual(different,["stamp.json"]);
      console.log("冻结群重建 90 份产物一致，时间戳除外");
    }
  }
}
