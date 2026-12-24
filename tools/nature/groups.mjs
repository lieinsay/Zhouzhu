import fs from "node:fs";
import path from "node:path";
import {createHash,randomUUID} from "node:crypto";
import {spawn} from "node:child_process";
import {createInterface} from "node:readline";
import {here,repo} from "./workspace.mjs";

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
  verify:"复算行星并核对全群坐标", forming:"按邻域约束布局，构建原生岸线与地质",
  body:"写入连续岛体与静态水情",formed:"全群岛体已形成",outline:"从交付岛体提取群级轮廓",
  read:"读回岛体、前期天气和供水",triangulate:"生成整岛贴岸网格、侧壁和岛底",
  water:"沿真实河床和湖盆裁剪湿面",saved:"校验视图"
};

function run(exe,cwd,cmd,args,task,signal) {
  const child=spawn(exe,[cmd,...Object.entries(args).flatMap(([k,v])=>["--"+k,String(v)])],
    {cwd,signal,windowsHide:true,stdio:["ignore","pipe","pipe"],timeout:480000});
  return new Promise((resolve,reject)=>{
    let error="";
    child.stderr.setEncoding("utf8").on("data",line=>{error=(error+line).slice(-2400);});
    createInterface({input:child.stdout}).on("line",line=>{
      const match=/^nature (\w+) (\d+) (\d+)$/.exec(line);
      if(!match) return;
      const [_,key,done,total]=match;
      const progress=["outline","body","formed"].includes(key)?" · "+done+"/"+total:"";
      task.stage=(stages[key]??key)+progress;
      task.log.push({stage:task.stage,ms:Date.now()-task.started});
    });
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
  if(!fs.existsSync(dir)) throw Error("缺少 P1 冻结样本。请核对 --p1 目录，复现入口见 tools/nature/README.md");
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
  constructor(workspace,p1) {
    this.workspace=workspace;
    this.p1=path.resolve(p1);
    this.root=path.join(workspace.root,".groups");
    this.tasks=new Map();
    this.views=new Map();
    this.controller=new AbortController();
  }
  close() { this.controller.abort(); }
  information(id,node) {
    const sample=id==="p1", job=this.workspace.jobs.get(id);
    if(sample?node!==6068:job?.schema!==2 || job.status!=="ready" || node>=job.checks.count)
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
    const ready=this.record(info), task=this.tasks.get(info.key);
    return {ready:ready&&{node:ready.node,count:ready.count,ms:ready.ms,lists:ready.lists,overview:ready.overview,
      analysis:ready.analysis,cameras:info.sample?cameras.points:null},task};
  }
  active(id) {
    return Array.from(this.tasks.values()).some(t=>t.state==="running"&&(!id||t.id===id));
  }
  launch(info,rebuild) {
    const ready=this.record(info);
    if((ready&&!rebuild)||this.tasks.get(info.key)?.state==="running") return this.status(info);
    if(this.active()) throw Error("已有岛群正在构建，请稍候");
    const task={id:info.id,node:info.node,state:"running",started:Date.now(),stage:info.sample?"校验 P1 冻结清单":"准备版本快照",log:[]};
    this.tasks.set(info.key,task);
    this.prepare(info,task,ready).catch(e=>{
      task.state="failed"; task.error=`群 #${info.node} · ${e.message}`; task.ms=Date.now()-task.started;
      console.error(task.error);
    });
    return this.status(info);
  }
  async prepare(info,task,prior) {
    const {id,node,seed,root,sample,job}=info;
    const runId=randomUUID(), cwd=path.join(root,runId);
    fs.mkdirSync(cwd,{recursive:true});
    let analysis=null, count=fixture.island_count, signatures;
    const dir=sample?path.join(this.p1,"watershed"):path.join(cwd,"group","watershed");
    const exe=this.workspace.exe,signal=this.controller.signal;
    if(sample) {
      signatures=verifySample(this.p1);
    } else {
      fs.writeFileSync(path.join(cwd,"planet.bin"),this.workspace.load(id));
      const original=read(path.join(this.workspace.root,id,"config.tsv"));
      const island=fs.readFileSync(path.join(here,"island.tsv"),"utf8").replaceAll("\r\n","\n");
      fs.writeFileSync(path.join(cwd,"input.tsv"),original.toString().trimEnd()+"\n"+island);
      await run(exe,cwd,"nature-group",{config:"input.tsv",planet:"planet.bin",seed,node,out:"group"},task,signal);
      analysis=json(path.join(cwd,"group","analysis.json"));
      count=analysis.islands.length;
      if(!count||analysis.node!==node||analysis.seed!==seed||analysis.allCenters!==job.checks.count)
        throw Error("岛群与行星身份或邻域不一致");
      signatures=snapshot(dir,count);
    }
    if(prior && Object.keys(signatures.files).some(k=>signatures.files[k]!==prior.files[k]))
      throw Error("重建与本版本权威岛体、天气或供水不一致，保留先前结果");
    const source=path.relative(cwd,dir);
    await run(exe,cwd,"nature-view",{config:path.join(source,"config.tsv"),source,seed,node,
      island:count,mode:"overview",out:"overview.ng"},task,signal);
    const ms=Date.now()-task.started;
    const record={id,seed,node,run:runId,count,analysis,ms,planetHash:job?.sha256,...signatures,
      renderer:digest(exe),overview:digest(path.join(cwd,"overview.ng")),log:task.log};
    if(prior && prior.overview!==record.overview) throw Error("群级投影与原记录不同，保留先前结果");
    if(!sample) this.workspace.load(id);
    const temp=path.join(root,runId+".tmp");
    fs.writeFileSync(temp,JSON.stringify(record,null,2));
    fs.renameSync(temp,path.join(root,"ready.json"));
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
    if(island>=record.count || !["whole","window","section","point"].includes(mode)) throw Error("请求的岛或视图无效");
    const dir=sample?path.join(this.p1,"watershed"):path.join(cwd,"group","watershed");
    for(const name of ["config.tsv","weather.bin","island-"+island+".zib","island-"+island+".hydro"])
      if(digest(path.join(dir,name))!==record.files[name]) throw Error("权威输入已改变 "+name);
    const source=path.relative(cwd,dir);
    const args={source,config:path.join(source,"config.tsv"),seed,node,island,mode};
    if(mode!=="whole") {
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
