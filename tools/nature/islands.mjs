import {Terrain,decode} from "./terrain.mjs";
import {lines} from "./probe.mjs";

const $=id=>document.getElementById(id);
const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms));
const mm=(n,d=1)=>Number(n).toFixed(d);
const names={bend:"河弯",join:"汇流口",lake:"湖盆",basin:"全湖与半岛",spill:"溢口",cave:"地下通路",rim:"岛缘河口"};
const mats=["空气","冲积层","风化壳","崩积层","石灰岩","泥灰岩","辉长岩","蛇纹岩","矿脉","浮石核心","洞腔","地下水体"];
const swatches=["0a1623","dbb36c","976a43","c4a795","d4d0bc","a98c6b","616b7d","437e70","e69b59","9987b6","131d2d","309ac7"];
const side=(title,value,unit)=>`<div><dt>${title}</dt><dd>${value}<span>${unit}</span></dd></div>`;
const nativeBody=(url,body)=>fetch(url,{method:"POST",headers:{"content-type":"application/json"},body:JSON.stringify(body)});
async function checked(response) {
  if(!response.ok) throw Error((await response.json()).error);
  return response;
}
const button=(label,click)=>{
  const b=document.createElement("button");
  b.textContent=label;
  b.onclick=click;
  return b;
};

function crossSection(buffer) {
  const bytes=new Uint8Array(buffer),split=bytes.indexOf(10);
  const decoder=new TextDecoder();
  const size=Number(decoder.decode(bytes.subarray(0,split)));
  const start=split+1+size;
  const data=JSON.parse(decoder.decode(bytes.subarray(split+1,start)));
  const {nx,ny,low,high,span,x}=data;
  const mat=bytes.subarray(start);
  if(nx*ny!==mat.length) throw Error("剖面截断");
  const canvas=$("sectionImage");
  canvas.width=nx;canvas.height=ny;
  const ctx=canvas.getContext("2d");
  const image=ctx.createImageData(nx,ny);
  const palette=swatches.map(s=>[0,2,4].map(i=>parseInt(s.slice(i,i+2),16)));
  for(let i=0;i<mat.length;i++) {
    const c=palette[mat[i]];
    const top=mat[i-nx]!==mat[i] ? .74:1;
    for(let j=0;j<3;j++) image.data[i*4+j]=c[j]*top;
    image.data[i*4+3]=255;
  }
  ctx.putImageData(image,0,0);
  ctx.beginPath();
  for(let i=0;i<nx;i++) {
    const h=data.table[i];
    if(data.ground[i]>data.bottom[i] && h>data.bottom[i] && h<=data.ground[i])
      ctx.lineTo(i,(high-h)/(high-low)*ny);
    else ctx.moveTo(i+1,(high-data.table[i+1])/(high-low)*ny);
  }
  ctx.strokeStyle="#72e2f4";ctx.lineWidth=2;ctx.setLineDash([7,4]);ctx.stroke();
  const height=mm(high-low,0);
  $("sliceValue").textContent="宽 "+mm(span,0)+" m · 高 "+height+" m";
  canvas.onpointermove=e=>{
    const i=Math.min(nx-1,Math.floor(e.offsetX/canvas.clientWidth*nx));
    const j=Math.min(ny-1,Math.floor(e.offsetY/canvas.clientHeight*ny));
    $("sliceValue").textContent=`${mats[mat[j*nx+i]]} · X ${mm(x+(i/(nx-1)-.5)*span)} · 高程 ${mm(high-j/(ny-1)*(high-low))} m`;
  };
  $("sectionKey").innerHTML=Array.from(new Set(mat)).sort((a,b)=>a-b).filter(i=>i>0)
    .map(i=>`<span><i style="background:#${swatches[i]}"></i>${mats[i]}</span>`).join("")+"<span>青虚线 · 潜水面</span>";
  $("slice").hidden=false;
}

export function islands({planet,job,initial}) {
  let terrain,info,ready,active,place,spots=[],selected,epoch=0,timer,backLink="",flash,remember;
  let groupPose,wholePose,probeSeq=0,marker,showMarks=true;
  const viewer=$("islands");
  function flashMessage(text) {
    clearTimeout(flash);
    $("islandToast").hidden=false;
    $("islandToast").textContent=text;
    flash=setTimeout(()=>$("islandToast").hidden=true,2850);
  }
  function address() {
    return "/api/groups/"+info.id+"/"+info.node;
  }
  let inspection=0;
  async function sync() {
    const ticket=++inspection;
    const b=$("groupOpen");
    const scope=document.querySelector(".scope");
    scope.innerHTML="<i></i>行星以群心标记表示，详细岛体按群生成";
    b.hidden=job()?.schema!==2 || planet.selection?.id===undefined;
    if(b.hidden) return;
    const id=planet.selection.id;
    b.textContent="生成并进入岛群 #"+id+"  →";
    try {
      const state=await (await checked(await fetch("/api/groups/"+job().id+"/"+id))).json();
      if(inspection!==ticket)return;
      if(state.ready) {
        scope.innerHTML="<i></i>已生成 "+state.ready.count+" 个连续岛体 · 行星仅显示群心";
        b.textContent="进入已生成岛群 #"+id+"  →";
      } else if(state.task?.state==="running") b.textContent="查看群 #"+id+" 生成进度";
      else if(state.task?.state==="failed") b.textContent="重试生成群 #"+id;
    } catch(e) { if(inspection===ticket) b.textContent="检查岛群 #"+id+"  →"; }
  }
  function url() {
    const params=info.sample ? new URLSearchParams({sample:"p1"}) : new URL(backLink).searchParams;
    if(!info.sample) { params.set("v",info.id); params.set("group",info.node); }
    params.set("view",active.mode==="overview"?"group":"island");
    params.set("island",selected);
    if(place) {
      params.set("spot",place.key);
      if(place.key!=="basin" && !(info.sample&&active.island===1&&ready.cameras.some(c=>c.key===place.key)))
        params.set("at",[place.x,place.z,place.span].join(","));
    }
    const c=terrain.camera;
    params.set("eye",[...c.target,c.span,c.pitch,c.yaw].map(v=>Number(v.toFixed(4))).join(","));
    if(!$("slice").hidden) params.set("section","1");
    if(!terrain.water) params.set("dry","1");
    if(terrain.geology) params.set("rock","1");
    return location.origin+"/?"+params;
  }
  function pose() {
    return terrain?.camera&&structuredClone(terrain.camera);
  }
  function cameraParams(query) {
    const parts=(query.get("eye")??"").split(",").map(Number);
    if(parts.length!==6 || !parts.every(v=>Number.isFinite(v)&&Math.abs(v)<1e6) ||
      parts[3]<1 || parts[4]<-80 || parts[4]>90) return null;
    return {target:parts.slice(0,3),span:parts[3],pitch:parts[4],yaw:parts[5]};
  }
  function frame(c) {
    if(!active || viewer.hidden || !$("loadingBody").hidden)return;
    const title=place?.name??(active.mode==="overview"?"岛群全景":"整岛地形");
    $("caption").innerHTML=`<b>${title}</b>视野高 ${c.span>1500?mm(c.span/1000,2)+" km":mm(c.span,0)+" m"} · ${active.mode==="overview"?"同源轮廓":"第 85 日 07:30"}`;
    $("terrainMark").hidden=!showMarks||!marker;
    if(marker&&showMarks) {
      const [x,y]=terrain.project(...marker.xyz);
      $("terrainMark").hidden=x<0||y<0||x>terrain.canvas.clientWidth||y>terrain.canvas.clientHeight;
      $("terrainMark").style.left=x+"px";
      $("terrainMark").style.top=y+"px";
      $("terrainMark").textContent=marker.label;
    }
    clearTimeout(remember);
    remember=setTimeout(()=>{if(active&&!viewer.hidden)history.replaceState(null,"",url());},85);
  }
  $("marks").onclick=()=>{
    showMarks=!showMarks;
    $("marks").setAttribute("aria-pressed",showMarks);
    terrain?.schedule();
  };
  function end() {
    epoch++;probeSeq++;
    clearInterval(timer);clearTimeout(remember);
    terrain?.release();
    active=null;
    viewer.hidden=true;
    document.body.style.overflow="";
    history.replaceState(null,"",job()?backLink:"/");
    sync();
    planet.drawSoon();
  }
  $("leaveIsland").onclick=end;
  $("copyIsland").onclick=async()=>{
    if(!active)return;
    const link=url();
    try {await navigator.clipboard.writeText(link);flashMessage("已复制当前镜头与版本链接");}
    catch {$("link").value=link;$("share").showModal();$("link").select();}
  };
  const status=async()=> (await checked(await fetch(address()))).json();
  async function binary(body) {
    return (await checked(await nativeBody(address()+"/view",body))).arrayBuffer();
  }
  function busy(text) {
    clearTimeout(remember);
    $("loadingBody").hidden=false;
    $("bodyRetry").hidden=true;
    $("bodyStage").textContent=text;
    $("copyIsland").disabled=true;
    const start=Date.now();
    clearInterval(timer);
    const seq=epoch;
    let ticks=0;
    const update=()=>{
      $("bodyElapsed").textContent=mm((Date.now()-start)/1000)+" 秒 · 请稍候";
      if(++ticks%4===0 && !$("islandInfo").hidden)
        fetch("/api/jobs").then(r=>r.json()).then(data=>{
          const task=data.activity?.find(t=>t.id===info.id&&t.node===info.node&&t.island!==undefined);
          if(task && seq===epoch) $("bodyStage").textContent=task.stage;
        }).catch(()=>{});
    };
    update();timer=setInterval(update,250);
  }
  function error(e,retry) {
    clearInterval(timer);
    $("loadingBody").hidden=false;
    $("bodyStage").textContent="暂时无法打开";
    $("bodyElapsed").textContent=e.message;
    $("bodyRetry").textContent="重试";
    $("bodyRetry").hidden=false;
    $("bodyRetry").onclick=retry;
  }

  function trail(id) {
    const bar=$("trail");
    bar.replaceChildren();
    const suffix=info.sample?"P1 固定样本":`种子 ${job().seed} · ${info.id.slice(0,8)}`;
    bar.append(suffix," / ", button("群 #"+info.node,()=>display("overview",id,null,groupPose)));
    if(active.mode!=="overview") {
      bar.append(" / ",button("岛 #"+id,()=>display("whole",id,null,wholePose)));
      if(place) bar.append(" / ",place.name);
    }
  }
  function islandInfo(record) {
    const group=active.mode==="overview";
    selected=record.id;
    $("islandSelect").value=record.id;
    terrain.selected=group?selected:-1;
    marker=null;
    $("zoomIsland").hidden=!group;
    if(group) {
      const {west,east,north,south}=record.bounds;
      marker={label:"#"+selected,xyz:[(west+east)*.5,record.rim,(north+south)*.5]};
      $("zoomIsland").onclick=()=>{
        const span=Math.max(east-west,south-north)*1.35;
        terrain.camera={...terrain.camera,target:marker.xyz.slice(),span:span/Math.min(1,terrain.canvas.clientWidth/terrain.canvas.clientHeight)};
        terrain.shadowDirty=true;terrain.schedule();
      };
    }
    if(group) terrain.schedule();
    $("seeIsland").textContent=group?"进入单岛":"整岛";
    $("bodyTitle").textContent=group?"第 "+info.node+" 群 · "+ready.count+" 岛":"岛屿 #"+record.id;
    $("bodyMetrics").innerHTML='<dl class="metrics">'+side("供水陆地面积",mm(record.area,2),"km²")+
      side("岛缘高程",mm(record.rim,0),"m")+side("河段",record.rivers,"段")+side("湖盆",record.lakes,"座")+'</dl>';
    $("showSection").hidden=group;
    $("openWindow").hidden=true;
    $("readings").innerHTML="";
    const audit=ready.analysis;
    const metric=audit?.islands[record.id];
    $("bodyNotes").innerHTML=`<h3>${group?"同源远景":"静态天然水情"}</h3>
      <p>${group?"本岛抽样间距 "+mm(record.step,0)+" m。只画可分辨的同源湿面，查看细河与湖岸请进入单岛。":"地面和湿面来自同一岛体。点选地面查水深和高程，切换地下剖面看岩层。"}</p>
      <p>拖动旋转，右键或按住 Shift 拖动平移，滚轮或双指缩放。</p>
      ${lines({"河道断面":record.stations.toLocaleString(),"地下腔体":record.caves,"参考河口出流":mm(record.outflow,4)+" m³/s","相对岛龄":mm(record.age,3)})}
      <small>水情时刻为第 85 日 07:30。参考开局，不含动态推演。</small>
      <small>表层颜色用于辨形，点击地面读取实际材料。近景仅显示本次取样的局部范围。</small>
      <details><summary>数据与校验</summary>
      <p>供水陆地面积来自 ZHY1 的陆地集水格，扣除湖面格。整岛轮廓格面积另含湖盆。地表着色辅助辨形，探针读取连续场原值。</p>
      <p>${info.sample?"P1 独立样本 · 39 份岛体及配套供水清单已核对":"本版全星 "+audit.allCenters+" 群参与邻域计算，含 "+audit.exclusions+" 个禁区。布局指纹 "+audit.layout}</p>
      <p>ZIB1 v5 · ZHY1 · ZWW2</p><code>地形 ${record.terrain}<br>供水 ${record.hydro}</code>
      <p>${metric?"原生网格与最终投影共有 "+metric.shared+" 格，仅原生 "+metric.nativeOnly+" 格，仅最终 "+metric.finalOnly+" 格。共有格高程平均绝对差 "+mm(metric.meanHeightDelta??0,2)+" m。":""}</p>
      <small>${audit?"布局 "+mm(audit.layoutSeconds,2)+" 秒 · 原生地形含布局 "+mm(audit.nativeSeconds,2)+" 秒 · 整群成形与核查 "+mm(audit.totalSeconds,2)+" 秒":"冻结样本只读。"} 提取和保存合计 ${mm(ready.ms/1000,2)} 秒。</small>
      </details>`;
    $("seeIsland").onclick=()=>display("whole",record.id);
    const targets=$("locations");
    targets.replaceChildren();
    const pinned=info.sample&&record.id===1?ready.cameras:[];
    spots=[...pinned,...record.spots.map(s=>({...s,name:names[s.kind],key:s.kind==="bend"&&pinned.length?"bend2":s.kind,pitch:48,yaw:-20}))];
    for(const s of spots) {
      const b=button(s.name,()=>display(s.key==="basin"?"whole":"window",record.id,s));
      b.setAttribute("aria-pressed",place?.key===s.key);
      targets.append(b);
    }
    if(!group) trail(record.id);
  }
  function showReading(p,center=false) {
    marker={xyz:[p.x,p.stage??p.y,p.z],label:""};
    terrain.schedule();
    $("readings").innerHTML=`<h3>连续场探针 · ${center?"初始镜头中心":"点选位置"}</h3><small>X ${mm(p.x)} · Z ${mm(p.z)} m</small>`+lines({
      "床面高程":mm(p.y,2)+" m","本点水深":p.depth>0?mm(p.depth,3)+" m":"干地",
      "水面高程":p.stage==null?"—":mm(p.stage,2)+" m","地表材料":mats[p.material],
      "覆土厚度":mm(p.soil,2)+" m","岛底高程":mm(p.bottom,2)+" m"});
    $("openWindow").hidden=!p.land;
    $("openWindow").onclick=()=>display("window",selected,{key:"spot",name:"自选近景",x:p.x,z:p.z,span:300,pitch:45,yaw:terrain.camera.yaw});
  }
  async function pick(p) {
    if(!active)return;
    if(active.mode==="overview") {
      const rec=active.meta.islands[p.id];
      if(rec) islandInfo(rec);
      return;
    }
    const seq=++probeSeq;
    try {
      const reading=await (await checked(await nativeBody(address()+"/view",{mode:"point",x:p.x,z:p.z,span:0,island:selected}))).json();
      if(seq===probeSeq) showReading(reading);
    } catch(e) { flashMessage(e.message); }
  }
  function controls() {
    $("showWater").setAttribute("aria-pressed",terrain.water);
    $("showRock").setAttribute("aria-pressed",terrain.geology);
    $("showSection").setAttribute("aria-pressed",!$("slice").hidden);
    terrain.schedule();
  }
  async function section() {
    if(!active || active.mode==="overview") return;
    if(!$("slice").hidden) { $("slice").hidden=true; controls();return; }
    const seq=epoch;
    const [x,,z]=terrain.camera.target;
    $("showSection").disabled=true;
    try {
      const data=await binary({mode:"section",island:selected,x,z,span:place?.span??terrain.size*1.08});
      if(seq!==epoch)return;
      crossSection(data);
      controls();
      if(innerWidth<=900)$("slice").scrollIntoView({block:"center"});
    } catch(e) { flashMessage(e.message); }
    finally {$("showSection").disabled=false;}
  }
  $("showWater").onclick=()=>{terrain.water=!terrain.water;controls();};
  $("showRock").onclick=()=>{terrain.geology=!terrain.geology;controls();};
  $("showSection").onclick=section;
  $("terrainPlus").onclick=()=>terrain?.meta&&terrain.zoom(.7);
  $("terrainMinus").onclick=()=>terrain?.meta&&terrain.zoom(1.4);
  $("terrainReset").onclick=()=>{if(terrain?.meta){terrain.camera=structuredClone(terrain.home);terrain.shadowDirty=true;terrain.schedule();}};
  async function display(mode,id,spot=null,restore=null,query=null) {
    const seq=++epoch;
    probeSeq++;
    try {
      if(!Number.isInteger(id)||id<0||id>=ready.count) throw Error("岛号超出本群范围");
      if(active?.mode==="overview") groupPose=pose();
      if(active?.mode==="whole") wholePose=pose();
      if(id!==selected && active?.mode!=="overview") wholePose=null;
      busy(mode==="whole"?"提取整岛、岛底与河湖湿面":mode==="overview"?"读取群级地形":"提取贴河网格与真实岸线");
      $("slice").hidden=true;
      $("locations").replaceChildren();
      viewer.scrollTop=0;
      const args={mode,island:id};
      if(mode==="window") Object.assign(args,{x:spot.x,z:spot.z,span:spot.span});
      const data=await binary(args);
      if(seq!==epoch)return;
      const mesh=decode(data);
      if(!terrain)terrain=new Terrain($("relief"),{frame,pick});
      terrain.water=!query?.has("dry");
      terrain.geology=!!query?.has("rock");
      terrain.install(mesh,spot?{view:spot.span,pitch:spot.pitch,yaw:spot.yaw}:null);
      if(spot?.key==="basin") {
        const lake=mesh.meta.spots.find(s=>s.kind==="basin");
        if(!lake)throw Error("本岛没有可核验的大湖视角");
        spot={...lake,name:names.basin,key:"basin"};
        terrain.home={target:[lake.x,lake.level,lake.z],span:lake.span/Math.min(1,terrain.canvas.clientWidth/terrain.canvas.clientHeight),yaw:5,pitch:60};
        terrain.camera=structuredClone(terrain.home);
      }
      if(restore) terrain.camera=restore;
      active={mode,island:id,meta:mesh.meta};place=spot;
      const rec=mode==="overview"?mesh.meta.islands[id]:mesh.meta;
      $("islandSelect").replaceChildren(...Array.from({length:ready.count},(_,i)=>new Option("岛 #"+i,i)));
      $("islandSelect").onchange=()=>{
        const n=Number($("islandSelect").value);
        if(active.mode==="overview") islandInfo(active.meta.islands[n]);
        else display("whole",n);
      };
      $("bodySource").textContent=info.sample?"冻结样本 · P1":"自然世界 v2 · "+info.id.slice(0,8);
      trail(id);islandInfo(rec);
      if(mesh.meta.probe)showReading(mesh.meta.probe,true);
      clearInterval(timer);$("loadingBody").hidden=true;$("copyIsland").disabled=false;
      controls();
      if(query?.has("section")||spot?.key==="cave") await section();
    } catch(e) {if(seq===epoch)error(e,()=>display(mode,id,spot,restore,query));}
  }

  async function enter(params,explicit=false) {
    const seq=++epoch;
    planet.pause();
    if(viewer.hidden) backLink=location.href;
    viewer.hidden=false;
    document.body.style.overflow="hidden";
    const sample=params.get("sample")==="p1";
    info=sample?{sample:true,id:"p1",node:6068}:{id:params.get("v"),node:Number(params.get("group"))};
    groupPose=wholePose=null;
    $("trail").textContent=sample?"独立样本 · P1":"岛群 #"+info.node;
    $("locations").replaceChildren();
    $("islandInfo").hidden=true;
    $("slice").hidden=true;
    $("caption").textContent="";
    busy("核对岛群与来源版本");
    try {
      if(!sample && (!job() || job().id!==info.id || job().schema!==2)) throw Error("此链接需要原始 v2 版本");
      let state=await status();
      if(!state.ready && state.task?.state!=="running") {
        if(!explicit&&!sample) {
          clearInterval(timer);
          $("bodyStage").textContent="本版尚未展开此群";
          $("bodyElapsed").textContent="手动生成本群全部岛体。不会改动原始星球。";
          $("bodyRetry").textContent="生成并进入岛群";
          $("bodyRetry").hidden=false;
          $("bodyRetry").onclick=()=>enter(params,true);
          return;
        }
        state=await (await checked(await nativeBody(address(),{}))).json();
      }
      while(!state.ready) {
        if(seq!==epoch)return;
        if(state.task?.state!=="running") throw Error(state.task?.error??"岛群未完成");
        $("bodyStage").textContent=state.task.stage;
        await wait(600);
        if(seq!==epoch)return;
        state=await status();
      }
      if(seq!==epoch)return;
      ready=state.ready;
      $("islandInfo").hidden=false;
      const mode=params.get("view")==="group"?"overview":params.get("spot")==="basin"?"whole":params.has("spot")||params.has("at")?"window":"whole";
      const id=Number(params.get("island")??(sample?1:0));
      const key=params.get("spot");
      let target=key==="basin"?{key}:null;
      if(mode==="window") {
        target=sample&&id===1?ready.cameras.find(c=>c.key===key):null;
        if(params.has("at")) {
          const [x,z,span]=params.get("at").split(",").map(Number);
          target={key:key??"spot",name:names[key]??"自选近景",x,z,span,pitch:48,yaw:-20};
        }
        if(!target && Object.hasOwn(names,key)) {
          const group=decode(await binary({mode:"overview"})).meta;
          if(seq!==epoch)return;
          const spot=group.islands[id]?.spots.find(s=>s.kind===key);
          if(spot)target={...spot,key,name:names[key],pitch:48,yaw:-20};
        }
        if(!target) throw Error("该版本缺少指定观察点");
      }
      await display(mode,id,target,cameraParams(params),params);
    } catch(e) { if(seq===epoch)error(e,()=>enter(params,true)); }
  }
  $("sampleOpen").hidden=false;
  $("sampleOpen").onclick=()=>$("sampleLibrary").showModal();
  for(const [key,name] of [["bend","主河长弯"],["pool","深潭"],["bay","湖岸与半岛"],["basin","全湖与半岛"],["cliff","硬棱岩壁"],["inlet","入湖口"],["whole","整岛"],["group","全群"]]) {
    $("samplePoints").append(button(name,()=>{
      $("sampleLibrary").close();
      const params=new URLSearchParams({sample:"p1",island:1});
      if(key==="group")params.set("view","group");
      else if(key!=="whole")params.set("spot",key);
      enter(params,true);
    }));
  }
  $("groupOpen").onclick=()=>enter(new URLSearchParams({v:job().id,group:planet.selection.id,view:"group"}),true);
  sync();
  if(initial.has("sample")||initial.has("view")) enter(initial);
  return sync;
}
