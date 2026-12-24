// 使用独立的无头 Chrome 配置。--preview 只读复核 4195 上的已发布版本。
import assert from "node:assert/strict";
import {spawn} from "node:child_process";
import {once} from "node:events";
import {createServer} from "node:net";
import fs from "node:fs";
import path from "node:path";
import {setTimeout as wait} from "node:timers/promises";
import {repo,here} from "./workspace.mjs";

const flightCheck=process.argv.includes("--flight");
const terrainCheck=process.argv.includes("--terrain")||flightCheck;
const preview=process.argv.includes("--preview")||terrainCheck;
let base="http://127.0.0.1:4195/",root,service,serviceExit;
if(terrainCheck && process.env.NATURE_PORT) base="http://127.0.0.1:"+Number(process.env.NATURE_PORT)+"/";
const output=path.resolve(repo,"build/nature-browser");
const chrome=process.env.CHROME_BIN || (process.platform==="win32" ?
  path.join(process.env.ProgramFiles,"Google/Chrome/Application/chrome.exe") : "chromium");
fs.mkdirSync(output,{recursive:true});

// 自动复核使用独立端口和空目录，不动人工实例。结束后保留原始输出与截图。
async function serve() {
  if(!root) {
    root=fs.mkdtempSync(path.join(output,"run-"));
    const socket=createServer().listen(0,"127.0.0.1");
    await once(socket,"listening");
    base="http://127.0.0.1:"+socket.address().port+"/";
    await new Promise(resolve=>socket.close(resolve));
  }
  service=spawn(process.execPath,[path.join(here,"server.mjs"),"--port",new URL(base).port,"--root",root],
    {windowsHide:true,stdio:["ignore","pipe","inherit"]});
  serviceExit=once(service,"close");
  await Promise.race([once(service.stdout,"data"),serviceExit.then(()=>{throw Error("测试服务启动失败");})]);
}
async function stop() {
  if(!service || service.exitCode!==null) return;
  try {
    await fetch(base+"api/stop",{method:"POST",headers:{"content-type":"application/json"},
      body:JSON.stringify({service:"zhouzhu.nature.v2"})});
  } finally {
    if(!(await Promise.race([serviceExit.then(()=>true),wait(2500,false)]))) service.kill();
    await serviceExit;
  }
}

// 与网页无关的按列定位，直接读取 CLI 文件中特定群和最近格的字节。
function native(job,id) {
  const bytes=fs.readFileSync(path.join(root,job.id,"planet.bin"));
  const count=bytes.readUInt32LE(12), columns=bytes.readUInt32LE(16), grids=bytes.readUInt32LE(20);
  assert.equal(bytes.readUInt32LE(8),job.seed);
  let p=28+bytes.readUInt32LE(24);
  const cells={};
  for(let i=0;i<columns+grids;i++) {
    const size=bytes[p++];
    const name=bytes.toString("utf8",p,p+size);
    p+=size;
    let n=count, k=id;
    if(i>=columns) {
      const h=bytes.readUInt16LE(p), w=bytes.readUInt16LE(p+2);
      n=w*h;
      const x=Math.floor(cells["s03.lon"]+180)%w;
      const y=Math.min(h-1,Math.floor(cells["s03.lat"]+90));
      k=y*w+x;
      p+=20;
    }
    const type=bytes[p++], stride=[4,4,2,1][type];
    cells[name]=bytes[["readFloatLE","readInt32LE","readInt16LE","readUInt8"][type]](p+stride*k);
    p+=stride*n;
  }
  assert.equal(p,bytes.length);
  assert.equal(Object.keys(cells).some(k=>/arable|cls|window|river|\.catch$|s0[5-9]|lod\.|mean_nn_days/.test(k)),false);
  assert.ok(Math.abs(cells["s04.catchment_m3_year"]/(cells["s03.area_km2"]*cells["s04.precip_mm"]*1000)-1)<1e-5);
  return cells;
}

async function until(read,reason) {
  for(let i=0;i<140;i++) {
    const result=await read();
    if(result) return result;
    await wait(100);
  }
  throw new Error("超时 · "+reason);
}

async function connect(profile) {
  const file=path.join(profile,"DevToolsActivePort");
  const port=await until(()=>fs.existsSync(file) && Number(fs.readFileSync(file,"utf8").split("\n")[0]),"启动浏览器");
  const list=await (await fetch("http://127.0.0.1:"+port+"/json/list")).json();
  const socket=new WebSocket(list.find(t=>t.type==="page").webSocketDebuggerUrl);
  await once(socket,"open");
  const calls=new Map(),errors=[];
  socket.onmessage=event=>{
    const {id,result,error,method,params}=JSON.parse(event.data);
    if(method==="Runtime.exceptionThrown") errors.push(params.exceptionDetails.exception?.description);
    if(method==="Log.entryAdded" && params.entry.level==="error") errors.push(params.entry.text);
    if(!calls.has(id)) return;
    const {resolve,reject}=calls.get(id);
    calls.delete(id);
    if(error) reject(new Error(error.message)); else resolve(result);
  };
  let seq=0;
  function send(method,params={}) {
    const id=++seq;
    return new Promise((resolve,reject)=>{
      calls.set(id,{resolve,reject});
      socket.send(JSON.stringify({id,method,params}));
    });
  }
  await send("Runtime.enable");
  await send("Log.enable");
  return {socket,send,errors};
}

async function run({send,errors}) {
  const evaluate=async expression=>{
    if(errors.length) throw Error(errors.join("\n"));
    const reply=await send("Runtime.evaluate",{expression,returnByValue:true,awaitPromise:true});
    if(reply.exceptionDetails) throw Error(reply.exceptionDetails.exception?.description || reply.exceptionDetails.text);
    return reply.result.value;
  };
  const get=async()=> (await (await fetch(base+"api/jobs")).json()).jobs;
  const expect=(expr)=>until(()=>evaluate(expr),expr);
  const setSize=(width,height)=>send("Emulation.setDeviceMetricsOverride",{width,height,deviceScaleFactor:1,mobile:false});
  async function snap(name) {
    await wait(300);
    const {data}=await send("Page.captureScreenshot",{format:"png"});
    fs.writeFileSync(path.join(output,name+".png"),Buffer.from(data,"base64"));
  }
  async function click(selector) {
    const point=await evaluate(`(()=>{const el=document.querySelector('${selector}'); el.scrollIntoView({block:'nearest'}); const r=el.getBoundingClientRect(); return {x:r.left+r.width/2,y:r.top+r.height/2}})()`);
    await mouse("mousePressed",point);
    await mouse("mouseReleased",point);
  }
  const mouse=(type,point)=>send("Input.dispatchMouseEvent",{type,...point,button:"left",clickCount:1});
  const enter=async(selector,text)=>{
    await evaluate(`document.querySelector('${selector}').select()`);
    await send("Input.insertText",{text});
  };
  const ready=seed=>expect(`document.title.startsWith('种子 ${seed} ·') && document.querySelector('#sphere')?.width>0 && document.querySelector('#magnification').textContent`);
  const jobs=await get();
  if(!preview) assert.equal(jobs.length,0,"请使用独立空工作区");
  await setSize(1440,900);
  const selectable=jobs.filter(j=>j.seed===42 && j.schema===2 && j.status==="ready");
  const saved=terrainCheck?selectable.find(j=>j.input?.tilt===34 && !j.input.regions.length)??selectable[0]:selectable[0];
  if(preview) assert.ok(saved,"请先在操作台生成 v2 种子 42");
  if(flightCheck) {
    const {checkFlight}=await import("./test_flight.mjs");
    return checkFlight({send,evaluate,expect,click,snap,base,saved,errors});
  }
  if(terrainCheck) {
    const {checkTerrain}=await import("./test_terrain.mjs");
    return checkTerrain({send,evaluate,expect,click,setSize,snap,mouse,base,saved,errors});
  }
  await send("Page.navigate",{url:preview?base+"?v="+saved.id:base});
  await expect("document.querySelector('#start') && (!document.querySelector('#start').hidden || !document.querySelector('#world').hidden)");
  if(!jobs.some(j=>j.status==="ready")) {
    await snap("first");
    assert.equal((await get()).length,jobs.length);
    await enter("#seed","42949672960");
    await click("#run");
    assert.equal((await get()).length,jobs.length);
    assert.ok(await evaluate("document.querySelector('#hint').classList.contains('error')"));
    await enter("#seed","42");
    await click("#run");
  }
  await ready(42);
  await snap("overview");
  console.log("打开行星",await evaluate("location.href"));
  const ready42=(await get()).find(j=>j.seed===42 && j.schema===2 && j.status==="ready");
  assert.ok(ready42);
  for(const id of ["editParams","closeEditor","editParams","closeEditor"]) {
    await click("#"+id);
    await wait(160);
    await expect("(()=>{const c=document.querySelector('#sphere');return c.getContext('2d').getImageData(c.width/2,c.height/2,1,1).data[3]===255})()");
  }
  assert.equal(await evaluate("new Set([...document.querySelectorAll('[id]')].map(e=>e.id)).size===document.querySelectorAll('[id]').length"),true);
  assert.equal(await evaluate("fetch(document.querySelector('link[rel=icon]').href).then(res=>res.status)"),200);
  const image=async()=>{
    await wait(250);
    return evaluate("document.querySelector('#sphere').toDataURL()");
  };
  await click('[data-layer="precip"]');
  await click("#settingsButton");
  assert.equal(await evaluate("document.querySelector('section#settings').hidden"),false);
  let last=await image();
  for (const key of ["grid","contours","markers","plates","streams","atmosphere","clouds"]) {
    await click("#opt-"+key);
    const frame=await image();
    assert.ok(last!==frame,"显示开关 "+key);
    last=frame;
  }
  await click("#opacity");
  assert.equal(await evaluate("document.querySelector('#amount').textContent"),"50%");
  assert.ok(last!==await image(),"图层透明度");
  await snap("settings");
  await click("#closeSettings");
  assert.equal(await evaluate("document.querySelector('#settings').hidden"),true);
  await send("Page.navigate",{url:base+"?v="+ready42.id});
  await expect("document.querySelector('#layer')?.value==='overview' && document.querySelector('#sphere').width>0");
  for(const key of ["plate_id","precip","speed","band","temp","age","area_km2","background","btype"]) {
    if(["age","area_km2","background","btype"].includes(key))
      await evaluate(`document.querySelector('#layer').value='${key}';document.querySelector('#layer').dispatchEvent(new Event('change'))`);
    else await click('[data-layer="'+key+'"]');
    const locked=({plate_id:"plates",btype:"plates",speed:"streams",background:"streams",area_km2:"markers"})[key];
    if(locked) {
      await click("#settingsButton");
      assert.ok(await evaluate(`document.querySelector('#opt-${locked}').matches(':checked:disabled')`));
      assert.ok(await evaluate("document.querySelector('#settingNote').textContent.includes('固定显示')"));
      await click("#closeSettings");
    }
    await snap(key);
  }
  await click('[data-layer="overview"]');
  await setSize(388,850);
  await snap("narrow");
  await enter("#number","6068");
  await click("#search button");
  await wait(800);
  await snap("narrow-group");
  assert.ok(await evaluate("document.querySelector('#probe').innerText.includes('群心降水由周围格点插值')"));
  await setSize(1440,900);
  await snap("group");
  if(!preview) {
    await verifyVersions();
    await verifyEditor();
  } else {
    const old=jobs.find(j=>j.schema===1 && j.seed===42 && j.status==="ready");
    if(old) {
      assert.ok(old.pinned);
      await send("Page.navigate",{url:base+"?v="+old.id+"&group=6068"});
      await expect("document.querySelector('#applied')?.textContent.includes('旧版')");
      assert.ok(await evaluate("document.querySelector('#probe').innerText.includes('1182.5')"));
      assert.ok(await evaluate("document.querySelector('#layer option[value=geometry]').disabled"));
      await snap("legacy");
      await click("#library");
      await expect(`!!document.querySelector('[data-id="${old.id}"]')`);
      assert.ok(await evaluate(`!document.querySelector('[data-id="${old.id}"]').innerText.includes('删除')`));
      await snap("legacy-versions");
      await click(`article[data-id="${saved.id}"] .version-actions button:nth-child(3)`);
      await expect("!!document.querySelector('#sameView')");
      const compared=await evaluate("Array.from(document.querySelectorAll('#comparison tbody tr'),r=>[...r.cells].map(c=>c.textContent))");
      for(const [label,key,unit] of [["信风速度","trade","m/s"],["温度直减率","lapse","°C/km"]]) {
        const row=compared.find(r=>r[0]===label);
        assert.equal(row[1],old.legacy[key]+" "+unit);
      }
      await snap("legacy-compare");
      console.log("只读旧链接与新版并存",old.id,saved.id);
    }
  }
  assert.deepEqual(errors,[]);

  async function verifyEditor() {
    await setSize(1440,900);
    await click('[data-layer="overview"]');
    const before=await get();
    await click("#editParams");
    await snap("draft");
    const clearTilt=async()=>{
      await evaluate(`document.querySelector('[data-field="global.tilt"]').select()`);
      await send("Input.dispatchKeyEvent",{type:"rawKeyDown",key:"Backspace",windowsVirtualKeyCode:8});
      await send("Input.dispatchKeyEvent",{type:"keyUp",key:"Backspace",windowsVirtualKeyCode:8});
      assert.ok(await evaluate("document.querySelector('#draftError').textContent.includes('轴倾角') && document.querySelector('#applyDraft').disabled"));
    };
    const errorVisible=()=>evaluate("(()=>{const e=document.querySelector('#draftError'),r=e.getBoundingClientRect();return r.top>0 && r.bottom<innerHeight && e.contains(document.elementFromPoint(r.x+15,r.y+10))})()");
    await clearTilt();
    await click("#undo");
    assert.equal(await evaluate(`document.querySelector('[data-field="global.tilt"]').value`),"34");
    await clearTilt();
    await enter('[data-field="global.trade"]',"7");
    await click("#addRegion");
    assert.ok(await errorVisible());
    await click("#restore");
    await enter('[data-field="global.tilt"]',"26");
    await click("#draw");
    const from={x:495,y:373},to={x:571,y:397};
    await mouse("mousePressed",from);
    await mouse("mouseMoved",{...to,buttons:1});
    await mouse("mouseReleased",to);
    await expect("!!document.getElementById('cap-0')");
    await snap("drawn");
    assert.equal((await get()).length,before.length);
    assert.equal(await evaluate("document.querySelector('#version').value"),ready42.id);
    await click("#undo");
    assert.equal(await evaluate("document.querySelectorAll('#regionInputs section').length"),0);
    await click("#addRegion");
    await evaluate("document.querySelector('#ruleKind').value='require';document.querySelector('#ruleKind').dispatchEvent(new Event('change'))");
    await click("#addRegion");
    await enter('[data-field="1.radius"]',"5");
    assert.ok(await evaluate("document.querySelector('#draftError').textContent.includes('#2') && document.querySelector('#applyDraft').disabled"));
    assert.ok(await errorVisible(),"冲突须在提交区可见");
    await snap("conflict");
    await setSize(366,800);
    await evaluate("document.querySelector('#cap-1').scrollIntoView({block:'center'})");
    await wait(250);
    assert.ok(await errorVisible(),"窄屏冲突须可见");
    await snap("narrow-conflict");
    await setSize(1440,900);
    await click("#cap-1 [data-remove]");
    await click("#addStorm");
    await enter('[data-field="storm.lon"]',"-20");
    await click("#applyDraft");
    await expect("document.querySelector('#editor').hidden && document.querySelector('#applied').textContent.includes('0 群心')");
    const changed=(await get())[0];
    assert.equal(changed.parent,ready42.id);
    assert.equal(changed.input.tilt,26);
    assert.equal(changed.input.storm.lon,-20);
    assert.equal(changed.checks.regions[0],0);
    await snap("revised");
    await click("#library");
    await expect("document.querySelectorAll('#versionRows article').length>1");
    await snap("versions");
    await click("#versionRows article:nth-child(2) .version-actions button:nth-child(3)");
    await expect("document.querySelector('#sameView')");
    await snap("compare");
    await click("#hideCompare");
    await click("#versionRows article:first-child .version-actions button:nth-child(5)");
    await expect("document.querySelector('#versionRows article:first-child')?.innerText.includes('已固定')");
    assert.ok((await get())[0].pinned);
    const file=path.join(root,"saved.zzn");
    const href=await evaluate("document.querySelector('#versionRows article:first-child a').href");
    fs.writeFileSync(file,new Uint8Array(await (await fetch(href)).arrayBuffer()));
    const {root:doc}=await send("DOM.getDocument");
    const {nodeId}=await send("DOM.querySelector",{nodeId:doc.nodeId,selector:"#bundle"});
    await send("DOM.setFileInputFiles",{nodeId,files:[file]});
    await expect("!document.querySelector('#versionsDialog').open && document.querySelector('#applied').textContent.includes('导入')");
    const imported=(await get())[0];
    assert.equal(imported.sha256,changed.sha256);
    assert.ok(imported.imported && imported.pinned);
    await click("#library");
    await expect("document.querySelector('#versionRows article:first-child')?.innerText.includes('导入')");
    await click("#versionRows article:first-child .version-actions button:nth-child(2)");
    await expect("!document.querySelector('#editor').hidden");
    assert.equal(await evaluate(`document.querySelector('[data-field="global.tilt"]').value`),"26");
    await setSize(366,800);
    await snap("narrow-draft");
    assert.ok(await evaluate("document.documentElement.scrollWidth<=innerWidth"));
    await click("#fullCompute");
    await click("#applyDraft");
    await expect("document.querySelector('#editor').hidden");
    const replay=(await get())[0];
    assert.equal(replay.sha256,changed.sha256);
    assert.equal(replay.full,true);
    await setSize(1440,900);
    await click("#library");
    await expect(`document.querySelector('#versionRows article:first-child')?.dataset.id==='${replay.id}'`);
    await click("#versionRows article:nth-child(2) .version-actions button:nth-child(5)");
    await expect("document.querySelector('#versionRows article:nth-child(2) button:last-child')?.disabled===false");
    await click("#versionRows article:nth-child(2) button:last-child");
    await click("#confirmDelete");
    await until(async()=>!(await get()).find(v=>v.id===imported.id),"删除导入副本");
    assert.equal((await get()).find(j=>j.id===changed.id).pinned,true);
    console.log("参数、球面拖圈、撤销、冲突、版本对照、固定、文件导入与全量复算通过",replay.sha256);
  }

  async function verifyVersions() {
    const change=async id=>{
      await evaluate(`document.querySelector('#version').value='${id}';document.querySelector('#version').dispatchEvent(new Event('change'))`);
      await expect(`new URL(location.href).searchParams.get('v')==='${id}'`);
    };
    async function checkProbe(job,id) {
      const f=native(job,id);
      await click('[data-layer="precip"]');
      await wait(240);
      const panel=await evaluate("document.querySelector('#probe').innerText");
      const rain=f["s04.climate_grid.precip"]*4000;
      assert.ok(panel.includes("最近格 · 年降水 "+rain.toFixed(1)+" mm/年"),panel);
      for(const key of ["s03.area_km2","s03.height_m","s04.temp","s04.precip_mm"]) {
        assert.ok(panel.includes(f[key].toFixed(1)),key+" "+panel);
      }
      const point=await evaluate("(()=>{const r=document.querySelector('#sphere').getBoundingClientRect();return {x:r.left+r.width/2,y:r.top+r.height/2}})()");
      await click("#clear");
      await mouse("mouseMoved",point);
      await expect(`document.querySelector('#tip').innerText.includes('岛群 #${id}')`);
      await mouse("mousePressed",point); await mouse("mouseReleased",point);
      await expect(`document.querySelector('#title').textContent==='岛群 #${id}'`);
      console.log("原生 / 悬停 / 点选",job.seed,id,"年雨量",f["s04.precip_mm"],"最近格",rain,"耗时",job.ms,job.sha256);
    }
    await checkProbe(ready42,6068);
    // 独立模拟剪贴板接收端，避免占用使用者的系统剪贴板。
    await evaluate("Object.defineProperty(navigator,'clipboard',{value:{writeText:text=>window.copied=text}})");
    await click("#copyView");
    const link=await evaluate("window.copied");
    assert.equal(new URL(link).searchParams.get("group"),"6068");
    await click("#new"); await enter("#seed","73");
    assert.equal((await get()).length,1);
    await click("#create [data-close]");
    assert.equal(await evaluate("location.href"),link);
    await click("#new"); await click("#run");
    await expect("!document.querySelector('#progress').hidden && !document.querySelector('#job').hidden");
    await ready(73);
    const next=(await get())[0];
    assert.notEqual(next.sha256,ready42.sha256);
    assert.deepEqual(next.log.map(l=>l.step),[0,1,2,3,4,5,6,7]);
    await enter("#number","7999"); await click("#search button"); await wait(850);
    await checkProbe(next,7999);
    await enter("#number","8000"); await click("#search button");
    assert.equal(await evaluate("document.querySelector('#title').textContent"),"岛群 #7999");
    assert.equal(await evaluate("document.querySelector('#searchError').hidden"),false);
    const restored=await evaluate("location.href");
    await stop(); await serve();
    await send("Page.navigate",{url:base});
    await ready(73);
    await expect("document.querySelector('#title').textContent==='岛群 #7999'");
    assert.equal(await evaluate("location.href"),restored);
    await send("Page.navigate",{url:link});
    await ready(42);
    await expect("document.querySelector('#title').textContent==='岛群 #6068'");
    assert.equal(await evaluate("location.href"),link);
    await change(next.id);
    await click("#new"); await enter("#seed","42"); await click("#run");
    const failed=(await get())[0];
    assert.equal(failed.status,"running");
    // 仅在新测试目录制造实际输出冲突，确认 C++ 非零退出、重启和重试。
    fs.mkdirSync(path.join(root,failed.id,"planet.bin"));
    await expect("!document.querySelector('#retry').hidden && !document.querySelector('#job').hidden");
    assert.equal((await get())[0].status,"failed");
    assert.ok(!/\uFFFD/.test((await get())[0].error),"失败原因须为 UTF-8");
    assert.equal(await evaluate("document.querySelector('#version').value"),next.id);
    await snap("failure");
    await stop(); await serve();
    assert.equal((await get())[0].status,"failed");
    await click("#retry");
    await change(ready42.id);
    await expect("document.querySelector('#version').options.length===3");
    const retried=(await get())[0];
    assert.equal(retried.sha256,ready42.sha256);
    assert.notEqual(retried.id,ready42.id);
    assert.equal(await evaluate("document.querySelector('#version').value"),ready42.id);
    await click("#records"); await snap("checks");
    await click("#report [data-close]");
    // 实际手势与相机控制。
    const center={x:470,y:385};
    const original=await evaluate("location.href");
    await mouse("mousePressed",center);
    await mouse("mouseMoved",{x:540,y:445,buttons:1});
    await mouse("mouseReleased",{x:540,y:445});
    assert.notEqual(await evaluate("location.href"),original);
    await send("Input.dispatchMouseEvent",{type:"mouseWheel",...center,deltaX:0,deltaY:-150});
    await expect("Number(new URL(location.href).searchParams.get('zoom'))>1");
    await click("#spin"); await wait(450); await click("#spin");
    await click("#resetView"); await wait(800);
    assert.equal(await evaluate("location.href"),original);
    const layerCount=await evaluate(`(async()=>{
      const menu=document.querySelector('#layer');
      for(const option of menu.options) {
        menu.value=option.value;
        menu.dispatchEvent(new Event('change'));
        await new Promise(requestAnimationFrame);
        if(document.querySelector('#source').textContent.includes('undefined')) throw Error(option.textContent);
      }
      return menu.options.length;
    })()`);
    assert.equal(layerCount,46);
    await setSize(320,720);
    for(const key of ["overview","plate_id","band","share0"]) {
      await evaluate(`document.querySelector('#layer').value='${key}';document.querySelector('#layer').dispatchEvent(new Event('change'))`);
      assert.ok(await evaluate("document.documentElement.scrollWidth<=innerWidth"),"窄栏溢出 "+key);
    }
    await snap("small");
    console.log("重启、复制重开、真实失败、重试、版本隔离、镜头和窄栏通过",root);
  }
}
const profile=fs.mkdtempSync(path.join(output,"chrome-"));
const child=spawn(chrome,["--headless=new","--no-first-run","--disable-background-networking","--disable-sync",
  ...(terrainCheck?["--enable-unsafe-swiftshader"]:[]),
  "--remote-debugging-port=0","--user-data-dir="+profile,"about:blank"],{windowsHide:true,stdio:"ignore"});
const closed=once(child,"close");
let page;
try {
  await once(child,"spawn");
  if(!preview) await serve();
  page=await connect(profile);
  await run(page);
} finally {
  if(!preview) await stop();
  if(page) {
    await Promise.race([page.send("Browser.close").catch(()=>{}),wait(800)]);
    page.socket.close();
  }
  if(!(await Promise.race([closed.then(()=>true),wait(2000,false)]))) child.kill();
  await closed;
  assert.equal(path.dirname(fs.realpathSync(profile)),fs.realpathSync(output));
  fs.rmSync(profile,{recursive:true,force:true,maxRetries:5});
}
