// 第四步只在独立输出目录校验。运行真实生成器，覆盖轮廓、展开、固定和重新打开。
import fs from "node:fs";
import path from "node:path";
import assert from "node:assert/strict";
import {setTimeout as wait} from "node:timers/promises";
import {createHash} from "node:crypto";
import {Groups} from "./groups.mjs";
import {Workspace,repo} from "./workspace.mjs";

const root=fs.mkdtempSync(path.join(repo,"build","atlas-test-"));
const p1=path.join(repo,"build","p1-20261223","d-all");
const ws=new Workspace(root),job=ws.start({seed:42});
const digest=file=>createHash("sha256").update(fs.readFileSync(file)).digest("hex");
async function until(condition) {
  for(let i=0;i<4800;i++) {
    if(condition())return;
    await wait(100);
  }
  throw Error("等待本机生成器超时");
}
await until(()=>!ws.active);
assert.equal(job.status,"ready",job.error);
const id=job.id;
const copy=ws.import(ws.export(id));
let groups=new Groups(ws,p1);
assert.throws(()=>groups.manage(id,{action:"batch",start:job.checks.count-1,count:2}));
groups.manage(id,{action:"batch",start:1233,count:2});
groups.manage(id,{action:"pause"});
const info=groups.information(id,1233);
const ordinary=groups.information(id,3680);
groups.launch(ordinary);
assert.equal(groups.status(ordinary).task.state,"running");
const pending=groups.information(id,1234);
assert.equal(groups.status(pending).task.state,"queued");
groups.launch(pending,false,"camera");
assert.equal(groups.status(pending).task.priority,"camera");
groups.launch(ordinary);
assert.equal(groups.status(pending).task.priority,"batch");
assert.equal(groups.status(pending).task.state,"queued");
await until(()=>!groups.running.size);
assert.equal(groups.status(ordinary).task.state,"ready",groups.status(ordinary).task.error);
assert.equal(groups.status(info).task.state,"ready",groups.status(info).task.error);
const original=groups.coast(info);
assert.equal(original.islands.length,14);
assert.ok(original.islands.every(s=>s.loops.every(r=>r.length>=12 && !(r.length%4))));
assert.equal(groups.record(info),null);
assert.equal(groups.catalog(copy.id).groups.length,0);
assert.throws(()=>groups.coast(groups.information(copy.id,1233)));
groups.close();
groups=new Groups(ws,p1);
assert.ok(groups.catalog(id).paused);
assert.equal(groups.status(groups.information(id,1234)).task.state,"queued");
groups.manage(id,{action:"stop"});
assert.ok(!groups.active(id));
groups.launch(info);
await until(()=>!groups.active(id));
assert.equal(groups.status(info).task.state,"ready",groups.status(info).task.error);
assert.deepEqual(groups.coast(info),original);
const req={mode:"whole",island:4};
const file=await groups.view(ordinary,req),sum=digest(file);
const sample=groups.manage(id,{action:"freeze",node:3680,island:4});
assert.equal(groups.pinned().length,1);
assert.deepEqual(sample,groups.manage(id,{action:"freeze",node:3680,island:4}));
assert.ok(groups.manage(id,{action:"prune",node:3680}).freed>0);
assert.ok(!fs.existsSync(file));
assert.equal(digest(await groups.view(ordinary,req)),sum);
for(const [name,expected] of Object.entries(sample.sha256))
  assert.equal(digest(path.join(groups.samples,sample.key,name)),expected);
assert.throws(()=>groups.manage(copy.id,{action:"prune",node:3680}));
console.log("预生成轮廓、优先进入、暂停恢复、版本隔离、固定、淘汰与重建通过",root);
