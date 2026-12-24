// 从已验收的群级网格提取外缘。坐标仍是群内米，X 向东、Z 向南。
// 不读取早期岸线，也不从面积猜轮廓。每条闭环保留崖顶与崖脚高程。
import fs from "node:fs";
import path from "node:path";
import {createHash,randomUUID} from "node:crypto";
import {decode} from "./terrain.mjs";

const hash=data=>createHash("sha256").update(data).digest("hex");
const read=file=>fs.readFileSync(file);
export function atomicJSON(file,value) {
  const tmp=file+"."+randomUUID()+".part";
  fs.writeFileSync(tmp,JSON.stringify(value),{flag:"wx"});
  fs.renameSync(tmp,file);
}

function traceLoops(id,collect,append) {
  const edges=new Map();
  const link=(a,b)=>{
    if(!edges.has(a))edges.set(a,[]);
    edges.get(a).push(b);
  };
  collect((a,b)=>{link(a,b);link(b,a);});
  if(!edges.size||[...edges.values()].some(v=>v.length!==2))throw Error("岸线未闭合 · 岛 "+id);
  const loops=[];
  while(edges.size) {
    const first=edges.keys().next().value,points=[];
    let prev=-1,i=first;
    do {
      const pair=edges.get(i);
      if(!pair)throw Error("岸线重复经过同一顶点");
      append(points,i);
      edges.delete(i);
      const next=pair[0]===prev?pair[1]:pair[0];
      prev=i;i=next;
    } while(i!==first);
    loops.push(points);
  }
  return loops;
}

// NXZ1 是当前任务的临时岸线。它只携带群内水平坐标，不提供推测高程和岛底。
export function decodeFootprint(bytes,info,token) {
  let p=4;
  const u32=()=>{const n=bytes.readUInt32LE(p);p+=4;return n;};
  if(bytes.toString("ascii",0,4)!=="NXZ1"||u32()!==info.seed||u32()!==info.node)throw Error("缩略图来源不符");
  const count=u32(),islands=[];
  if(!count||count>512)throw Error("缩略图岛数无效");
  for(let id=0;id<count;id++){
    const n=u32(),offset=p;
    if(n<3||n>(bytes.length-p)/16)throw Error("缩略图顶点数量无效");
    p+=8*n;
    const loops=traceLoops(id,link=>{
      for(let j=0;j<n;j++){
        const a=u32(),b=u32();
        if(a>=n||b>=n||a===b)throw Error("缩略图边索引错误");
        link(a,b);
      }
    },(pts,i)=>{
      const x=bytes.readFloatLE(offset+8*i),z=bytes.readFloatLE(offset+8*i+4);
      if(!Number.isFinite(x)||!Number.isFinite(z))throw Error("缩略图坐标无效");
      pts.push(x,z);
    });
    if(loops.reduce((sum,line)=>sum+line.length,0)!==2*n)throw Error("缩略图存在孤立点");
    islands.push({id,loops});
  }
  if(p!==bytes.length)throw Error("缩略图有多余字节");
  return {id:info.id,node:info.node,preview:token,islands};
}

export function checkFootprint(early,final) {
  if(early.id!==final.id||early.node!==final.node||early.islands.length!==final.islands.length)
    throw Error("缩略图与最终岛群不符");
  for(const {id,loops} of early.islands) {
    const actual=final.islands[id].loops;
    if(loops.length!==actual.length||loops.some((line,j)=>line.length*2!==actual[j].length||
        line.some((v,k)=>v!==actual[j][(k>>1)*4+(k&1)])))
      throw Error("缩略图与最终岸线不一致 · 岛 #"+id);
  }
}

export function coastlines(bytes,record) {
  if(hash(bytes)!==record.overview) throw Error("群级轮廓指纹不符");
  const buffer=bytes.byteOffset===0&&bytes.byteLength===bytes.buffer.byteLength ? bytes.buffer :
    bytes.buffer.slice(bytes.byteOffset,bytes.byteOffset+bytes.byteLength);
  const {meta,data,indices}=decode(buffer);
  if(meta.seed!==record.seed||meta.node!==record.node||meta.islands.length!==record.count)throw Error("轮廓来源不一致");
  const islands=meta.islands.map((island,id)=>{
    const loops=traceLoops(id,link=>{
      for(let i=island.first;i<island.first+island.count;i+=3) {
        const a=indices[i],b=indices[i+1],c=indices[i+2];
        // 侧壁的第一面由两只顶点和首点正下方的底点组成。
        if((a&1)||(b&1)||c!==a+1)continue;
        if(data[a*10+9]!==id||data[b*10+9]!==id)throw Error("轮廓串岛");
        link(a,b);
      }
    },(points,i)=>{
      const k=i*10;
      points.push(data[k],data[k+2],data[k+1],data[k+11]);
    });
    return {id,rim:island.rim,loops};
  });
  return {id:record.id,node:record.node,overview:record.overview,islands};
}

export function outline(info,record) {
  const file=path.join(info.root,"outline.json");
  if(fs.existsSync(file)) {
    const bytes=read(file);
    if(hash(bytes)===record.outlineHash)return JSON.parse(bytes);
  }
  if(!record.run)throw Error("轮廓缺失或损坏，请重新展开该群");
  return coastlines(read(path.join(info.root,record.run,"overview.ng")),record);
}

// 只清理由服务生成、有配套校验文件的视图，保留整群连续体、天气、供水和固定样本。
export function pruneViews(info,record,keepBytes) {
  if(!record?.run || info.sample || info.job.pinned)return 0;
  const dir=path.join(info.root,record.run);
  if(fs.realpathSync(dir)!==dir || fs.lstatSync(dir).isSymbolicLink())throw Error("视图缓存路径无效");
  const files=fs.readdirSync(dir,{withFileTypes:true}).filter(f=>f.isFile()&&/^[0-9a-f]{64}\.ng$/.test(f.name))
    .map(f=>path.join(dir,f.name)).filter(f=>fs.existsSync(f+".sha256") && fs.lstatSync(f+".sha256").isFile())
    .map(file=>({file,...fs.statSync(file)})).sort((a,b)=>b.mtimeMs-a.mtimeMs);
  let freed=0,total=0;
  for(const {file,size} of files) {
    total+=size;
    if(total<=keepBytes || keepBytes && total===size)continue;
    try { fs.unlinkSync(file);fs.unlinkSync(file+".sha256");freed+=size; }
    catch(e) { if(!["EPERM","EBUSY","ENOENT"].includes(e.code))throw e; }
  }
  return freed;
}

// 从当前发布目录复制，不依赖自然生成服务在线。包名和文件名均由已校验的身份构造。
export function freeze(info,record,id,root) {
  if(!record || !Number.isInteger(id) || id<0 || id>=record.count)throw Error("请先展开并选择有效岛屿");
  if(info.sample)throw Error("P1 已是固定样本");
  const source=path.join(info.root,record.run,"group");
  const key=info.id+"-"+info.node+"-"+id+"-"+record.overview.slice(0,12);
  const destination=path.join(root,key), published=path.join(destination,"source.json");
  if(!record.calendar)throw Error("该历史群缺少已校验的逐日历表。请从同种子新版本生成后固定。");
  const sha256={"weather.tsv":record.calendar};
  for(const name of ["config.tsv","weather.bin","island-"+id+".zib","island-"+id+".hydro"])
    sha256["watershed/"+name]=record.files[name];
  if(fs.existsSync(published)) {
    const existing=JSON.parse(read(published));
    for(const [name,sum] of Object.entries(sha256))
      if(existing.sha256[name]!==sum || hash(read(path.join(destination,name)))!==sum)
        throw Error("固定样本已损坏，保留现场 · "+name);
    return existing;
  }
  const temp=path.join(root,"."+randomUUID());
  fs.mkdirSync(path.join(temp,"watershed"),{recursive:true});
  for(const [name,sum] of Object.entries(sha256)) {
    const bytes=read(path.join(source,name));
    if(hash(bytes)!==sum)throw Error("源文件指纹不符 · "+name);
    fs.writeFileSync(path.join(temp,name),bytes,{flag:"wx"});
  }
  const manifest={key,name:"种子 "+info.seed+" · "+info.id.slice(0,8)+" · "+info.node+" 群 "+id+" 号岛",
    version:info.id,planetHash:record.planetHash,seed:info.seed,node:info.node,island:id,day:85.3125,
    weather:"ZWW2",config_sha1:record.analysis.configHash,island_sha1:record.analysis.islandHash,sha256};
  atomicJSON(path.join(temp,"source.json"),manifest);
  fs.renameSync(temp,destination);
  return manifest;
}
