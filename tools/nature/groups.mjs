import fs from "node:fs";
import path from "node:path";
import {createHash,randomUUID} from "node:crypto";
import {spawn} from "node:child_process";
import {createInterface} from "node:readline";
import {here,repo} from "./workspace.mjs";
import {atomicJSON,coastlines,freeze,outline,pruneViews,decodeFootprint,checkFootprint} from "./atlas.mjs";
import {checkTarget,readCase,saveCase} from "./cases.mjs";
import {inspectCoast,shorelineGap} from "./audit.mjs";
import {readPlanet} from "./planet.mjs";
import {distance} from "./recipe.mjs";

const read=file=>fs.readFileSync(file);
const json=file=>JSON.parse(read(file));
const hash=data=>createHash("sha256").update(data).digest("hex");
const digest=file=>hash(read(file));
async function fileHash(file) {
  const state=createHash("sha256");
  for await(const chunk of fs.createReadStream(file)) state.update(chunk);
  return state.digest("hex");
}
const cameras=json(path.join(here,"p1-cameras.json"));
const fixture=json(path.join(repo,"tests/fixtures/p1-6068-1-zww2-zhy1.json"));
const stages={
  bounds_hit:"已复用全星群界",bounds_saved:"已保存全星群界",bounds_uncached:"已解算群界，未写入缓存",
  coast:"岸线已确定，正在生成地形",
  verify:"复算行星并核对全群坐标", forming:"按邻域约束布局，构建原生岸线与地质",
  body:"写入连续岛体与静态水情",formed:"全群岛体已形成",outline:"从交付岛体提取群级轮廓",
  read:"读回岛体、前期天气和供水",triangulate:"生成整岛贴岸网格、侧壁和岛底",
  water:"沿真实河床和湖盆裁剪湿面",saved:"校验视图"
};

function progress(task,line) {
  const match=/^nature (\w+) (\d+) (\d+)$/.exec(line);
  if(!match)return;
  const [,key,done,total]=match;
  if(key==="coast" && task.onCoast) {
    try { task.onCoast(); }
    catch(e){task.previewError=e.message;}
  }
  const suffix=["outline","body","formed"].includes(key)?" · "+done+"/"+total:"";
  task.stage=(stages[key]??key)+suffix;
  task.log.push({stage:task.stage,ms:Date.now()-task.started});
}

// 每个进程一次只处理一群。批次结束时释放，交互预取可短暂保留同一版的群界。
function groupProcess(exe,root,info,runId,signal,key,cache) {
  const child=spawn(exe,["nature-batch","--config",info.key+"/"+runId+"/input.tsv","--seed",String(info.seed),"--version",info.id,"--cache",cache],
    {cwd:root,signal,windowsHide:true,stdio:["pipe","pipe","pipe"]});
  let active,error="",ended=false;
  const fail=e=>{error=e.message;ended=true;};
  child.once("error",fail);
  child.stdin.on("error",fail);
  child.stderr.setEncoding("utf8").on("data",s=>{error=(error+s).slice(-2400);});
  child.once("close",(code,reason)=>{
    ended=true;clearTimeout(active?.timer);
    active?.reject(Error(error.trim()||"批量生成退出 "+(reason??code)));
    active=null;
  });
  createInterface({input:child.stdout}).on("line",line=>{
    if(!active)return;
    if(line==="nature complete "+active.task.node+" 0"){
      clearTimeout(active.timer);active.resolve();active=null;
    } else progress(active.task,line);
  });
  return {
    id:info.id,key,usable:()=>!ended&&!active,close:()=>{ended=true;child.stdin.end();},
    generate(task,run) {
      return new Promise((resolve,reject)=>{
        if(ended||active)return reject(Error("批次进程不可用"));
        const timer=setTimeout(()=>{error="生成超时";child.kill();},480000);
        active={task,resolve,reject,timer};
        child.stdin.write(task.node+" "+run+"\n");
      });
    }
  };
}

function run(exe,cwd,cmd,args,task,signal) {
  const child=spawn(exe,[cmd,...Object.entries(args).flatMap(([k,v])=>["--"+k,String(v)])],
    {cwd,signal,windowsHide:true,stdio:["ignore","pipe","pipe"],timeout:480000});
  return new Promise((resolve,reject)=>{
    let error="";
    child.stderr.setEncoding("utf8").on("data",line=>{error=(error+line).slice(-2400);});
    createInterface({input:child.stdout}).on("line",line=>progress(task,line));
    child.once("error",reject);
    child.once("close",(code,reason)=>code===0?resolve():reject(Error(error.trim()||"生成器退出 "+(reason??code))));
  });
}

function snapshot(dir,count) {
  const files={},lists={};
  for(const ext of ["zib","hydro"]) {
    const names=Array.from({length:count},(_,i)=>"island-"+i+"."+ext).sort();
    let rows="";
    for(const name of names) {
      const bytes=read(path.join(dir,name));
      files[name]=hash(bytes);
      rows+=name+" "+bytes.length+" "+files[name]+"\n";
    }
    lists[ext]=hash(rows);
  }
  for(const key of ["config.tsv","weather.bin"]) files[key]=digest(path.join(dir,key));
  return {files,lists};
}

function verifySample(sample) {
  const dir=path.join(sample,"watershed");
  if(!fs.existsSync(dir)) throw Error("缺少 P1 冻结样本。请核对 --p1 目录，复现入口见 docs/NATURAL-WORLD-GENERATOR.md");
  const check=snapshot(dir,fixture.island_count);
  for(const f of fixture.inputs) if(check.files[f.path]!==f.sha256) throw Error("冻结输入校验失败 "+f.path);
  if(check.lists.zib!==fixture.island_list_sha256 || check.lists.hydro!==fixture.hydro_list_sha256 ||
    check.files["island-1.zib"]!==cameras.zibSha256) throw Error("冻结样本的整群清单或观察点身份不符");
  return check;
}

function safeId(value) {
  if(!Number.isInteger(value) || value<0) throw Error("非法岛号");
  return value;
}

export class Groups {
  constructor(workspace,p1,{idleMs=0}={}) {
    this.workspace=workspace;
    this.p1=path.resolve(p1);
    this.root=path.join(workspace.root,".groups");
    this.tasks=new Map();
    this.views=new Map();
    this.controller=new AbortController();
    this.queue=[];
    this.running=new Set();
    this.idleMs=idleMs;
    this.paused=new Set();
    this.samples=path.join(workspace.root,".samples");
    this.index=new Map();
    this.previews=new Map();
    // 只恢复用户显式排入的批次。重启后先暂停，镜头预取不跨会话追跑。
    for(const j of workspace.jobs.values()) {
      const file=this.planFile(j.id);
      if(j.schema!==2 || j.status!=="ready" || !fs.existsSync(file))continue;
      try {
        const plan=json(file);
        if(plan.planetHash!==j.sha256 || !Array.isArray(plan.nodes)||!plan.nodes.length)continue;
        this.paused.add(j.id);
        this.catalog(j.id);
        for(const node of new Set(plan.nodes)) {
          if(!Number.isInteger(node)||node<0||node>=j.checks.count||this.index.get(j.id).get(node)?.audit)continue;
          this.enqueue({id:j.id,node,key:j.id+"-"+node},"batch");
        }
      } catch(e) { console.error("预生成清单不可用",j.id,e.message); }
    }
  }
  planFile(id) { return path.join(this.root,id+"-batch.json"); }
  savePlan(id) {
    const nodes=Array.from(this.tasks.values()).filter(t=>t.id===id && t.batch &&
      (t.state==="queued"||t.state==="running")).map(t=>t.node);
    fs.mkdirSync(this.root,{recursive:true});
    atomicJSON(this.planFile(id),{nodes,planetHash:this.workspace.jobs.get(id).sha256});
  }
  close() {
    clearTimeout(this.idleTimer);
    this.controller.abort();
  }
  async form(info,task,runId,cwd,config) {
    const {id,job,seed,node}=info,exe=this.workspace.exe,signal=this.controller.signal;
    const batch=task.priority==="batch",slot=batch?"worker":"foreground";
    const cache=path.join(this.workspace.root,".cache",task.program,id);
    fs.mkdirSync(cache,{recursive:true});
    let worker=this[slot];
    const reuse=batch ? worker||this.queue.some(q=>q.id===id && this.tasks.get(q.key)?.priority==="batch") : this.idleMs>0;
    // 转向后不等待旧目标。两个前台任务重叠时，后到的仍使用原来的独立进程。
    if(!reuse || worker?.busy)
      return run(exe,cwd,"nature-group",{config:"input.tsv",planet:"planet.bin",seed,node,out:"group",cache:path.relative(cwd,cache)},task,signal);
    if(!batch)clearTimeout(this.idleTimer);
    const key=[id,job.sha256,hash(config),task.program].join("/");
    task.reused=!!worker && worker.usable() && worker.key===key;
    if(!task.reused) {
      worker?.close();
      worker=this[slot]=groupProcess(exe,this.root,info,runId,signal,key,path.relative(this.root,cache));
    }
    worker.busy=true;
    try {
      await worker.generate(task,runId);
    } finally {
      worker.busy=false;
      if(!batch && !signal.aborted) {
        this.idleTimer=setTimeout(()=>{
          if(this.foreground===worker && !worker.busy) {
            worker.close();this.foreground=null;
          }
        },this.idleMs);
      }
    }
  }
  information(id,node) {
    const sample=id==="p1", job=this.workspace.jobs.get(id);
    if(!Number.isSafeInteger(node)||node<0||(sample?node!==6068:job?.schema!==2 || job.status!=="ready" || node>=job.checks.count))
      throw Error("请打开有效的 v2 岛群或独立的 P1 样本");
    const key=id+"-"+node, root=path.join(this.root,key);
    return {key,root,id,node,seed:sample?42:job.seed,sample,job};
  }
  record(info) {
    const file=path.join(info.root,"ready.json");
    if(!fs.existsSync(file)) return null;
    const r=json(file);
    if(!/^[0-9a-f-]{36}$/.test(r.run) || r.id!==info.id || r.node!==info.node ||
       (!info.sample && r.planetHash!==info.job.sha256)) throw Error("岛群记录不属于当前版本");
    return r;
  }
  status(info) {
    const ready=this.record(info), task=this.tasks.get(info.key)??this.failure(info);
    return {ready:ready&&{node:ready.node,count:ready.count,ms:ready.ms,lists:ready.lists,overview:ready.overview,
      analysis:ready.analysis,cameras:info.sample?cameras.points:null},task};
  }
  failure(info) {
    const file=path.join(info.root,"failure.json");
    if(info.sample||!fs.existsSync(file))return null;
    const item=json(file);
    if(!item)return null;
    if(item.id!==info.id||item.node!==info.node||item.planetHash!==info.job.sha256||item.state!=="failed")
      throw Error("失败记录身份不符");
    return item;
  }
  proof(info) {
    const file=path.join(info.root,"proof.json");
    if(!fs.existsSync(file))return null;
    const p=json(file);
    if(p.id!==info.id||p.node!==info.node||p.planetHash!==info.job.sha256)throw Error("轮廓与行星版本不符");
    return p;
  }
  coast(info) {
    const record=this.record(info)??this.proof(info);
    if(!record)throw Error("岛群尚未生成");
    return outline(info,record);
  }
  displayCoast(info) {
    return this.previews.get(info.key)??this.coast(info);
  }
  planet(job) {
    if(this.world?.hash!==job.sha256)
      this.world={hash:job.sha256,planet:readPlanet(this.workspace.load(job.id),job.seed)};
    return this.world.planet;
  }
  report(info,record=this.record(info)??this.proof(info)) {
    const file=path.join(info.root,"review.json");
    if(!record||!fs.existsSync(file))return null;
    const {report,sha256}=json(file);
    if([1,2].includes(report.schema))return null;
    if(report.schema!==3||report.id!==info.id||report.node!==info.node||report.planetHash!==info.job.sha256||
      report.overview!==record.overview||hash(JSON.stringify(report))!==sha256)throw Error("验收报告与岛群不符");
    return report;
  }
  details(info) {
    const report=this.report(info);
    if(!report)return null;
    if(!this.index.has(info.id))this.catalog(info.id);
    const candidates=new Set(report.pairs);
    for(const row of this.index.get(info.id).values())
      if(row.audit?.neighbors?.includes(info.node))candidates.add(row.node);
    if(!candidates.size)return report;
    const current=this.coast(info),planet=this.planet(info.job);
    const gaps=Array.from(candidates,n=>shorelineGap(current,this.coast(this.information(info.id,n)),planet));
    return {...report,gaps:gaps.sort((a,b)=>a.meters-b.meters)};
  }
  inspect(info,record,shape) {
    if(!this.index.has(info.id))this.catalog(info.id);
    const report=inspectCoast(shape,this.planet(info.job),info.job,record,this.index.get(info.id).values(),
      n=>this.coast(this.information(info.id,n)));
    const file=path.join(info.root,"review.json");
    atomicJSON(file,{report,sha256:hash(JSON.stringify(report))});
    return {...report.summary,overview:record.overview,neighbors:report.pairs};
  }
  pinned() {
    if(!fs.existsSync(this.samples))return [];
    return fs.readdirSync(this.samples).filter(n=>/^[a-f0-9]{32}-\d+-\d+-[a-f0-9]{12}$/.test(n))
      .map(n=>json(path.join(this.samples,n,"source.json")));
  }
  catalog(id) {
    this.information(id,0);
    if(!this.index.has(id)) {
      const index=new Map();
      if(fs.existsSync(this.root))for(const name of fs.readdirSync(this.root)) {
        if(!name.startsWith(id+"-")||!/^\d+$/.test(name.slice(33)))continue;
        const node=Number(name.slice(33));
        try {
          const info=this.information(id,node);
          const r=this.record(info)??this.proof(info);
          const failed=this.failure(info);
          if(failed)index.set(node,failed);
          else if(r) {
            const report=this.report(info,r);
            index.set(node,{node,count:r.count,state:r.run?"ready":"outline",comparedTo:r.comparedTo,
              audit:report && {...report.summary,overview:r.overview,neighbors:report.pairs}});
          }
        } catch(e) { index.set(node,{node,state:"failed",error:e.message}); }
      }
      this.index.set(id,index);
    }
    const list=new Map(this.index.get(id));
    for(const t of this.tasks.values()) if(t.id===id&&t.state!=="ready")
      list.set(t.node,{node:t.node,state:t.state,stage:t.stage,error:t.error,priority:t.priority,caseKey:t.caseKey,
        comparedTo:t.comparedTo,preview:this.previews.get(id+"-"+t.node)?.preview});
    return {id,paused:this.paused.has(id),groups:[...list.values()]};
  }
  manage(id,body) {
    const job=this.information(id,0).job;
    if(body.action==="batch"||body.action==="review") {
      const {start,count}=body;
      let nodes;
      if(body.action==="review" && body.center!==undefined) {
        const {center,radius}=body;
        this.information(id,center);
        if(!Number.isFinite(radius)||radius<=0||radius>180)throw Error("请输入 0 到 180 度的正角半径");
        const g=this.planet(job).groups,point=i=>({lat:g.lat[i],lon:g.lon[i]});
        const origin=point(center);
        nodes=Array.from(g.lat.keys()).filter(i=>distance(origin,point(i))<=radius);
      } else {
        if(!Number.isInteger(start)||!Number.isInteger(count)||start<0||count<1||start+count>job.checks.count)
          throw Error("预生成区间超出星球范围");
        nodes=Array.from({length:count},(_,i)=>start+i);
      }
      this.catalog(id);
      for(const node of nodes) {
        const entry=this.index.get(id).get(node);
        if(entry && (body.action==="batch"||entry.audit||entry.state==="failed"))continue;
        const key=id+"-"+node;
        if(this.tasks.get(key)?.state!=="queued"&&!this.running.has(key))
          this.enqueue({id,node,key},"batch");
      }
      this.paused.delete(id);
    } else if(body.action==="pause")this.paused.add(id);
    else if(body.action==="resume")this.paused.delete(id);
    else if(body.action==="stop") {
      this.queue=this.queue.filter(item=>{
        if(item.id!==id||this.tasks.get(item.key).priority!=="batch")return true;
        this.tasks.delete(item.key);return false;
      });
      for(const t of this.tasks.values())if(t.id===id)t.batch=false;
      this.paused.delete(id);
    } else {
      const info=this.information(id,body.node);
      const record=this.record(info);
      if(body.action==="case") {
        const failure=this.failure(info);
        if(failure?.caseKey) {
          readCase(this.workspace,failure.caseKey);
          return {key:failure.caseKey};
        }
        const source=record??this.proof(info);
        if(!source)throw Error("尚无可保存的生成记录");
        return {key:saveCase(this.workspace,info,{stage:"已生成"},{...source,audit:this.report(info,source)})};
      }
      if(body.action==="retest") {
        checkTarget(this.workspace,info,body.key);
        if(this.running.has(info.key))throw Error("该群正在运行，请完成后再重验");
        this.launch(info,true,"open",body.key);
        return {node:info.node};
      }
      if(body.action==="freeze")return freeze(info,record,body.island,this.samples);
      if(body.action!=="prune")throw Error("未知操作");
      if(job.pinned||this.activity().some(t=>t.id===id&&t.node===body.node))throw Error("固定版本或在途任务受保护");
      return {freed:pruneViews(info,record,0)};
    }
    if((body.action==="pause"||body.action==="stop") && this.worker?.id===id && !this.worker.busy) {
      this.worker.close();this.worker=null;
    }
    this.savePlan(id);
    this.pump();
    return this.catalog(id);
  }
  active(id) {
    return Array.from(this.tasks.values()).some(t=>["running","queued"].includes(t.state)&&(!id||t.id===id));
  }
  enqueue({id,node,key},priority) {
    const task={id,node,state:"queued",priority,batch:priority==="batch",stage:"排队中",log:[]};
    this.tasks.set(key,task);
    const item={id,node,key};
    if(priority==="batch")this.queue.push(item);
    else this.queue.unshift(item);
  }
  launch(info,rebuild,priority="open",comparedTo) {
    if(!["open","camera","batch"].includes(priority))throw Error("未知生成优先级");
    const ready=this.record(info);
    if(ready&&!rebuild&&!this.failure(info))return this.status(info);
    const current=this.tasks.get(info.key);
    if(priority!=="batch")this.queue=this.queue.filter(q=>{
      if(q.key===info.key)return false;
      const pending=this.tasks.get(q.key);
      if(pending.priority!=="camera")return true;
      // 镜头转向时，撤回预取优先级，保留用户原先加入的批次。
      if(pending.batch){pending.priority="batch";return true;}
      this.tasks.delete(q.key);return false;
    });
    if(this.running.has(info.key)) {
      if(priority!=="batch" && current.priority!=="open")current.priority=priority;
      return this.status(info);
    }
    if(current?.state==="queued") {
      if(priority!=="batch") {
        if(current.priority!=="open")current.priority=priority;
        this.queue.unshift({id:info.id,node:info.node,key:info.key});
      }
    } else this.enqueue(info,priority);
    if(comparedTo)this.tasks.get(info.key).comparedTo=comparedTo;
    this.pump();
    return this.status(info);
  }
  pump() {
    if(this.controller.signal.aborted || this.running.size>=2)return;
    // 串行预生成。前台保留一条可抢先使用的通道，已开工的群不半途丢弃。
    const i=this.queue.findIndex(q=>this.tasks.get(q.key).priority!=="batch" ||
      (!this.running.size && !this.paused.has(q.id)));
    if(i<0)return;
    const [item]=this.queue.splice(i,1);
    const task=this.tasks.get(item.key);
    const batch=task.batch;
    this.running.add(item.key);
    Object.assign(task,{state:"running",stage:"准备版本快照",started:Date.now()});
    Promise.resolve().then(()=>{
      const info=this.information(item.id,item.node);
      return this.prepare(info,task,this.record(info));
    }).catch(e=>{
      task.state="failed";task.error="群 #"+item.node+" · "+e.message;task.ms=Date.now()-task.started;
    }).finally(()=>{
      this.running.delete(item.key);
      if(batch && !this.controller.signal.aborted && this.workspace.jobs.has(item.id)) {
        try {this.savePlan(item.id);}catch(e){this.paused.add(item.id);console.error("写入预生成进度失败",e.message);}
      }
      if(this.worker && !this.worker.busy && !this.queue.some(q=>q.id===this.worker.id &&
         !this.paused.has(q.id) && this.tasks.get(q.key)?.priority==="batch")) {
        this.worker.close();this.worker=null;
      }
      if(batch)setImmediate(()=>this.pump());else this.pump();
    });
  }
  async prepare(info,task,prior) {
    const {id,node,seed,root,sample,job}=info;
    const runId=randomUUID(), cwd=path.join(root,runId);
    fs.mkdirSync(cwd,{recursive:true});
    try {
      await this.buildRun(info,task,prior,runId,cwd);
      if(!sample && fs.existsSync(path.join(root,"failure.json")))atomicJSON(path.join(root,"failure.json"),null);
    } catch(e) {
      if(!sample&&!this.controller.signal.aborted) {
        const failure={id,node,state:"failed",stage:task.stage,ms:Date.now()-task.started,
          error:"群 #"+node+" · "+e.message,planetHash:job.sha256,comparedTo:task.comparedTo};
        try {
          const source=path.join(cwd,"input.tsv");
          const config=fs.existsSync(source)?read(source).toString():null;
          task.caseKey=failure.caseKey=saveCase(this.workspace,info,{...failure,log:task.log,program:task.program,config});
        } catch(err) {e.message+=" · 现场未保存 "+err.message;failure.error="群 #"+node+" · "+e.message;}
        atomicJSON(path.join(root,"failure.json"),failure);
        this.index.get(id)?.set(node,failure);
      }
      throw e;
    } finally {
      this.previews.delete(info.key);
      delete task.onCoast;
      // 只处置本次创建的临时目录，历史目录及已经发布的群一律保留。
      if(!task.published && fs.existsSync(cwd)) {
        const realRoot=fs.realpathSync(root);
        if(path.dirname(realRoot)!==fs.realpathSync(this.root)||fs.lstatSync(root).isSymbolicLink()||
          path.dirname(fs.realpathSync(cwd))!==realRoot||fs.lstatSync(cwd).isSymbolicLink())
          throw Error("临时目录超出当前岛群");
        fs.rmSync(cwd,{recursive:true,maxRetries:3});
      }
    }
  }
  async buildRun(info,task,prior,runId,cwd) {
    const {id,node,seed,root,sample,job}=info;
    let analysis=null, count=fixture.island_count, signatures;
    const dir=sample?path.join(this.p1,"watershed"):path.join(cwd,"group","watershed");
    const exe=this.workspace.exe,signal=this.controller.signal;
    const proof=sample?null:this.proof(info);
    if(task.priority==="batch" && (prior||proof)) {
      const record=prior??proof;
      const audit=this.inspect(info,record,outline(info,record));
      this.index.get(id).set(node,{node,count:record.count,state:prior?"ready":"outline",audit,comparedTo:record.comparedTo});
      task.state="ready";task.ms=Date.now()-task.started;
      return;
    }
    task.program=digest(exe);
    if(sample) {
      signatures=verifySample(this.p1);
    } else {
      if(![2,3].includes(job.layoutRevision) && job.input.regions.some(c=>c.kind==="exclude"))
        throw Error("此版沿用旧禁区布局，已展开群仍可查看，请按原参数新建后再生成");
      fs.writeFileSync(path.join(cwd,"planet.bin"),this.workspace.load(id));
      const original=read(path.join(this.workspace.root,id,"config.tsv"));
      const config=prior ? read(path.join(root,prior.run,"input.tsv")) :
        proof ? read(path.join(root,"input.tsv")) : Buffer.from(original.toString().trimEnd()+"\n"+this.workspace.islandRules(id));
      if(task.comparedTo && hash(config)!==readCase(this.workspace,task.comparedTo).configHash)
        throw Error("重验输入与原样本不一致");
      const expected=prior??proof;
      if(expected && hash(config)!==expected.files["config.tsv"])throw Error("历史输入已变更，保留旧结果");
      fs.writeFileSync(path.join(cwd,"input.tsv"),config);
      if(!expected)task.onCoast=()=>{
        const shape=decodeFootprint(read(path.join(cwd,"group","coast.nxz")),info,runId);
        this.previews.set(info.key,shape);
        task.previewMs=Date.now()-task.started;
      };
      await this.form(info,task,runId,cwd,config);
      analysis=json(path.join(cwd,"group","analysis.json"));
      count=analysis.islands.length;
      if(!count||analysis.node!==node||analysis.seed!==seed||analysis.allCenters!==job.checks.count)
        throw Error("岛群与行星身份或邻域不一致");
      signatures=snapshot(dir,count);
    }
    const expected=prior??proof;
    if(expected && Object.keys(signatures.files).some(k=>signatures.files[k]!==expected.files[k]))
      throw Error("重建与本版本权威岛体、天气或供水不一致，保留先前结果");
    const source=path.relative(cwd,dir);
    await run(exe,cwd,"nature-view",{config:path.join(source,"config.tsv"),source,seed,node,
      island:count,mode:"overview",out:"overview.ng"},task,signal);
    const ms=Date.now()-task.started;
    const record={id,seed,node,run:runId,count,analysis,ms,reused:!!task.reused,planetHash:job?.sha256,...signatures,
      renderer:digest(exe),overview:digest(path.join(cwd,"overview.ng")),log:task.log};
    if(task.program!==record.renderer)throw Error("生成程序在任务中途改变，请重试");
    if(task.comparedTo)record.comparedTo=task.comparedTo;
    if(expected && expected.overview!==record.overview) throw Error("群级投影与原记录不同，保留先前结果");
    if(!sample) this.workspace.load(id);
    const compact=!sample && task.priority==="batch" && !prior;
    let audit;
    if(!sample) {
      const shape=coastlines(read(path.join(cwd,"overview.ng")),record);
      const preview=this.previews.get(info.key);
      if(preview) {
        checkFootprint(preview,shape);
        record.previewMs=task.previewMs;
      }
      if(task.previewError)record.previewError=task.previewError;
      audit=this.inspect(info,record,shape);
      atomicJSON(path.join(root,"outline.json"),shape);
      record.outlineHash=hash(JSON.stringify(shape));
      record.calendar=digest(path.join(cwd,"group","weather.tsv"));
      if(expected?.calendar && record.calendar!==expected.calendar)throw Error("重建日历与原始群不一致");
      if(compact) {
        fs.copyFileSync(path.join(cwd,"input.tsv"),path.join(root,"input.tsv"));
        atomicJSON(path.join(root,"proof.json"),{...record,run:null,analysis:undefined});
      }
    }
    if(!compact) {
      atomicJSON(path.join(root,"ready.json"),record);
      task.published=true;
    }
    this.index.get(id)?.set(node,{node,count,state:compact?"outline":"ready",comparedTo:record.comparedTo,audit});
    task.state="ready"; task.ms=ms;
  }
  async view(info,body) {
    const record=this.record(info);
    if(!record) throw Error("请先完成整群构建");
    const {id,seed,node,root,sample}=info;
    const cwd=path.join(root,record.run);
    const {mode}=body;
    if(mode==="overview") {
      const file=path.join(cwd,"overview.ng");
      if(digest(file)!==record.overview) throw Error("群级缓存损坏，请重新构建核对");
      return file;
    }
    const island=safeId(body.island);
    if(island>=record.count || !["whole","window","section","point","interior"].includes(mode)) throw Error("请求的岛或视图无效");
    const dir=sample?path.join(this.p1,"watershed"):path.join(cwd,"group","watershed");
    for(const name of ["config.tsv","weather.bin","island-"+island+".zib","island-"+island+".hydro"])
      if(digest(path.join(dir,name))!==record.files[name]) throw Error("权威输入已改变 "+name);
    const source=path.relative(cwd,dir);
    const args={source,config:path.join(source,"config.tsv"),seed,node,island,mode};
    if(!["whole","interior"].includes(mode)) {
      for(const k of ["x","z","span"]) {
        if(!Number.isFinite(body[k]) || Math.abs(body[k])>500000) throw Error("视图坐标或跨度无效");
        args[k]=body[k];
      }
    }
    const key=hash(JSON.stringify([id,record.run,args,digest(this.workspace.exe)]));
    const target=path.join(cwd,key+".ng");
    const checksum=target+".sha256";
    if(fs.existsSync(target)&&fs.existsSync(checksum)&&await fileHash(target)===fs.readFileSync(checksum,"utf8")) return target;
    if(this.views.has(key)) return this.views.get(key);
    if(this.views.size>=2) throw Error("正在提取其他视图，请稍候重试");
    const task={id,node,island,state:"running",started:Date.now(),stage:"读取岛体",log:[]};
    const temp=randomUUID()+".part";
    const promise=run(this.workspace.exe,cwd,"nature-view",{...args,out:temp},task,this.controller.signal)
      .then(async()=>{
        const digest=await fileHash(path.join(cwd,temp));
        fs.renameSync(path.join(cwd,temp),target);
        fs.writeFileSync(checksum,digest);
        return target;
      })
      .finally(()=>this.views.delete(key));
    promise.task=task;
    this.views.set(key,promise);
    return promise;
  }
  activity() {
    return [...this.tasks.values(),...Array.from(this.views.values(),p=>p.task)].filter(t=>t.state==="running");
  }
}
