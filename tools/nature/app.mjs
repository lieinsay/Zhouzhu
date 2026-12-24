import {clamp,readPlanet} from "./planet.mjs";
import {categories,layers} from "./layers.mjs";
import {Globe,home,defaults,backdrop} from "./globe.mjs";
import {position,details,source,tooltip,legend} from "./probe.mjs";
import {Editor,applied} from "./editor.mjs";
import {versions,stageReport} from "./versions.mjs";

const $ = id => document.getElementById(id);
let jobs=[],current,request=0,pending,notice,pollTimer;
let syncIslands;
const storage="nature.view.v1";
const short = id => id.slice(0,8);
const duration = ms => (ms/1000).toFixed(2)+" 秒";
const stamp = job => new Date(job.started).toLocaleString("zh-CN",{hour12:false});
const title = job => "种子 "+job.seed+" · "+short(job.id)+(job.schema===1?" · 旧版只读":job.pinned?" · 已固定":"");
const escapeText = text => String(text).replaceAll("&","&amp;").replaceAll("<","&lt;").replaceAll(">","&gt;");
const shortcuts = {overview:"全景",plate_id:"板块",precip:"降水",temp:"气温",speed:"风场",band:"风带"};
const switches = {markers:"岛群标记",grid:"经纬网",atmosphere:"大气辉光",clouds:"示意云纹",plates:"板块边界",streams:"风向流线",contours:"等值线"};
const scene=new Globe($("sphere"),{
  guide:kind=>editor.guide(kind),
  addCap:(kind,values)=>editor.add(kind,values,editor.replacing),
  spin:active=>$("spin").setAttribute("aria-pressed",active),
  drawn() {
    $("viewPos").textContent="中心　"+position(scene.camera.lat,scene.camera.lon,1);
    $("magnification").textContent=scene.camera.zoom.toFixed(2)+"×";
  },
  hover(point,e) {
    const tip=$("tip");
    tip.hidden=!point;
    if (!point) return;
    tip.innerHTML=tooltip(scene,point);
    tip.style.left=clamp(e.offsetX+16,4,scene.w-tip.offsetWidth-4)+"px";
    tip.style.top=clamp(e.offsetY+18,4,scene.h-tip.offsetHeight-4)+"px";
    if(e.offsetX+16+tip.offsetWidth>scene.w) tip.style.left=Math.max(0,e.offsetX-tip.offsetWidth-15)+"px";
  },
  select:selectPoint,
  changed:remember
});
const editor=new Editor(scene,start);
$("editParams").onclick=()=>{
  if($("editor").hidden) editor.open(current);
  else editor.close();
};
versions({api,scene,title,stamp,toast,active:()=>current,refresh:refreshJobs,
  open(job,params) {
    pending=null;
    return openVersion(job,params);
  },
  async copy(job) {
    pending=null;
    if(current?.id===job.id || await openVersion(job)) editor.open(job,true);
  }});

function toast(text) {
  $("toast").textContent=text;
  $("toast").hidden=false;
  clearTimeout(notice);
  notice=setTimeout(()=>$("toast").hidden=true,2300);
}

async function api(path="",body) {
  const res=await fetch("/api/jobs"+path,body && {
    method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)
  });
  if(!res.ok) throw new Error((await res.json()).error);
  return path.endsWith(".bin") ? new Uint8Array(await res.arrayBuffer()) : res.json();
}

function viewQuery() {
  const {camera,config,selection,layer}=scene;
  const params=new URLSearchParams({v:current.id,layer:layer.key,
    lat:camera.lat.toFixed(6),lon:camera.lon.toFixed(6),zoom:camera.zoom.toFixed(4),
    show:Object.keys(switches).filter(k=>config[k]).join(","),opacity:config.opacity});
  if(selection?.id!==undefined) params.set("group",selection.id);
  else if(selection) params.set("point",selection.lat+","+selection.lon);
  if(scene.flight?.coverage())params.set("coverage",scene.flight.coverage());
  return "?"+params;
}

function remember() {
  if(!current) return;
  const query=viewQuery();
  history.replaceState(null,"",query);
  try {localStorage.setItem(storage,query);} catch {}
}

function parseView(params,planet) {
  const camera=home(),config=defaults();
  const {groups:g,count}=planet;
  function get(key,min,max,fallback) {
    const raw=params.get(key), value=Number(raw);
    return raw && Number.isFinite(value) && value>=min && value<=max ? value : fallback;
  }
  camera.lat=get("lat",-90,90,camera.lat);
  camera.lon=get("lon",-180,180,camera.lon);
  camera.zoom=get("zoom",.7,planet.natural?64:32,1);
  config.opacity=get("opacity",0,1,config.opacity);
  if(params.has("show")) {
    const enabled=params.get("show").split(",");
    for(const k of Object.keys(switches)) config[k]=enabled.includes(k);
  }
  const layer=Object.hasOwn(layers,params.get("layer")) && (!layers[params.get("layer")].v2||planet.natural)?params.get("layer"):"overview";
  let selection=null;
  if(params.has("group")) {
    const id=get("group",0,count-1,-1);
    if(!Number.isInteger(id) || id===-1) throw new Error("此定位的岛群编号无效");
    selection={id,lat:g.lat[id],lon:g.lon[id]};
    if(!params.has("lat")) Object.assign(camera,{lat:selection.lat,lon:selection.lon,zoom:params.has("zoom")?camera.zoom:3});
  } else if(params.has("point")) {
    const [lat,lon]=params.get("point").split(",").map(Number);
    if(Math.abs(lat)<=90 && Math.abs(lon)<=180) selection={lat,lon};
  }
  return [camera,config,layer,selection];
}

async function openVersion(job,params=new URLSearchParams()) {
  const seq=++request;
  $("version").value=job.id;
  try {
    const bytes=await api("/"+job.id+"/planet.bin");
    if(seq!==request) return;
    const planet=readPlanet(bytes,job.seed);
    const view=parseView(params,planet);
    editor.close();
    scene.input=job.input;
    scene.open(planet,...view);
    current=job;
    for(const option of $("layer").options) option.hidden=option.disabled=!!layers[option.value].v2&&!planet.natural;
    $("start").hidden=true;
    $("world").hidden=false;
    $("new").hidden=false;
    $("editParams").hidden=false;
    $("applied").innerHTML=applied(job);
    $("number").placeholder="岛群编号 0 – "+(planet.count-1);
    $("number").value=scene.selection?.id??"";
    $("searchError").hidden=true;
    $("tip").hidden=true;
    scene.resize();
    update();
    remember();
    $("version").value=job.id;
    document.title=`种子 ${job.seed} · 自然世界生成器`;
    return true;
  } catch(e) {
    if(seq!==request) return;
    errorStatus("打开 "+title(job)+" 失败 · "+e.message,job.input);
    $("version").value=current?.id??"";
    if(!current) welcome();
    return false;
  }
}

function setLayer(key) {
  scene.setLayer(key);
  update(); remember();
}
function update() {
  syncIslands?.();
  const {layer,selection:s}=scene;
  for(const btn of $("tabs").children) btn.setAttribute("aria-pressed",btn.dataset.layer===layer.key);
  $("layer").value=layer.key;
  $("layerName").textContent=Object.hasOwn(shortcuts,layer.key)?"全部图层":layer.title;
  $("legend").innerHTML=legend(layer,scene.planet);
  $("title").textContent=s?.id!==undefined ? "岛群 #"+s.id : s ? "格点探针" : "行星概览";
  $("probe").innerHTML=details(scene);
  $("source").innerHTML=source(scene,current);
  if (s) {
    $("center").onclick=()=>focus(s);
    $("clear").onclick=()=>selectPoint(null);
  } else {
    $("check").onclick=report;
    if($("stormFocus")) $("stormFocus").onclick=()=>{
      const [lat,lon]=scene.planet.head.g_storm;
      selectPoint({lat,lon});
      focus({lat,lon});
    };
  }
  updateSettings();
}
function updateSettings() {
  const {layer,display,locked}=scene;
  for(const k of Object.keys(switches)) {
    $("opt-"+k).checked=display[k];
    $("opt-"+k).disabled=k in locked;
  }
  $("opacity").value=display.opacity*100;
  $("amount").textContent=$("opacity").value+"%";
  $("opacity").disabled=layer.key==="overview"||!!layer.group;
  const required=Object.keys(locked).filter(k=>locked[k]).map(k=>switches[k]);
  $("settingNote").textContent=(required.length?"此图层固定显示"+required.join("、")+"。":"")+
    ("clouds" in locked?"底图云纹已被图层遮住。":"")+
    (layer.step ? "等值线间隔 "+layer.step+" "+layer.unit+"。色阶之外用端点色。" :
    "等值线仅用于连续场。") + ($("opacity").disabled?"仅叠加场支持透明度。":"");
}

function selectPoint(point) {
  scene.flight?.turn();
  scene.pause(); scene.selection=point;
  $("tip").hidden=true;
  $("number").value=point?.id??"";
  $("searchError").hidden=true;
  scene.drawSoon(); update(); remember();
  $("inspect").scrollTop=0;
}
function focus({lat,lon}) {
  scene.moveTo({lat,lon,zoom:Math.max(scene.camera.zoom,3.5)});
}
$("search").onsubmit=e=>{
  e.preventDefault();
  const val=$("number").value.trim().replace(/^#/,""), id=Number(val);
  const {groups:g,count}=scene.planet;
  if(!/^[0-9]+$/.test(val) || id>=count) {
    $("searchError").textContent="请输入 0 至 "+(count-1)+" 的岛群编号";
    $("searchError").hidden=false;
    return;
  }
  const point={id,lat:g.lat[id],lon:g.lon[id]};
  scene.config.markers=true;
  selectPoint(point); focus(point);
};
$("copyView").onclick=async()=>{
  scene.pause(); remember();
  try {
    await navigator.clipboard.writeText(location.href);
    toast("已复制本机定位链接 · "+short(current.id));
  } catch {
    $("link").value=location.href;
    $("share").showModal(); $("link").select();
  }
};
$("spin").onclick=()=>{scene.spin();remember();};
$("resetView").onclick=()=>scene.moveTo(home());
$("plus").onclick=()=>scene.zoom(1.4);
$("less").onclick=()=>scene.zoom(1/1.4);
$("full").onclick=async()=>{
  try {
    if(document.fullscreenElement) await document.exitFullscreen();
    else await document.documentElement.requestFullscreen();
  } catch {toast("此浏览器未开放全屏，请在独立浏览器中打开");}
};
for(const [key,label] of Object.entries(shortcuts)) {
  const button=document.createElement("button");
  button.dataset.layer=key;
  button.title=layers[key].title;
  button.textContent=label;
  button.onclick=()=>setLayer(key);
  $("tabs").append(button);
}
for(const [label,items] of Object.entries(categories)) {
  const group=document.createElement("optgroup");
  group.label=label;
  for(const item of items) group.append(new Option(item.title,item.key));
  $("layer").append(group);
}
$("layer").onchange=e=>setLayer(e.target.value);
$("settingsButton").onclick=()=>{$("settings").hidden=!$("settings").hidden;};
$("closeSettings").onclick=()=>{$("settings").hidden=true;};
for(const [key,label] of Object.entries(switches)) {
  const item=document.createElement("label");
  const input=document.createElement("input");
  input.type="checkbox"; input.id="opt-"+key;
  input.onchange=()=>{
    scene.config[key]=input.checked;
    scene.drawSoon(); remember();
  };
  item.append(input,label);
  $("switches").append(item);
}
$("opacity").oninput=e=>{
  scene.config.opacity=Number(e.target.value)/100;
  updateSettings();
  scene.drawSoon(); remember();
};
document.addEventListener("keydown",e=>{
  if(e.key==="Escape") $("settings").hidden=true;
});
for(const b of document.querySelectorAll("[data-close]")) b.onclick=()=>b.closest("dialog").close();

function updateVersions() {
  const ready=jobs.filter(job=>job.status==="ready");
  $("versions").hidden=!ready.length;
  $("version").replaceChildren(...ready.map(job=>new Option(title(job),job.id)));
  $("version").value=current?.id??"";
}
async function refreshJobs() {
  jobs=(await api()).jobs;
  if(current) current=jobs.find(j=>j.id===current.id)??current;
  updateVersions();
  return jobs;
}
function welcome() {
  $("start").hidden=false;
  $("first").append($("draft"));
}
function busy(value) {
  $("run").disabled=value;
  $("new").disabled=value;
  if(!$("editor").hidden) editor.preview(editor.read());
}
function errorStatus(text,input) {
  $("job").hidden=false;
  $("job").classList.add("failed");
  $("stage").textContent=text;
  $("progress").hidden=true;
  $("retry").hidden=!input;
  $("retry").onclick=()=>start(input);
  $("dismiss").hidden=false;
}
$("dismiss").onclick=()=>{$("job").hidden=true;};
function showProgress(job) {
  $("job").hidden=false;
  $("job").classList.remove("failed");
  $("progress").hidden=false;
  $("dismiss").hidden=true;
  $("retry").hidden=true;
  $("progress").value=job.step;
  $("stage").textContent=`种子 ${job.seed} · ${job.stage} · ${duration(Math.max(0,Date.now()-job.started))}`;
}
async function follow(job) {
  busy(true);
  if(job.status==="running") {
    showProgress(job);
    pollTimer=setTimeout(async()=>{
      try {await follow(await api("/"+job.id));}
      catch {errorStatus("连接中断，正在重新查询任务"); pollTimer=setTimeout(()=>follow(job),1300);}
    },130);
    return;
  }
  const activate=pending===job.id;
  pending=null;
  busy(false);
  jobs=[job,...jobs.filter(item=>item.id!==job.id)];
  updateVersions();
  if(job.status==="failed") {
    errorStatus("种子 "+job.seed+" · "+job.stage+"失败 · "+job.error,job.input);
  } else {
    $("job").hidden=true;
    if(activate && !(await openVersion(job))) return;
    toast(title(job)+" 已保存 · "+duration(job.ms));
  }
}
async function start(input) {
  clearTimeout(pollTimer);
  busy(true);
  // 提交也有一次往返。用户在收到任务编号之前切版同样使本次自动打开失效。
  const revision=request;
  try {
    const job=await api("",input);
    pending=request===revision ? job.id : null;
    $("create").close();
    $("report").close();
    jobs.unshift(job);
    await follow(job);
  } catch(error) {
    busy(false);
    $("create").close();
    errorStatus(error.message,input);
  }
}
$("new").onclick=()=>{
  $("create").append($("draft"));
  $("create").showModal();
  $("seed").select();
};
$("generate").onsubmit=e=>{
  e.preventDefault();
  const value=$("seed").value.trim();
  if(!/^\d{1,10}$/.test(value) || Number(value)>4294967295) {
    $("hint").className="error";
    $("hint").textContent="请输入 0 至 4294967295 的整数种子";
    return;
  }
  $("hint").className="";
  start({seed:Number(value)});
};
$("version").onchange=e=>{
  pending=null;
  openVersion(jobs.find(j=>j.id===e.target.value));
};

async function report() {
  const body=$("reportBody");
  if(!$("report").open) $("report").showModal();
  try {
    await refreshJobs();
  } catch(error) {
    body.textContent=error.message;
    return;
  }
  body.replaceChildren();
  if(current) {
    const {checks:c}=current;
    body.innerHTML=`<h3>当前版本 · ${title(current)}</h3>
      <p class="passed">通过 · 读回 ${c.count} 群 × ${c.cols} 列，${c.plates} 个板块，${c.cells} 个格点。${c.grids} 张场表含两张按经度记录的带界表。</p>
      <p>检查版本、种子、尺寸、有限值、坐标、板块引用、年降水单位与四季份额。打开时复核原包及参数 SHA-256。</p>
      <p class="warning">${current.schema===1?"旧版只读 · 旧布局规则仍影响群心分布与局地气候。":"自然规则 v2 · 行星级只检查群心约束与毛集水单位。详细岸线与河湖须按群展开核验。"}</p>
      <p>未覆盖 · 真实云量、海面实温和独立雨影未导出。未完成全星岛体核验，不提供时间推演。</p>
      ${stageReport(current)}
      <details><summary>产物、参数和来源</summary><p>主仓 C++ · ${escapeText(current.rules)} · ${escapeText(c.source)}<br>任务目录相对于启动时的输出目录。</p>
      ${applied(current)}
      <code>${current.id}/<br>planet.bin · ${current.bytes} B<br>${current.sha256}<br>config.tsv<br>${current.configHash}<br>zhouzhu_gen<br>${current.binaryHash}</code></details>`;
  }
  const heading=document.createElement("h3");
  heading.textContent="任务记录 · "+jobs.length;
  body.append(heading);
  for (const job of jobs) {
    const article=document.createElement("article");
    const ready=job.status==="ready", failed=job.status==="failed";
    const status=ready?"已保存":failed?"失败":"进行中";
    article.innerHTML=`<b>${title(job)}</b><small>${stamp(job)} · ${status} · ${duration(job.ms??(Date.now()-job.started))}</small>
      <small class="error">${escapeText(job.error??"")}</small><small>${job.log.map(l=>escapeText(l.stage)+" "+l.ms+" ms").join(" → ")}</small>`;
    if((ready||(failed&&job.input)) && current?.id!==job.id) {
      const b=document.createElement("button");
      b.textContent=ready?"打开":"重试";
      b.disabled=failed && $("run").disabled;
      b.onclick=()=>{
        $("report").close();
        pending=null;
        if(ready) openVersion(job); else start(job.input);
      };
      article.prepend(b);
    }
    body.append(article);
  }
}
$("records").onclick=report;

async function init() {
  new ResizeObserver(()=>backdrop($("sky"))).observe($("sky"));
  try {
    const initial=new URLSearchParams(location.search);
    const service=await api();
    jobs=service.jobs;
    updateVersions();
    let restored;
    try { restored=localStorage.getItem(storage); } catch {}
    const params=new URLSearchParams(location.search || restored || "");
    const ready=jobs.filter(j=>j.status==="ready");
    const target=ready.find(j=>j.id===params.get("v"));
    if(target) await openVersion(target,params);
    else if(ready.length && !(location.search && params.has("v"))) await openVersion(ready[0]);
    else {
      welcome();
      if(params.has("v")) errorStatus("此输出目录没有所链接的版本，请从版本列表打开或手动生成");
    }
    const running=jobs.find(j=>j.status==="running");
    if(running) {
      if(!current) pending=running.id;
      follow(running);
    } else if(jobs[0]?.status==="failed") errorStatus("上次任务失败 · "+jobs[0].error,jobs[0].input);
    if(service.activity) {
      const {islands}=await import("./islands.mjs");
      const flight=service.atlas ? (await import("./flight.mjs")).flight : null;
      if(target && params.has("coverage"))initial.set("coverage",params.get("coverage"));
      syncIslands=islands({planet:scene,job:()=>current,initial,flight,selectPoint,review:service.review,start});
      if(scene.flight?.coverage())remember();
    }
  } catch(e) {
    welcome();
    errorStatus("未能读取本机任务 · "+e.message);
  }
}
init();
