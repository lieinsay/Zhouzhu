import fs from "node:fs";
import path from "node:path";
import {randomUUID, createHash} from "node:crypto";
import {spawn} from "node:child_process";
import {createInterface} from "node:readline";
import {readPlanet} from "./planet.mjs";
import {recipe, configText, verifyInput,globals} from "./recipe.mjs";

export const here = import.meta.dirname;
export const repo = path.resolve(here, "../..");
const program = path.join(repo, "cmake-build-debug", process.platform === "win32" ? "zhouzhu_gen.exe" : "zhouzhu_gen");
const stages = ["准备独立目录", "行星与历法", "背景风与风带", "浮石板块与岛群", "环流与四季降水", "导出行星", "读回校验", "已保存"];
const hash = bytes => createHash("sha256").update(bytes).digest("hex");
const islandRules=()=>fs.readFileSync(path.join(here,"island.tsv"),"utf8").replaceAll("\r\n","\n");

// 只从校验通过的旧快照提取明确记录的参数，不用新版默认值补全，也不回写清单。
export function legacyParameters(bytes,expectedHash) {
  const result={};
  if(hash(bytes)!==expectedHash) return result;
  const rows=bytes.toString("utf8").split(/\r?\n/).map(line=>line.split("\t"));
  for(const key of ["trade","lapse"]) {
    const matches=rows.filter(r=>r[0]==="planet" && r[1]==="num" && r[2]===globals[key].key);
    if(matches.length!==1 || matches[0].length!==4) continue;
    const value=matches[0][3].trim();
    if(value!=="" && Number.isFinite(Number(value))) result[key]=Number(value);
  }
  return result;
}

function runPlanet(exe, folder, job, progress, signal) {
  // 使用相对参数，避免 Windows 窄字符 argv 损坏含中文的输出路径。
  const args=["planet","--atlas","2","--config","config.tsv","--seed",String(job.seed),"--out","."];
  if(!job.full) args.push("--cache","../.cache/"+job.binaryHash);
  const child = spawn(exe, args,
    {cwd:folder, windowsHide:true, stdio:["ignore","pipe","pipe"], timeout:180000, signal});
  return new Promise((resolve, reject) => {
    let error = "";
    child.stderr.setEncoding("utf8").on("data", data => { error = (error + data).slice(-2048); });
    const lines = createInterface({input:child.stdout});
    lines.on("line", line => {
      const match = /^atlas ([1-5]) ([\d.]+) (derive|hit|miss|invalid|full|write) ([0-9a-f]*)$/.exec(line);
      if (match) progress(Number(match[1]), Number(match[2]),match[3],match[4]);
    });
    child.once("error", reject);
    child.once("close", (code, reason) => {
      if (code === 0) resolve();
      else reject(new Error(error.trim() || "生成器退出 " + (reason || code)));
    });
  });
}

export class Workspace {
  constructor(root, exe = program) {
    this.root = root;
    this.exe = exe;
    this.jobs = new Map();
    fs.mkdirSync(root, {recursive:true});
    for (const dir of fs.readdirSync(root, {withFileTypes:true})) {
      if (!dir.isDirectory() || !/^[0-9a-f]{32}$/.test(dir.name)) continue;
      try {
        const record = JSON.parse(fs.readFileSync(path.join(root, dir.name, "job.json"), "utf8"));
        if (record.id !== dir.name || ![1,2].includes(record.schema) || !Number.isInteger(record.seed)) throw new Error("无效任务清单");
        if(record.schema===1) record.pinned=true;
        if(record.schema===2 && record.input) record.input=recipe(record.input);
        if (record.status === "running") {
          // 旧进程未完成提交，半包不参与版本列表。
          record.status = "failed";
          record.error = "上次服务中断，未发布。可用原种子重试。";
        }
        this.jobs.set(record.id, record);
      } catch (e) {
        console.error(dir.name, e.message);
      }
    }
  }

  list() {
    return Array.from(this.jobs.values(),job=>{
      if(job.schema!==1 || job.status!=="ready") return job;
      let legacy={};
      try {
        const bytes=fs.readFileSync(path.join(this.root,job.id,"config.tsv"));
        legacy=legacyParameters(bytes,job.configHash);
      } catch { /* 目录不完整时保留记录，打开时给出具体错误。 */ }
      return {...job,legacy};
    }).sort((a,b)=>b.started-a.started);
  }

  save(job) {
    const folder = path.join(this.root, job.id);
    const temp = path.join(folder, "job.tmp");
    fs.writeFileSync(temp, JSON.stringify(job, null, 2) + "\n");
    fs.renameSync(temp, path.join(folder, "job.json"));
  }

  load(id) {
    const job = this.jobs.get(id);
    if (job?.status !== "ready") throw new Error("该版本未发布");
    const folder = path.join(this.root, id);
    const bytes = fs.readFileSync(path.join(folder, "planet.bin"));
    if (hash(bytes) !== job.sha256 || hash(fs.readFileSync(path.join(folder, "config.tsv"))) !== job.configHash)
      throw new Error("产物或配置校验失败，保留当前视图。请用原种子另建版本。");
    return bytes;
  }

  start(body) {
    const {full=false,parent=null,...raw}=body;
    const input=recipe(raw);
    if(typeof full!=="boolean") throw Error("全量开关无效");
    if(parent!==null && this.jobs.get(parent)?.status!=="ready") throw Error("来源版本不存在");
    if (this.active) throw new Error("已有生成任务，请等它结束");
    const id = randomUUID().replaceAll("-", "");
    const job = {schema:2, id, seed:input.seed, input, full, parent, pinned:false,layoutRevision:3,
      status:"running", started:Date.now(), log:[], rules:"planet ①–④ / atlas 2 · 集聚与承载 3"};
    fs.mkdirSync(path.join(this.root, id));
    this.jobs.set(id, job);
    this.active = new AbortController();
    this.generate(job, this.active.signal);
    return job;
  }

  async generate(job, signal) {
    const folder = path.join(this.root, job.id);
    const start = performance.now();
    const elapsed = () => Math.round(performance.now() - start);
    const progress = (step, nativeSeconds, cache, key) => {
      job.step = step;
      job.stage = stages[step];
      job.log.push({step, stage:job.stage, ms:elapsed(), nativeSeconds,cache,key});
    };
    try {
      progress(0);
      const config = configText(fs.readFileSync(path.join(here,"defaults.tsv"),"utf8"),job.input);
      fs.writeFileSync(path.join(folder, "config.tsv"), config);
      job.configHash = hash(config);
      const island=islandRules();
      fs.writeFileSync(path.join(folder,"island.tsv"),island);
      job.islandHash=hash(island);
      if (!fs.existsSync(this.exe)) throw new Error("找不到生成器，请先构建 zhouzhu_gen_cli 再重试");
      job.binaryHash = hash(fs.readFileSync(this.exe));
      this.save(job);
      await runPlanet(this.exe, folder, job, progress, signal);
      if (signal.aborted) throw new Error("任务已取消");
      progress(6);
      const bytes = fs.readFileSync(path.join(folder, "planet.bin"));
      inspect(job,bytes);
      progress(7);
      job.ms = elapsed();
      job.status = "ready";
      this.save(job);
    } catch (error) {
      job.status = "failed";
      job.error = signal.aborted ? "任务已取消" : error.message;
      job.ms = elapsed();
      try { this.save(job); } catch (e) { job.error += " · 无法保存任务记录 " + e.message; }
      console.error(job.id, job.error);
    } finally {
      this.active = null;
    }
  }

  pin(id,pinned) {
    const job=this.jobs.get(id);
    if(job?.status!=="ready" || job.schema!==2 || typeof pinned!=="boolean") throw Error("仅可固定或解除新版成品");
    const next={...job,pinned};
    this.save(next);
    this.jobs.set(id,next);
    return next;
  }

  islandRules(id,allowMissing=false) {
    const job=this.jobs.get(id);
    if(job?.schema!==2 || job.status!=="ready")throw Error("未发布的自然版本");
    if(!job.islandHash) {
      // 早期 v2 未另存岛体参数。只相信同一行星上已验过的合并输入，不回写旧任务。
      const dir=path.join(this.root,".groups");
      const prefix=fs.readFileSync(path.join(this.root,id,"config.tsv"),"utf8").trimEnd()+"\n";
      let rules;
      if(fs.existsSync(dir))for(const name of fs.readdirSync(dir)) {
        if(!name.startsWith(id+"-")||!/^\d+$/.test(name.slice(33)))continue;
        const group=path.join(dir,name);
        for(const file of ["ready.json","proof.json"]) {
          if(!fs.existsSync(path.join(group,file)))continue;
          const rec=JSON.parse(fs.readFileSync(path.join(group,file)));
          if(rec.id!==id||rec.planetHash!==job.sha256||rec.node!==Number(name.slice(33))||
             (file==="ready.json"?!/^[a-f0-9-]{36}$/.test(rec.run):rec.run!==null))throw Error("历史群身份不符");
          const merged=fs.readFileSync(path.join(group,rec.run??"","input.tsv"),"utf8");
          if(hash(merged)!==rec.files["config.tsv"] || !merged.startsWith(prefix))throw Error("历史合并输入校验失败");
          const candidate=merged.slice(prefix.length);
          if(rules!==undefined && rules!==candidate)throw Error("历史群配置不一致，请复制为新版后展开");
          rules=candidate;
        }
      }
      if(!rules&&!allowMissing)throw Error("此旧版缺少可核实的岛群参数，请复制为新版后展开");
      return rules;
    }
    const source=fs.readFileSync(path.join(this.root,id,"island.tsv"),"utf8");
    if(hash(source)!==job.islandHash)throw Error("岛群配置快照已变更");
    return source;
  }

  remove(id) {
    const job=this.jobs.get(id);
    if(!job || job.schema!==2 || job.pinned || job.status==="running") throw Error("固定版本、历史记录和在途任务受保护");
    const source=path.resolve(this.root,id), trash=path.resolve(this.root,".trash");
    fs.mkdirSync(trash,{recursive:true});
    const valid=p=>path.dirname(fs.realpathSync(p))===fs.realpathSync(this.root) && !fs.lstatSync(p).isSymbolicLink();
    if(!valid(source) || !valid(trash)) throw Error("输出路径不在当前工作区");
    fs.renameSync(source,path.join(trash,id));
    this.jobs.delete(id);
  }

  // ZZN2 只携带文本输入、身份和一份 ZZPL。没有路径、可执行内容或可写回的阶段缓存。
  export(id) {
    const bytes=this.load(id);
    const {schema,seed,input,sha256,configHash,binaryHash,layoutRevision}=this.jobs.get(id);
    const config=fs.readFileSync(path.join(this.root,id,"config.tsv"),"utf8");
    const island=schema===2?this.islandRules(id,true):undefined;
    const metadata=Buffer.from(JSON.stringify({schema,seed,input,sha256,configHash,binaryHash,config,island,layoutRevision}));
    const header=Buffer.alloc(72);
    header.write("ZZN2");
    header.writeUInt32LE(metadata.length,4);
    header.write(hash(metadata),8);
    return Buffer.concat([header,metadata,bytes]);
  }

  import(bundle) {
    if(bundle.length<72 || bundle.toString("ascii",0,4)!=="ZZN2") throw Error("请选择 .zzn 行星文件");
    const n=bundle.readUInt32LE(4);
    const meta=bundle.subarray(72,72+n),bytes=bundle.subarray(72+n);
    if(n>128*1024 || meta.length!==n || hash(meta)!==bundle.toString("ascii",8,72)) throw Error("导入清单校验失败");
    const {schema,seed,input,sha256,configHash,binaryHash,config,island,layoutRevision}=JSON.parse(meta.toString("utf8"));
    if(![1,2].includes(schema)||!Number.isInteger(seed)||typeof config!=="string"||typeof binaryHash!=="string"||
      !/^[a-f0-9]{64}$/.test(binaryHash)||hash(config)!==configHash||hash(bytes)!==sha256) throw Error("行星版本、配置或产物校验失败");
    const id=randomUUID().replaceAll("-","");
    const job={schema,id,seed,binaryHash,configHash,started:Date.now(),imported:true,pinned:true,
      status:"ready",rules:"planet ①–④ / atlas "+schema,stage:"已导入",log:[],ms:0};
    if(schema===2) {
      if(layoutRevision!==undefined && ![2,3].includes(layoutRevision))throw Error("不支持的岛群布局规则");
      job.layoutRevision=layoutRevision;
      const rules=islandRules();
      // 只认已发布的两份旧表，不向旧版本追加新规则。过渡版只启用了承载。
      const previous=rules.replace("territory.gap_km\t6.0","territory.gap_km\t3.0");
      const legacy=previous.replace(/^island\tnum\tformation\.[^\n]*\n/gm,"");
      if(island!==undefined && island!==previous && island!==(layoutRevision===3?rules:legacy))
        throw Error("岛群配置与本机生成规则不匹配");
      job.input=recipe(input);
      let defaults=fs.readFileSync(path.join(here,"defaults.tsv"),"utf8");
      if(layoutRevision!==3)defaults=defaults.replace(/^planet\tnum\ts03\.islands\.source_competition\t[^\n]*\n/m,"");
      const canonical=configText(defaults,job.input);
      if(config!==canonical) throw Error("手工输入与配置快照不同，或不是本版默认表");
    }
    inspect(job,bytes);
    const folder=path.join(this.root,id);
    fs.mkdirSync(folder);
    fs.writeFileSync(path.join(folder,"planet.bin"),bytes);
    fs.writeFileSync(path.join(folder,"config.tsv"),config);
    if(schema===2 && island!==undefined) {
      job.islandHash=hash(island);
      fs.writeFileSync(path.join(folder,"island.tsv"),island);
    }
    this.save(job);
    this.jobs.set(id,job);
    return job;
  }
}

function inspect(job,bytes) {
  const planet=readPlanet(bytes,job.seed);
  const {count,cols,grids,plates,head,axis}=planet;
  if(head.atlas[0]!==job.schema) throw Error("规则版本与文件头不一致");
  const regions=job.schema===2?verifyInput(planet,job.input):[];
  job.sha256=hash(bytes);
  job.bytes=bytes.length;
  job.checks={count,cols,grids,plates,cells:axis.width*axis.rows,source:head.source,regions};
}
