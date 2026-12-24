// 轻量几何反例始终执行。--batch 使用真实自然生成器和独立输出目录。
import fs from "node:fs";
import path from "node:path";
import assert from "node:assert/strict";
import {setTimeout as sleep} from "node:timers/promises";
import {inspectCoast,shorelineGap} from "./audit.mjs";
import {Workspace,repo} from "./workspace.mjs";
import {Groups} from "./groups.mjs";
import {checkFootprint,decodeFootprint} from "./atlas.mjs";
import {decode} from "./terrain.mjs";
import {listCases} from "./cases.mjs";

const planet={head:{radius_km:[6371],vertical:[0]},groups:{lat:[0,0],lon:[179.999,-179.999],age:[0,1],area_km2:[1,1]}};
const job={id:"test",input:{regions:[]}},record={node:0,overview:"mesh",count:1,ms:5};
const square=(node,radius,height=70)=>({node,id:job.id,overview:"mesh",islands:[{id:0,loops:[
  [-1,-1,1,-1,1,1,-1,1].flatMap((n,k)=>k%2?[n*radius,height,0]:[n*radius])
]}]});
const check=(shape,neighbor)=>inspectCoast(shape,planet,job,record,neighbor?[{node:1,audit:{extent:500}}]:[],()=>neighbor);
const box=square(0,150);
assert.equal(check(box).summary.medianM,70);
assert.equal(check(box,square(1,50)).issues.length,0);
assert.ok(Math.abs(shorelineGap(box,square(1,50),planet).meters-22.39)<.02);
assert.equal(shorelineGap(box,square(1,145),planet).meters,0);
assert.equal(check(box,square(1,145)).issues[0].neighbor,1);
assert.equal(check(square(0,400),square(1,10)).issues[0].neighbor,1);
assert.equal(check(square(0,10)).issues[0].island,0);
assert.throws(()=>check(square(0,100,-1)),/上下界/);
assert.throws(()=>check(square(1,100)),/对象/);
job.input.regions=[{kind:"exclude",lat:0,lon:180,radius:.003}];
assert.match(check(box).issues[0].reason,/无岛区/);
console.log("跨日界线相交、相离、包含、高窄岩柱、无岛区和错误输入检查通过");

if(["--batch","--limits","--interactive","--outlet"].some(flag=>process.argv.includes(flag))) {
  const root=fs.mkdtempSync(path.join(repo,"build","nature-audit-"));
  console.log("独立验收目录",root);
  const ws=new Workspace(root);
  let groups=new Groups(ws,".");
  const output=[];
  const start=async input=>{
    const j=ws.start(input);
    while(ws.active)await sleep(100);
    assert.equal(j.status,"ready",j.error);
    return j.id;
  };
  const verify=async(id,nodes)=>{
    while(groups.active(id))await sleep(150);
    for(const node of nodes) {
      const info=groups.information(id,node),status=groups.status(info);
      assert.notEqual(status.task?.state,"failed",status.task?.error);
      const report=groups.report(info),source=groups.record(info)??groups.proof(info);
      assert.ok(report?.islands.length>0);
      assert.equal(report.summary.count,source.count);
      assert.equal(groups.coast(info).overview,source.overview);
      const row={id,node,seed:info.seed,overview:source.overview,config:source.files["config.tsv"],
        ...report.summary,issues:report.issues,compared:report.pairs};
      output.push(row);
      fs.writeFileSync(path.join(root,"results.json"),JSON.stringify(output,null,2));
      console.log(row.seed,node,row.count,row.ms,row.warnings,report.pairs,source.overview);
    }
  };
  if(process.argv.includes("--outlet")) {
    const id=await start({seed:7});
    const open=async(node,rebuild=false)=>{
      const info=groups.information(id,node);
      groups.launch(info,rebuild);
      let preview;
      while(groups.active(id)) {
        if(!preview && groups.catalog(id).groups.some(r=>r.node===node&&r.preview))preview=groups.displayCoast(info);
        await sleep(50);
      }
      const record=groups.record(info);
      assert.equal(groups.status(info).task.state,"ready",groups.status(info).task.error);
      const coast=groups.displayCoast(info);
      assert.ok(!coast.preview);
      if(!rebuild) {
        assert.ok(preview?.preview && record.previewMs<record.ms);
        checkFootprint(preview,coast);
        const file=path.join(info.root,record.run,"group","coast.nxz");
        const bytes=fs.readFileSync(file);
        assert.throws(()=>decodeFootprint(bytes.subarray(0,-1),info,"bad"));
        assert.throws(()=>decodeFootprint(bytes,{...info,node:node+1},"bad"));
        preview.islands[0].loops[0][0]+=1;
        assert.throws(()=>checkFootprint(preview,coast),/不一致/);
      }
      console.log(node,record.log[1].stage,record.previewMs,record.ms);
      return record;
    };
    const original=await open(6924);
    const info=groups.information(id,6924);
    const bytes=fs.readFileSync(await groups.view(info,{mode:"overview"}));
    const {meta}=decode(new Uint8Array(bytes).buffer);
    assert.equal(meta.islands.length,16);
    const outlet=meta.islands[4].outlets.find(r=>r.reach===7);
    assert.ok(outlet.method==="disk" && outlet.fieldClearance<outlet.required && outlet.clearance>=24.05);
    for(const island of meta.islands)for(const o of island.outlets)assert.ok(o.clearance>=o.required);
    groups.close();
    groups=new Groups(new Workspace(root),".");
    const next=await open(6926);
    assert.equal(next.log[1].stage,"已复用全星群界");
    const folder=path.join(root,".cache",original.renderer,id);
    const [cache]=fs.readdirSync(folder).filter(n=>n.endsWith(".stage"));
    fs.appendFileSync(path.join(folder,cache),"broken");
    const rebuilt=await open(6924,true);
    assert.equal(rebuilt.log[1].stage,"已保存全星群界");
    assert.deepEqual(rebuilt.files,original.files);
    assert.equal(rebuilt.overview,original.overview);
    await verify(id,[6924,6926]);
  }
  if(process.argv.includes("--interactive")) {
    // 同版相继打开时复用。换到相同种子的另一个版本也要重新初始化。
    const id=await start({seed:42}),other=ws.import(ws.export(id));
    groups=new Groups(ws,".",{idleMs:30000});
    const open=async(version,node,priority,reused)=>{
      const info=groups.information(version,node);
      groups.launch(info,false,priority);
      while(groups.active(version))await sleep(100);
      const r=groups.record(info);
      assert.ok(r,groups.status(info).task?.error);
      assert.equal(r.reused,reused);
      console.log(node,reused?"复用":"独立",r.ms,"ms");
      return r;
    };
    try {
      await open(id,3680,"camera",false);
      const a=await open(id,1233,"open",true);
      const b=await open(other.id,1233,"open",false);
      assert.equal(a.overview,b.overview);
      assert.deepEqual(a.files,b.files);
      assert.equal(a.calendar,b.calendar);
      await verify(id,[3680,1233]);
      console.log("前台复用、换版隔离、交付物一致性检查通过");
    } finally {groups.close();}
    groups=new Groups(ws,".");
  }
  if(process.argv.includes("--batch")) {
    for(const [seed,nodes] of [[42,[1233,3680,7513,7514]],[7,[7177,7178]],[2026,[868,869]]]) {
      const id=await start({seed});
      assert.throws(()=>groups.manage(id,{action:"review",center:0,radius:-1}));
      for(const node of nodes)groups.manage(id,{action:"review",start:node,count:1});
      await verify(id,nodes);
      assert.ok(groups.report(groups.information(id,nodes.at(-1))).pairs.includes(nodes.at(-2)));
      const near=groups.details(groups.information(id,nodes.at(-2)));
      assert.ok(near.gaps.some(p=>p.node===nodes.at(-1)&&p.meters>=6000));
      if(seed===7)assert.ok(near.islands[14].medianM<near.islands[14].spanM);
      if(seed===42) {
        const info=groups.information(id,3680);
        const {key}=groups.manage(id,{action:"case",node:3680});
        assert.ok(listCases(ws).some(r=>r.key===key));
        assert.equal(groups.record(info),null);
        groups.launch(info);
        while(groups.active(id))await sleep(100);
        const ready=groups.record(info);
        assert.equal(ready?.overview,groups.proof(info).overview,groups.status(info).task.error);
        // 在已有版本只补验这个中心，禁止连带生成远处的新群。
        groups.manage(id,{action:"review",center:3680,radius:.0001});
        assert.ok(!groups.active(id));
        assert.equal(groups.record(info).run,ready.run);
      }
    }
  }
  if(process.argv.includes("--limits")) {
    const id=await start({seed:42,tilt:27.5,regions:[{kind:"exclude",lat:32,lon:23,radius:8}]});
    groups.manage(id,{action:"review",start:7113,count:3});
    await verify(id,[7113,7114,7115]);
    assert.equal(groups.report(groups.information(id,7114)).summary.count,76);
    for(const row of output.filter(r=>r.id===id))assert.ok(!row.issues.some(q=>q.reason.includes("无岛区")||q.neighbor!=null));
  }
  groups.close();
  groups=new Groups(new Workspace(root),".");
  for(const row of output)assert.equal(groups.report(groups.information(row.id,row.node)).summary.count,row.count);
  console.log("重启后报告身份与覆盖检查通过",output.length,"群",output.reduce((s,r)=>s+r.count,0),"岛");
}
