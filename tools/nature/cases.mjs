// 问题样本保留生成输入和邻域身份。独立于视图缓存，跨版本只比较同一个物理目标。
import fs from "node:fs";
import path from "node:path";
import {createHash} from "node:crypto";
import {atomicJSON} from "./atlas.mjs";
import {recipe} from "./recipe.mjs";
import {readPlanet} from "./planet.mjs";

const sha=data=>createHash("sha256").update(data).digest("hex");
const valid=key=>typeof key==="string" && /^[a-f0-9]{64}$/.test(key);
const directory=ws=>path.join(ws.root,".cases");

export function readCase(ws,key) {
  if(!valid(key))throw Error("异常样本编号无效");
  const bytes=fs.readFileSync(path.join(directory(ws),key+".json"));
  if(sha(bytes)!==key)throw Error("异常样本已损坏");
  const c=JSON.parse(bytes);
  if(c.schema!==1 || !Number.isInteger(c.node) || c.node<0 || c.input.seed!==c.seed ||
    !valid(c.planetHash) || (c.config!==null && sha(c.config)!==c.configHash))throw Error("异常样本清单无效");
  return {...c,input:recipe(c.input)};
}

export function listCases(ws) {
  if(!fs.existsSync(directory(ws)))return [];
  return fs.readdirSync(directory(ws)).filter(name=>name.endsWith(".json")&&valid(name.slice(0,-5))).map(name=>{
    const key=name.slice(0,-5);
    try {
      const {id,node,input,planetHash,created,error,stage,point,ms,overview}=readCase(ws,key);
      return {key,id,node,input,planetHash,created,error,stage,point,ms,overview};
    } catch(e) {return {key,invalid:e.message};}
  }).sort((a,b)=>b.created-a.created);
}

export function saveCase(ws,info,task,record) {
  const {job,id,node,seed,root}=info;
  const {groups}=readPlanet(ws.load(id),seed);
  const config=record ? fs.readFileSync(path.join(root,record.run??"","input.tsv"),"utf8") : task.config??null;
  if(record && sha(config)!==record.files["config.tsv"])throw Error("样本源输入已改变");
  const sample={schema:1,id,node,seed,input:job.input,point:[groups.lat[node],groups.lon[node]],
    config,configHash:config===null?null:sha(config),planetHash:job.sha256,program:record?.renderer??task.program,
    created:Date.now(),stage:task.stage,error:task.error,ms:record?.ms??task.ms,log:record?.log??task.log,
    overview:record?.overview,stats:record?.audit,comparedTo:task.comparedTo};
  const key=sha(JSON.stringify(sample));
  fs.mkdirSync(directory(ws),{recursive:true});
  atomicJSON(path.join(directory(ws),key+".json"),sample);
  return key;
}

export function checkTarget(ws,info,key) {
  const c=readCase(ws,key);
  if(c.id===info.id)throw Error("请在新的同源版本重验，原版本可直接重试");
  if(c.node!==info.node || c.planetHash!==info.job.sha256 || c.seed!==info.seed)
    throw Error("行星或目标群已变化，不能按旧群号重验");
  ws.load(info.id);
  const config=fs.readFileSync(path.join(ws.root,info.id,"config.tsv"),"utf8").trimEnd()+"\n"+ws.islandRules(info.id);
  if(sha(config)!==c.configHash)throw Error("样本输入缺失或参数已变化，请按原参数另建版本");
  return c;
}
