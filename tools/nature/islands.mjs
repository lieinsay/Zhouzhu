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

export function islands({planet,job,initial,flight,selectPoint,review,start}) {
  let terrain,info,ready,active,place,spots=[],selected,epoch=0,timer,backLink="",flash,remember;
  let groupPose,wholePose,probeSeq=0,marker,showMarks=true;
  const viewer=$("islands");
  let transfer=null,worldSpan=0,islandSpan=0,overview=null,interior=null;
  const atlas=flight?.({planet,job,initial,selectPoint,review,start,toast:flashMessage,groupStatus,
    open(node,approach,island,direct){
      const q=new URLSearchParams({v:job().id,group:node,view:island==null?"group":"island"});
      if(island!=null)q.set("island",island);
      enter(direct??q,true,approach);
    }});
  planet.flight=atlas;
  function stopTransfer() {
    transfer=null;
    $("flightBanner").hidden=true;
  }
  function flightStatus(text) {
    $("flightBanner").textContent=text;
    $("flightBanner").hidden=false;
  }
  // 在旧画布上等待。继续拉近的距离有上限，退回、平移或转动会撤回这次进入意图。
  function zoomLevel(factor,hit,c) {
    if(!atlas||!active||info.sample||!$("loadingBody").hidden)return;
    const group=active.mode==="overview";
    if(factor>1) {
      stopTransfer();
      if(group && worldSpan && c.span>=worldSpan*1.08)end();
      else if(!group && islandSpan && c.span>=islandSpan*1.25) {
        const camera=pose();
        islandSpan=0;
        display("overview",selected,null,camera);
      }
      return;
    }
    if(!group)return;
    const island=hit && active.meta.islands[hit.id];
    if(!island) { stopTransfer();return; }
    const {west,east,north,south}=island.bounds;
    const enterAt=Math.max(700,Math.min(east-west,south-north)*.85);
    if(c.span>enterAt)return;
    c.span=Math.max(c.span,Math.min(enterAt,Math.max(400,island.step*8)));
    if(transfer?.id===hit.id)return;
    const token=transfer={id:hit.id};
    flightStatus("正在展开岛 #"+hit.id+" · 可转向或拉远");
    view({mode:"whole",island:hit.id},()=>transfer===token).then(async r=>{
      const buf=await r.arrayBuffer();
      if(transfer!==token)return;
      const mesh=decode(buf);
      if(mesh.meta.id!==hit.id || mesh.meta.terrain!==island.terrain)throw Error("单岛与当前岛群身份不同");
      islandSpan=enterAt;
      display("whole",hit.id,null,pose(),null,mesh);
    }).catch(e=>{
      if(transfer===token) {
        stopTransfer();
        flashMessage("岛 #"+hit.id+" 展开失败 · "+e.message);
      }
    });
  }
  function staticLayer() {
    terrain.metric=Number($("terrainLayer").value);
    const labels=["","0 – 3,000 m · 浮层零点","0 – 90° · 三角面坡度","0 – 3 m · 采样覆土",
      "0 – 5 m · 灰色为干地","0 – 4,000 mm/年 · 岛均值","0 新岛 – 1 老岛"];
    $("terrainLegend").textContent=labels[terrain.metric];
    if(terrain.metric===4)terrain.water=true;
    if(terrain.metric)terrain.geology=false;
    controls();
  }
  $("terrainLayer").onchange=staticLayer;
  const kinds=["地下通路","矿脉","骨架空腔"],colors=["#79e2fd","#ffac65","#d2abff"];
  function insidePaths() {
    const canvas=$("underground");
    if(!interior||canvas.hidden)return;
    const scale=Math.min(2,devicePixelRatio);
    canvas.width=Math.round(canvas.clientWidth*scale);
    canvas.height=Math.round(canvas.clientHeight*scale);
    const ctx=canvas.getContext("2d");
    ctx.scale(scale,scale);
    for(const {points,kind} of interior) {
      ctx.beginPath();
      for(const xyz of points)ctx.lineTo(...terrain.project(...xyz));
      ctx.strokeStyle="#09141ce0";ctx.lineWidth=4;ctx.stroke();
      ctx.strokeStyle=colors[kind];ctx.lineWidth=2;ctx.stroke();
    }
  }
  async function toggleInside() {
    const button=$("seeInside"),canvas=$("underground");
    if(!canvas.hidden) {
      canvas.hidden=$("insideKey").hidden=true;button.setAttribute("aria-pressed",false);terrain.schedule();return;
    }
    const seq=epoch;
    button.disabled=true;
    try {
      const result=await (await view({mode:"interior",island:selected})).json();
      if(seq!==epoch)return;
      interior=result.paths;
      $("insideKey").textContent=interior.length?"透视中心线 · 青色通路 · 橙色矿脉 · 紫色骨架空腔":"本岛没有已登记的地下路径";
      canvas.hidden=$("insideKey").hidden=false;
      button.setAttribute("aria-pressed",true);terrain.schedule();
    } catch(e) { if(seq===epoch)flashMessage(e.message); }
    finally { if(seq===epoch)button.disabled=false; }
  }
  $("seeInside").onclick=toggleInside;
  let lock=null,wanted=null,delayDetail,requesting=false;
  const sideLength=()=>Number($("detailSize").value);
  const lengthText=m=>m>=1000?m/1000+" km":m+" m";
  function scaleBar(camera) {
    const px=terrain.canvas.clientHeight/camera.span;
    if(!px)return;
    const distance=110/px, unit=10**Math.floor(Math.log10(distance));
    const meters=unit*(distance>=5*unit?5:distance>=2*unit?2:1);
    $("mapScale").style.width=meters*px+"px";
    $("mapScale").textContent=lengthText(meters);
  }
  function detailStatus(state,text) {
    $("detailStatus").dataset.state=state;
    $("detailStatus").textContent=text;
    $("detailRetry").hidden=state!=="error";
  }
  function cancelDetail() {
    clearTimeout(delayDetail);
    wanted=null;
  }
  function detailButtons() {
    $("detailLock").setAttribute("aria-pressed",!!lock);
    $("detailLock").textContent=lock?"解除锁定":"锁定区域";
    $("detailOutline").setAttribute("aria-pressed",!!terrain.outline);
  }
  // 最多一个提取任务，旧响应不能覆盖新位置或新岛。
  async function requestDetail() {
    const next=wanted;
    if(!next || requesting)return;
    requesting=true;
    try {
      const {x,z,span}=next;
      const response=await view({mode:"window",island:selected,x,z,span},()=>wanted===next);
      const mesh=decode(await response.arrayBuffer());
      if(wanted!==next)return;
      terrain.setDetail(mesh,next);
      detailStatus("ready",detailLabel(next));
    } catch(e) {
      if(wanted===next)detailStatus("error","精细区未更新 · "+e.message);
    } finally {
      requesting=false;
      if(wanted && wanted!==next) {
        clearTimeout(delayDetail);
        delayDetail=setTimeout(requestDetail,160);
      }
    }
  }
  function detailLabel({span}) {
    return (lock?"位置已锁定":"跟随镜头")+" · 边长 "+lengthText(2*span);
  }
  function follow(c) {
    if(active.mode==="overview")return;
    const span=sideLength()/2;
    const x=lock?.x??c.target[0],z=lock?.z??c.target[2];
    const {x0,x1,z0,z1}=terrain.bounds;
    if(!lock && c.span>Math.max(2000,span*4)) {
      cancelDetail();
      if(terrain.detail)terrain.setDetail(null);
      detailStatus("far","跟随镜头 · 拉近自动加载精细地形");
      return;
    }
    if(x<x0||x>x1||z<z0||z>z1) {
      cancelDetail();
      detailStatus("outside","中心位于岛外 · 平移回岛面继续查看");
      return;
    }
    const matches=d=>d && d.span===span &&
      Math.max(Math.abs(x-d.x),Math.abs(z-d.z))<=(lock ? .001 : span*.26);
    if(matches(terrain.detail)) {
      cancelDetail();
      detailStatus("ready",detailLabel(terrain.detail));
      return;
    }
    if(matches(wanted))return;
    cancelDetail();
    wanted={x:Number(x.toFixed(4)),z:Number(z.toFixed(4)),span};
    detailStatus("loading","正在加载 "+lengthText(2*span)+" 精细区…");
    delayDetail=setTimeout(requestDetail,220);
  }
  $("detailSize").onchange=()=>{ cancelDetail();terrain.schedule(); };
  $("detailOutline").onclick=()=>{
    terrain.outline=!terrain.outline;
    detailButtons();terrain.schedule();
  };
  $("detailRetry").onclick=()=>{ cancelDetail();terrain.schedule(); };
  $("detailLock").onclick=()=>{
    const [x,,z]=terrain.camera.target;
    const region=wanted??terrain.detail??{x,z};
    lock=lock ? null : {x:Number(region.x.toFixed(4)),z:Number(region.z.toFixed(4))};
    detailButtons();terrain.schedule();
  };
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
  function groupStatus(row) {
    const id=planet.selection?.id;
    if(id===undefined||row?.node!==id||$("groupOpen").hidden)return;
    ++inspection;
    const label={ready:"进入已生成岛群",running:"生成中，完成后进入",queued:"优先进入",failed:"重试生成群",outline:"展开已存轮廓"};
    $("groupOpen").textContent=label[row.state]+" #"+id+" →";
    const note=row.preview?"已显示平面岸线，完整地形生成中":row.state==="ready"?
      "已生成 "+row.count+" 个连续岛体 · 拉近查看真实轮廓":row.state==="failed"?"生成失败，可重试":"对准群心拉近可展开岛群";
    const scope=document.querySelector(".scope");
    scope.replaceChildren(document.createElement("i"),note);
  }
  async function sync() {
    atlas?.sync();
    const ticket=++inspection;
    const b=$("groupOpen");
    const scope=document.querySelector(".scope");
    scope.innerHTML=atlas?"<i></i>对准群心拉近可展开岛群":"<i></i>行星以群心标记表示，详细岛体按群生成";
    b.hidden=job()?.schema!==2 || planet.selection?.id===undefined;
    if(b.hidden) return;
    const id=planet.selection.id;
    b.textContent="生成并进入岛群 #"+id+"  →";
    try {
      const state=await (await checked(await fetch("/api/groups/"+job().id+"/"+id))).json();
      if(inspection!==ticket)return;
      if(state.ready) {
        scope.innerHTML="<i></i>已生成 "+state.ready.count+" 个连续岛体"+(atlas?" · 拉近查看真实轮廓":" · 行星仅显示群心");
        b.textContent="进入已生成岛群 #"+id+"  →";
      } else if(state.task?.state==="running") b.textContent="查看群 #"+id+" 生成进度";
      else if(state.task?.state==="failed") b.textContent="重试生成群 #"+id;
    } catch(e) { if(inspection===ticket) b.textContent="检查岛群 #"+id+"  →"; }
  }
  function url() {
    const params=info.sample ? new URLSearchParams({sample:"p1"}) : new URL(backLink).searchParams;
    for(const key of ["detail","lock","outline","spot","at","section","dry","rock","metric","inside","flight","returnSpan"])params.delete(key);
    if(terrain.metric)params.set("metric",terrain.metric);
    if(!$("underground").hidden)params.set("inside",1);
    if(worldSpan)params.set("flight",worldSpan.toFixed(2));
    if(islandSpan)params.set("returnSpan",islandSpan.toFixed(2));
    if(!info.sample) { params.set("v",info.id); params.set("group",info.node); }
    params.set("view",active.mode==="overview"?"group":"island");
    params.set("island",selected);
    if(active.mode!=="overview") {
      params.set("detail",sideLength());
      if(lock)params.set("lock",[lock.x,lock.z].join(","));
      if(terrain.outline)params.set("outline","1");
    }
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
      parts[3]<1 || parts[4]<-90 || parts[4]>90) return null;
    return {target:parts.slice(0,3),span:parts[3],pitch:parts[4],yaw:parts[5]};
  }
  function frame(c) {
    if(!active || viewer.hidden || !$("loadingBody").hidden)return;
    scaleBar(c);follow(c);insidePaths();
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
    stopTransfer();
    overview=null;interior=null;
    atlas?.turn();atlas?.refresh();
    expand(false);
    cancelDetail();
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
  async function view(body,valid=()=>true) {
    const seq=epoch,endpoint=address()+"/view";
    // 页面离开后原生任务可能仍在收尾。两条提取通道都占用时先等，过期请求不再提交。
    while(seq===epoch && valid()) {
      const jobs=await (await checked(await fetch("/api/jobs"))).json();
      if(seq!==epoch || !valid())break;
      if(jobs.activity.filter(t=>t.island!==undefined).length<2) {
        const response=await nativeBody(endpoint,body);
        if(response.ok)return response;
        const message=(await response.json()).error;
        if(message!=="正在提取其他视图，请稍候重试")throw Error(message);
      }
      await wait(300);
    }
    throw Error("观察位置已切换");
  }
  async function binary(body) {
    return (await view(body)).arrayBuffer();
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
    stopTransfer();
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
    $("detailTools").hidden=group;
    $("staticLayers").hidden=!atlas;
    $("seeInside").hidden=group;
    $("freezeIsland").hidden=group||info.sample;
    detailButtons();
    $("openWindow").hidden=true;
    $("readings").innerHTML="";
    const audit=ready.analysis;
    const metric=audit?.islands[record.id];
    $("bodyNotes").innerHTML=`<h3>${group?"同源远景":"静态天然水情"}</h3>
      <p>${group?"本岛抽样间距 "+mm(record.step,0)+" m。只画可分辨的同源湿面，查看细河与湖岸请进入单岛。":"地面和湿面来自同一岛体。点选地面查水深和高程，切换地下剖面看岩层。"}</p>
      <p>左键旋转，中键、右键或 Shift + 左键平移。滚轮缩放，双击聚焦。触屏单指旋转，双指平移或捏合。</p>
      <small>点选画面后，方向键或 WASD 平移，+ / − 缩放，F 聚焦，T / V / B 切换视角，Home 复位。</small>
      ${lines({"河道断面":record.stations.toLocaleString(),"地下腔体":record.caves,"参考河口出流":mm(record.outflow,4)+" m³/s","相对岛龄":mm(record.age,3)})}
      <small>水情时刻为第 85 日 07:30。参考开局，不含动态推演。</small>
      <small>表层颜色用于辨形，点击地面读取实际材料。${group?(atlas&&!info.sample?"对准岛体继续拉近可进入单岛。":"选中岛屿后点「进入单岛」。"):"精细区随镜头平移，锁定后保留在原地。"}</small>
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
      const b=button(s.name,()=>display("whole",record.id,s));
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
    $("openWindow").onclick=()=>display("whole",selected,{key:"spot",name:"自选近景",x:p.x,z:p.z,span:Math.min(300,sideLength()*.6),pitch:45,yaw:terrain.camera.yaw});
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
      const reading=await (await view({mode:"point",x:p.x,z:p.z,span:0,island:selected},()=>seq===probeSeq)).json();
      if(seq===probeSeq) showReading(reading);
    } catch(e) { if(seq===probeSeq)flashMessage(e.message); }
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
      const span=Math.max(40,Math.min(500000,terrain.camera.span*terrain.canvas.clientWidth/terrain.canvas.clientHeight));
      const data=await binary({mode:"section",island:selected,x,z,span});
      if(seq!==epoch)return;
      crossSection(data);
      controls();
      if(innerWidth<=900)$("slice").scrollIntoView({block:"center"});
    } catch(e) { flashMessage(e.message); }
    finally {$("showSection").disabled=false;}
  }
  $("showWater").onclick=()=>{
    if(terrain.metric===4){$("terrainLayer").value="0";staticLayer();}
    terrain.water=!terrain.water;controls();
  };
  $("showRock").onclick=()=>{
    $("terrainLayer").value="0";staticLayer();
    terrain.geology=!terrain.geology;controls();
  };
  $("showSection").onclick=section;
  $("terrainPlus").onclick=()=>terrain?.meta&&terrain.zoom(.7);
  $("terrainMinus").onclick=()=>terrain?.meta&&terrain.zoom(1.4);
  function expand(on) {
    viewer.classList.toggle("expanded",on);
    $("expandTerrain").setAttribute("aria-pressed",on);
    if(on)$("relief").focus({preventScroll:true});
  }
  $("expandTerrain").onclick=()=>expand(!viewer.classList.contains("expanded"));
  document.addEventListener("keydown",e=>{
    if(!viewer.hidden && e.key==="Escape" && viewer.classList.contains("expanded"))expand(false);
  });
  $("terrainReset").onclick=()=>terrain?.reset();
  for(const [button,pitch] of [["topView",90],["sideView",0],["underView",-50]])
    $(button).onclick=()=>terrain?.orient(pitch);
  function focusSelection() {
    if(!terrain?.meta)return;
    if(active.mode==="overview")$("zoomIsland").click();
    else terrain.focus(marker?.xyz);
  }
  $("focusTerrain").onclick=focusSelection;
  async function display(mode,id,spot=null,restore=null,query=null,loaded=null) {
    const seq=++epoch;
    probeSeq++;
    stopTransfer();
    cancelDetail();
    try {
      if(!Number.isInteger(id)||id<0||id>=ready.count) throw Error("岛号超出本群范围");
      if(active?.mode==="overview") groupPose=pose();
      const same=active?.mode==="whole" && mode==="whole" && active.island===id;
      if(active?.mode==="whole" && !place) wholePose=pose();
      if(id!==selected && active?.mode!=="overview") wholePose=null;
      busy(same?"定位观察点":mode==="whole"?"提取整岛、岛底与河湖湿面":"读取群级地形");
      $("slice").hidden=true;
      $("locations").replaceChildren();
      viewer.scrollTop=0;
      const mesh=same ? null : loaded ?? (mode==="overview" && overview ? overview : decode(await binary({mode,island:id})));
      if(seq!==epoch)return;
      if(mode==="overview")overview=mesh;
      let point=null;
      if(spot && spot.key!=="basin") {
        point=await (await view({mode:"point",island:id,x:spot.x,z:spot.z,span:0})).json();
        if(seq!==epoch)return;
      }
      if(!terrain)terrain=new Terrain($("relief"),{frame,pick,focusSelection,zoom:zoomLevel,turn:stopTransfer});
      if(mesh) {
        interior=null;
        $("underground").hidden=$("insideKey").hidden=true;
        $("seeInside").disabled=false;$("seeInside").setAttribute("aria-pressed",false);
        terrain.install(mesh);
        if(query) {
          terrain.water=!query.has("dry");
          terrain.geology=query.has("rock");
          terrain.outline=query.has("outline");
          const width=Number(query.get("detail"));
          $("detailSize").value=[200,500,1000,2000].includes(width)?String(width):"1000";
          const metric=query.get("metric");
          $("terrainLayer").value=atlas && /^[0-6]$/.test(metric)?metric:"0";
        }
        const pin=query?.get("lock")?.split(",").map(Number);
        const {x0,x1,z0,z1}=terrain.bounds;
        lock=pin?.length===2 && pin[0]>=x0 && pin[0]<=x1 && pin[1]>=z0 && pin[1]<=z1?
          {x:pin[0],z:pin[1]}:null;
      } else terrain.camera=structuredClone(terrain.home);
      const meta=terrain.meta;
      const aspect=Math.min(1,terrain.canvas.clientWidth/terrain.canvas.clientHeight);
      if(point)terrain.camera={target:[point.x,point.y,point.z],span:spot.span/aspect,pitch:spot.pitch,yaw:spot.yaw};
      if(spot?.key==="basin") {
        const lake=meta.spots.find(s=>s.kind==="basin");
        if(!lake)throw Error("本岛没有可核验的大湖视角");
        spot={...lake,name:names.basin,key:"basin"};
        terrain.camera={target:[lake.x,lake.level,lake.z],span:lake.span/aspect,yaw:5,pitch:60};
      }
      if(restore?.r) {
        const {x,z,r,height}=restore;
        worldSpan=r*height;
        terrain.camera={target:[x*r,meta.islands[0].rim,z*r],span:worldSpan,pitch:90,yaw:0};
      } else if(restore) terrain.camera=restore;
      if(mode==="overview")islandSpan=0;
      terrain.exitSpan=2*(mode==="overview"?worldSpan:islandSpan);
      terrain.shadowDirty=true;
      active={mode,island:id,meta};place=spot;
      const rec=mode==="overview"?meta.islands[id]:meta;
      $("islandSelect").replaceChildren(...Array.from({length:ready.count},(_,i)=>new Option("岛 #"+i,i)));
      $("islandSelect").onchange=()=>{
        const n=Number($("islandSelect").value);
        if(active.mode==="overview") islandInfo(active.meta.islands[n]);
        else display("whole",n);
      };
      $("bodySource").textContent=info.sample?"冻结样本 · P1":"自然世界 v2 · "+info.id.slice(0,8);
      trail(id);islandInfo(rec);
      if(point)showReading(point,true);
      clearInterval(timer);$("loadingBody").hidden=true;$("copyIsland").disabled=false;
      staticLayer();
      if(query?.has("inside") && atlas && mode==="whole")await toggleInside();
      if(seq!==epoch)return;
      if(query?.has("section")||spot?.key==="cave") await section();
    } catch(e) {if(seq===epoch)error(e,()=>display(mode,id,spot,restore,query));}
  }

  async function enter(params,explicit=false,approach=null) {
    const seq=++epoch;
    cancelDetail();active=null;
    stopTransfer();overview=null;
    const parentSpan=k=>{const n=Number(params.get(k));return n>0&&n<1e6?n:0;};
    worldSpan=parentSpan("flight");islandSpan=parentSpan("returnSpan");
    planet.pause();
    if(viewer.hidden) backLink=location.href;
    viewer.hidden=false;
    document.body.style.overflow="hidden";
    const sample=params.get("sample")==="p1";
    info=sample?{sample:true,id:"p1",node:6068}:{id:params.get("v"),node:Number(params.get("group"))};
    viewer.dataset.node=info.node;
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
      if(!state.ready && !["running","queued"].includes(state.task?.state)) {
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
        if(!["running","queued"].includes(state.task?.state)) throw Error(state.task?.error??"岛群未完成");
        $("bodyStage").textContent=state.task.stage;
        await wait(600);
        if(seq!==epoch)return;
        state=await status();
      }
      if(seq!==epoch)return;
      ready=state.ready;
      $("islandInfo").hidden=false;
      const mode=params.get("view")==="group"?"overview":"whole";
      const id=Number(params.get("island")??(sample?1:0));
      const key=params.get("spot");
      let target=mode==="whole" && key==="basin"?{key}:null;
      if(mode==="whole" && !target && (key||params.has("at"))) {
        target=sample&&id===1?ready.cameras.find(c=>c.key===key):null;
        if(params.has("at")) {
          const [x,z,span]=params.get("at").split(",").map(Number);
          if(![x,z,span].every(Number.isFinite)||span<40||span>2000)throw Error("近景位置或尺度越界");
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
      await display(mode,id,target,approach??cameraParams(params),params);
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
  $("groupOpen").onclick=()=>atlas?atlas.go(planet.selection.id):enter(new URLSearchParams({v:job().id,group:planet.selection.id,view:"group"}),true);
  sync();
  if(initial.has("sample")||initial.has("view")) {
    if(atlas && initial.has("group") && !initial.has("sample") && initial.get("v")===job()?.id && job().schema===2)
      atlas.go(Number(initial.get("group")),false,false,initial);
    else enter(initial);
  }
  return sync;
}
