// 服务存储与 C++ 增量对照。只操作这次新建的目录。
import assert from "node:assert/strict";
import {spawnSync} from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import {setTimeout as wait} from "node:timers/promises";
import {Workspace,here,repo,legacyParameters} from "./workspace.mjs";
import {createHash} from "node:crypto";
import {readPlanet} from "./planet.mjs";
import {conflicts} from "./recipe.mjs";

const output=path.join(repo,"build");
fs.mkdirSync(output,{recursive:true});
const root=fs.mkdtempSync(path.join(output,"nature-v2-verify-"));
const partial=Buffer.from("planet\tnum\ts02.wind.trade_speed\t9.5\r\n");
assert.deepEqual(legacyParameters(partial,createHash("sha256").update(partial).digest("hex")),{trade:9.5});
assert.deepEqual(legacyParameters(partial,"mismatch"),{});
let ws=new Workspace(root);
async function generate(input,expected="ready") {
  const job=ws.start(input);
  while(ws.active) await wait(30);
  assert.equal(job.status,expected,job.error);
  return job;
}
const steps=j=>j.log.filter(l=>l.step>=2 && l.step<=4).map(l=>l.cache).join("/");
const original=await generate({seed:42});
assert.equal(steps(original),"miss/miss/miss");
const circle={lat:35,lon:178,radius:15};
const changes=[
  [{tilt:26},"hit/hit/miss"],
  [{lapse:4},"hit/hit/miss"],
  [{trade:6},"miss/miss/miss"],
  [{storm:{...circle,speed:40}},"miss/miss/miss"],
  [{regions:[{...circle,kind:"activity",factor:2}]},"hit/miss/miss"],
  [{regions:[{...circle,kind:"exclude"},{lat:89,lon:-170,radius:5,kind:"require"}]},"hit/miss/miss"],
  [{seed:73},"hit/miss/miss"],
  [{},"hit/hit/hit"]
];
for(const [change,expected] of changes) {
  const input={seed:42,...change};
  const inc=await generate(input);
  const full=await generate({...input,full:true});
  assert.equal(steps(inc),expected);
  assert.equal(steps(full),"full/full/full");
  assert.equal(inc.sha256,full.sha256);
  assert.equal(inc.sha256===original.sha256,!Object.keys(change).length);
  if(inc.input.regions.some(c=>c.kind==="exclude")) assert.equal(inc.checks.regions[0],0);
  if(inc.input.storm) assert.deepEqual(readPlanet(ws.load(inc.id),inc.seed).head.g_storm,[35,178,15]);
  console.log(JSON.stringify(change),steps(inc),inc.ms,full.ms,inc.sha256);
}
const bad=await generate({seed:42,regions:[{...circle,kind:"require",radius:3},{...circle,kind:"exclude"}]},"failed");
assert.match(bad.error,/#1.*#2/);
for(const lat of [0,90,-90]) {
  const regions=[{lat,lon:-180,radius:1,kind:"require"},{lat,lon:lat?53:180,radius:1,kind:"exclude"}];
  assert.match(conflicts({regions})[0],/#1.*#2/);
  assert.match((await generate({seed:42,regions},"failed")).error,/#1.*#2/);
  regions[0].radius=1.000001;
  assert.deepEqual(conflicts({regions}),[]);
}
assert.throws(()=>ws.load(bad.id));
assert.throws(()=>ws.start({seed:42,tilt:81}));
assert.throws(()=>ws.start({seed:42,ships:5}));
const key=original.log.find(l=>l.step===3).key;
fs.appendFileSync(path.join(root,".cache",original.binaryHash,key+".stage"),"broken");
const repaired=await generate({seed:42});
assert.equal(steps(repaired),"hit/invalid/hit");
assert.equal(repaired.sha256,original.sha256);
ws.pin(original.id,true);
ws=new Workspace(root);
assert.throws(()=>ws.remove(original.id));
const archive=ws.export(original.id);
const imported=ws.import(archive);
assert.equal(imported.sha256,original.sha256);
assert.notEqual(imported.id,original.id);
assert.throws(()=>ws.remove(imported.id));
archive[archive.length-5]^=1;
assert.throws(()=>ws.import(archive),/校验/);
ws.pin(imported.id,false);
ws.remove(imported.id);
assert.equal(new Workspace(root).jobs.has(imported.id),false);
assert.ok(ws.load(original.id));

// 无缓存的原生 CLI 额外注入旧键，不能改变任意输出字节。
const legacyKeys=["shared.ships.bridge_days","shared.ships.small_days","shared.ships.big_days","shared.day_range_km",
  "shared.scale.arable_frac_mean","s03.islands.arable_frac_sigma","s03.islands.expedition_pairs",
  "s03.islands.expedition_min_lon_sep_deg","skeleton.d_lon_west","skeleton.d_lon_east","skeleton.d_density_mult",
  "skeleton.g_delta_deg","skeleton.g_radius_deg","skeleton.detour_arc_boost","skeleton.detour_arc_halfwidth_deg",
  "skeleton.detour_arc_gap_deg","skeleton.eq_core_halfwidth_deg","s04.climate.river_capacity_bonus",
  "s04.climate.river_min_mm","s04.climate.dormant_rain_eff"].map(k=>"planet\tnum\t"+k+"\t99");
legacyKeys.push("planet\tvec\tskeleton.d_lat_range\t-80,80","planet\tvec\ts03.islands.arable_frac_range\t0.8,1",
  "planet\tstr\tskeleton.g_anchor_edge\ttrades_top_deg","planet\tvec\ts04.climate.rain_line_frac\t0.3,0.9");
const tsv=fs.readFileSync(path.join(here,"defaults.tsv"),"utf8")+"\n"+legacyKeys.join("\n");
const folder=path.join(root,"perturbed");
fs.mkdirSync(folder);
fs.writeFileSync(path.join(folder,"config.tsv"),tsv);
const r=spawnSync(ws.exe,["planet","--atlas","2","--config","config.tsv","--seed","42","--out","."],
  {cwd:folder,windowsHide:true,timeout:30000});
assert.equal(r.status,0,r.stderr.toString());
assert.ok(ws.load(original.id).equals(fs.readFileSync(path.join(folder,"planet.bin"))));
console.log("全量对照、旧键扰动",legacyKeys.length,"项、缓存损坏重算、冲突、固定保护、导入导出通过",root);
