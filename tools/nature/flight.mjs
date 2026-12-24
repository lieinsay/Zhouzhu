// 行星与群视图之间的调度。镜头等待期间始终由原画布接收手势。
const $=id=>document.getElementById(id);
const colors={outline:"#7cbaff",ready:"#70f0bf",running:"#ffcc67",queued:"#b7a1ff",failed:"#ff7665"};
const states={outline:"已存轮廓",ready:"可进入",running:"生成中",queued:"排队",failed:"失败"};
const radians=Math.PI/180;
async function request(url,body) {
  const response=await fetch(url,body?{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)}:{});
  const data=await response.json();
  if(!response.ok)throw Error(data.error);
  return data;
}
function button(text,click) {
  const el=document.createElement("button");
  el.textContent=text;el.onclick=click;return el;
}

// 岛群米制坐标按群心的东、南切向基投影。经线接缝和两极共用球面向量。
function projectCoast(ctx,planet,p,shape) {
  const [x,y]=planet.at(p.lat,p.lon);
  const u=p.lon*radians,v=p.lat*radians;
  const east=planet.project([Math.cos(u),0,-Math.sin(u)]);
  const south=planet.project([Math.sin(u)*Math.sin(v),-Math.cos(v),Math.cos(u)*Math.sin(v)]);
  const R=planet.planet.head.radius_km[0]*1000;
  const xx=(east[0]-planet.cx)/R,xy=(east[1]-planet.cy)/R;
  const zx=(south[0]-planet.cx)/R,zy=(south[1]-planet.cy)/R;
  const flat=!!shape.preview;
  for(const layer of flat?[0]:[3,2]) {
    ctx.beginPath();
    for(const island of shape.islands)for(const pts of island.loops) {
      for(let i=0;i<pts.length;i+=flat?2:4) {
        const h=flat?0:pts[i+layer]/R;
        const px=x+xx*pts[i]+zx*pts[i+1]+(x-planet.cx)*h;
        const py=y+xy*pts[i]+zy*pts[i+1]+(y-planet.cy)*h;
        if(i===0)ctx.moveTo(px,py);else ctx.lineTo(px,py);
      }
      ctx.closePath();
    }
    ctx.fillStyle=flat?"#548b80":layer===3?"#34404b":"#80a268";
    ctx.fill("evenodd");
    ctx.strokeStyle=flat?"#abe8d3":layer===3?"#283443":"#dbe3a8";ctx.lineWidth=.7;ctx.stroke();
  }
}

export function flight({planet,job,selectPoint,open,toast,initial,review,start,groupStatus}) {
  let version=null,items=new Map(),show=false,paused=false,poll,revision=0;
  let landing=review && initial.get("v")===job()?.id && !initial.has("view") && initial.get("review");
  let target=null,automatic=false,pointer=null,timer,waiting=null,blocked=false;
  const shapes=new Map(),fetching=new Set();
  const api=()=>"/api/atlas/"+version;
  const layer=$("auditLayer"),key=$("atlasKey"),stateKey=key.innerHTML;
  const auditColor=r=>{
    if(layer.value==="state")return colors[r?.state]??"#657785";
    if(r?.state==="failed")return colors.failed;
    if(!r?.audit)return "#657785";
    if(layer.value==="review")return r.audit.warnings?"#ffcb68":"#59ecc0";
    const n=layer.value==="ms"?r.audit.ms/60000:r.audit.medianM/1500;
    return "hsl("+Math.round(185-163*Math.min(1,n))+" 85% 63%)";
  };
  const legend=()=>{
    layer.hidden=!review||!version||!show;
    key.hidden=!version||!show;
    if(layer.value==="state")key.innerHTML=stateKey;
    else key.textContent=({review:"绿 · 采样通过　黄 · 待复核",medianM:"各岛崖高中位数的中位数 · 青 0 至橙 1500+ m",
      ms:"整群生成与取景 · 青 0 至橙 60+ s"})[layer.value]+"　灰 · 未验　红 · 失败";
  };
  layer.onchange=()=>{legend();planet.drawSoon();planet.actions.changed();};
  if(review) {
    $("openAtlas").textContent="预生成与验收";
    $("atlasDialog").querySelector("h2").firstChild.textContent="全星岛群 · 生成与验收";
    $("reviewTools").hidden=$("reviewChoice").hidden=false;
    if(["review","ms","medianM"].includes(initial.get("coverage")))layer.value=initial.get("coverage");
  }
  const onPlanet=()=>$("islands").hidden && $("editor").hidden && !$("world").hidden;
  function banner(text) {
    $("arrival").hidden=!text;
    $("arrival").querySelector("span").textContent=text||"";
  }
  function turn() {
    clearTimeout(timer);pointer=null;waiting=null;target=null;automatic=false;blocked=false;banner("");
  }
  $("stayPlanet").onclick=()=>{ turn();blocked=true; };
  const locate=node=>{
    const p=planet.points[node];
    $("atlasDialog").close();
    turn();
    selectPoint({id:node,lat:p.lat,lon:p.lon});
    planet.moveTo({lat:p.lat,lon:p.lon,zoom:items.get(node)?.state==="ready"?18:12});
  };
  const error=e=>$("atlasError").textContent=e.message;
  const elapsed=ms=>(ms/1000).toFixed(1)+" s";
  const bit=(el,tag,text)=>{
    const item=document.createElement(tag);item.textContent=text;el.append(item);return item;
  };
  async function details(row) {
    const id=version,box=$("auditDetail");
    try {
      const data=await request("/api/review/"+id+"/"+row.node);
      if(id!==version||!data)return;
      box.replaceChildren();box.hidden=false;$("caseList").hidden=true;
      box.append(button("收起",()=>box.hidden=true));
      const neighbors=new Set(data.pairs);
      for(const entry of items.values())if(entry.audit?.neighbors?.includes(row.node))neighbors.add(entry.node);
      bit(box,"b","　#"+row.node+" · 岸线采样 · "+(neighbors.size?"已与 "+neighbors.size+" 个近邻群核对投影":"暂无相邻群投影对照"));
      bit(box,"small","群心 "+data.anchor.lat.toFixed(4)+"°, "+data.anchor.lon.toFixed(4)+"° · "+data.areaKm2.toFixed(1)+" km² · 相对岛龄 "+data.age.toFixed(2)+" · "+data.overview.slice(0,12));
      for(const gap of data.gaps??[])bit(box,"small","本群岛 #"+gap.first+" ↔ 群 #"+gap.node+" 岛 #"+gap.second+
        " · 两群最小投影岸距约 "+(gap.meters/1000).toFixed(2)+" km");
      const visit=island=>()=>{$("atlasDialog").close();go(row.node,false,false,
        new URLSearchParams({v:id,group:row.node,island,view:"island"}));};
      const flagged=new Set(data.issues.map(i=>i.island));
      for(const issue of data.issues) {
        const line=bit(box,"p",issue.reason+(issue.x==null?"":" · X "+issue.x.toFixed(1)+" Z "+issue.z.toFixed(1)+" m"));
        line.prepend(button("查看岛 #"+issue.island,visit(issue.island)));
      }
      const table=document.createElement("table");box.append(table);
      const head=table.insertRow();
      for(const h of ["岛号","点数","岸长 km","跨度 m","崖高 最小 / 中位 / 最大 m","主轴 °","沿格线"])bit(head,"th",h);
      for(const i of data.islands.sort((a,b)=>Number(flagged.has(b.id))-Number(flagged.has(a.id)))){
        const tr=table.insertRow();
        tr.classList.toggle("warn",flagged.has(i.id));
        tr.insertCell().append(button("#"+i.id,visit(i.id)));
        for(const v of [i.points,(i.perimeterM/1000).toFixed(2),Math.round(i.spanM),[i.minM,i.medianM,i.maxM].map(Math.round).join(" / "),
          i.axisDeg.toFixed(1),(100*i.gridFraction).toFixed(1)+"%"])tr.insertCell().textContent=v;
      }
      bit(box,"small","主轴按岸段方向加权，从东向南计。投影相交需结合高程复核。");
    } catch(e){error(e);}
  }
  async function cases() {
    const id=version,box=$("caseList");
    try {
      const data=await request("/api/cases");
      if(id!==version)return;
      box.hidden=false;$("auditDetail").hidden=true;
      box.replaceChildren(button("收起",()=>box.hidden=true));
      bit(box,"small","生成失败自动留档。先按原参数新建，再打开对照样本重验。");
      for(const c of data) {
        if(c.invalid){bit(box,"p",c.invalid);continue;}
        const row=bit(box,"div","");row.className="atlas-row";
        bit(row,"span","种子 "+c.input.seed+" · "+c.id.slice(0,8)+" · #"+c.node+" · "+elapsed(c.ms));
        row.append(button("按原参数新建",()=>{$("atlasDialog").close();start({...c.input,full:true});}));
        if(job().sha256===c.planetHash){
          row.append(button("定位",()=>locate(c.node)));
          if(c.id!==version)row.append(button("在本版重验",async()=>{
            try {
              await request(api(),{action:"retest",key:c.key,node:c.node});
              box.hidden=true;$("atlasFilter").value=c.node;refresh();
            } catch(e){error(e);}
          }));
        }
        bit(row,"small",c.error||"原轮廓 "+c.overview?.slice(0,12));
        const result=items.get(c.node);
        if(result?.comparedTo===c.key) {
          const match=c.overview && result.audit ? (c.overview===result.audit.overview?" · 轮廓一致":" · 轮廓有变化"):"";
          bit(row,"b","本版 · "+states[result.state]+(result.audit?" · "+elapsed(result.audit.ms):"")+match);
        }
      }
    } catch(e){error(e);}
  }
  $("openCases").onclick=cases;
  $("showReview").onclick=()=>{
    show=true;layer.value="review";$("coverage").setAttribute("aria-pressed",true);
    $("atlasDialog").close();layer.onchange();
  };
  $("reviewMode").onchange=()=>{
    const region=$("reviewMode").value==="region";
    $("rangeFrom").parentNode.firstChild.textContent=region?"中心群号":"起始群号";
    $("rangeCount").parentNode.firstChild.textContent=region?"角半径 °":"连续群数";
    $("rangeCount").max=region?180:planet.planet.count;
    $("rangeCount").min=$("rangeCount").step=region ? .01 : 1;
    $("rangeCount").value=region?1:3;
    $("selectAllGroups").hidden=region;
    $("submitBatch").textContent=$("reviewMode").value==="batch"?"加入预生成":"加入验收";
  };
  function status() {
    const all=[...items.values()],count=k=>all.filter(r=>r.state===k).length;
    const compact=count("outline"),ready=count("ready"),failed=count("failed"),queue=count("queued");
    const summary="已生成 "+(compact+ready)+" / "+planet.planet.count+" 群 · "+ready+" 群已展开 · "+queue+" 排队 · "+failed+" 失败";
    $("atlasCount").textContent=summary;
    $("atlasSummary").textContent=summary;
    $("pauseBatch").textContent=paused?"继续队列":"暂停队列";
    if(!$("atlasDialog").open)return;
    if(review) {
      const done=all.filter(r=>r.audit),sum=k=>done.reduce((s,r)=>s+r.audit[k],0);
      const totals=$("reviewTotals");totals.replaceChildren();
      for(const [label,n] of [["已验群 / 岛",done.length+" / "+sum("count")],["待复核 / 失败群",done.filter(r=>r.audit.warnings).length+" / "+failed],
          ["平均生成耗时",done.length?elapsed(sum("ms")/done.length):"—"],["轮廓占用",(sum("bytes")/1048576).toFixed(2)+" MB"]]){
        const cell=bit(totals,"div","");bit(cell,"b",n);bit(cell,"small",label);
      }
    }
    const list=$("atlasList");
    const rank={failed:0,running:1,ready:2,outline:3,queued:4};
    const rows=all.sort((a,b)=>rank[a.state]-rank[b.state]||a.node-b.node);
    const filter=$("atlasFilter").value.trim();
    const visible=rows.filter(r=>!filter||String(r.node).includes(filter));
    list.replaceChildren(...visible.slice(0,100).map(r=>{
      const el=document.createElement("div"),name=document.createElement("span");
      el.className="atlas-row";
      name.textContent="#"+r.node+" · "+states[r.state]+" "+(r.error||r.stage||(r.count?r.count+" 岛":""));
      name.style.color=colors[r.state];
      el.append(name,button("定位",()=>locate(r.node)));
      if(review && r.audit)el.append(button("逐岛",()=>details(r)),button("留样",async()=>{
        try{await request(api(),{action:"case",node:r.node});await cases();}catch(e){error(e);}
      }));
      if(r.state!=="running")el.append(button(r.state==="failed"?"重试":"进入",()=>{
        $("atlasDialog").close();go(r.node);
      }));
      if(r.state==="ready"&&!job().pinned)el.append(button("清视图",async()=>{
        try {
          const result=await request(api(),{action:"prune",node:r.node});
          $("atlasError").textContent="已清理 "+(result.freed/1048576).toFixed(1)+" MB 可重建视图";
        } catch(e){$("atlasError").textContent=e.message;}
      }));
      if(review && r.audit)bit(el,"small",(r.audit.warnings?"待复核 "+r.audit.warnings+" 项":"岸线采样通过")+" · 崖高中位数 "+
        Math.round(r.audit.medianM)+" m · "+elapsed(r.audit.ms)+(r.comparedTo?" · 已重验":""));
      return el;
    }));
    if(visible.length>100)list.append("显示前 100 项，可输入群号筛选。");
  }
  async function refresh() {
    if(!version)return;
    const seq=++revision,id=version;
    clearTimeout(poll);
    try {
      const result=await request(api());
      if(seq!==revision || id!==version)return;
      paused=result.paused;
      items=new Map(result.groups.map(r=>[r.node,r]));
      groupStatus(items.get(planet.selection?.id));
      for(const [node,shape] of shapes)if(shape.preview && shape.preview!==items.get(node)?.preview)shapes.delete(node);
      if(landing) {
        const action=landing;landing=null;
        $("openAtlas").click();
        const selected=items.get(planet.selection?.id);
        if(action==="cases")cases();
        else if(selected?.audit)details(selected);
      }
      status();planet.drawSoon();
      if(target!==null)settle();
      if(result.groups.some(r=>r.state==="running" || (!paused && r.state==="queued"))) {
        const focused=items.get(target);
        poll=setTimeout(refresh,focused?.state==="running" && !focused.preview && items.size<500?200:800);
      }
    } catch(e) {
      if(id===version) {banner("任务状态暂不可用 · "+e.message);poll=setTimeout(refresh,3000);}
    }
  }
  function sync() {
    const id=job()?.schema===2?job().id:null;
    if(id===version)return;
    turn();clearTimeout(poll);revision++;version=id;
    items.clear();shapes.clear();fetching.clear();
    $("atlasTools").hidden=$("atlasCount").hidden=!version;
    legend();
    $("caseList").hidden=$("auditDetail").hidden=true;
    if(version)refresh();
  }
  function settle() {
    if(!onPlanet() || target===null)return;
    const r=items.get(target);
    if(!r)return;
    if(r.state==="failed") {banner(r.error);return;}
    if(r.state==="ready") {
      if(!waiting) { banner("#"+target+" · 继续拉近进入岛群");return; }
      const token=waiting,p=planet.points[target];
      const [x,y]=planet.at(p.lat,p.lon);
      const pose=token.through ? {x:(planet.cx-x)/planet.radius,z:(planet.cy-y)/planet.radius,
        height:planet.h/planet.radius,r:planet.planet.head.radius_km[0]*1000}:null;
      turn();
      selectPoint({id:p.id,lat:p.lat,lon:p.lon});
      open(p.id,pose,null,token.direct);
    } else banner("#"+r.node+" · "+(r.preview?"平面岸线预览 · ":"")+(r.stage||states[r.state])+" · 可转向其他岛群");
  }
  async function go(node,through=false,prefetch=false,direct=null) {
    if(!version || !onPlanet() || !Number.isInteger(node) || !planet.points[node])return;
    const id=version;
    clearTimeout(timer);
    waiting=prefetch?null:{through,direct};
    target=node;blocked=false;
    if(items.get(node)?.state==="ready")return settle();
    banner("#"+node+" · 正在准备真实轮廓，可继续转动");
    try {
      await request("/api/groups/"+id+"/"+node,{priority:prefetch?"camera":"open"});
      if(id===version)refresh();
    } catch(e) { if(version===id && node===target)banner(e.message); }
  }
  function aim(node) {
    if(node===null) {
      clearTimeout(timer);
      target=waiting=null;
      banner(automatic?"请对准岛群标记继续拉近":"");
      return;
    }
    if(node===target) {
      if(automatic&&!waiting)go(node,true);
      return;
    }
    clearTimeout(timer);
    target=node;waiting=null;
    if(automatic)return go(node,true);
    if(items.get(node)?.state==="ready")return settle();
    if(items.get(node)?.state==="failed")return settle();
    banner("#"+node+" · 正在定位");
    timer=setTimeout(()=>{if(node===target)go(node,automatic,!automatic);},350);
  }
  function draw(ctx) {
    if(!version || !onPlanet())return;
    const zoom=planet.camera.zoom;
    const [px,py]=pointer??[planet.cx,planet.cy];
    let nearest=null,best=Math.max(36,Math.min(planet.w,planet.h)*.15)**2;
    const visible=[];
    if(zoom>=14 || show)for(const p of planet.points) {
      const [x,y,z]=planet.at(p.lat,p.lon);
      if(z<0 || x< -150||x>planet.w+150||y< -150||y>planet.h+150)continue;
      const d=(x-px)**2+(y-py)**2;
      if(d<best){nearest=p.id;best=d;}
      const r=items.get(p.id);
      if(zoom>=14 && (r?.preview||["ready","outline"].includes(r?.state)))visible.push({p,d});
      if(show) {
        ctx.beginPath();ctx.arc(x,y,r?5:2,0,Math.PI*2);
        ctx.fillStyle=auditColor(r);ctx.fill();
      }
    }
    if(planet.layer.key==="overview"||show)for(const {p} of visible.sort((a,b)=>a.d-b.d).slice(0,16)) {
      const shape=shapes.get(p.id);
      if(shape)projectCoast(ctx,planet,p,shape);
      else if(!fetching.has(p.id)) {
        const id=version;fetching.add(p.id);
        request(api()+"/"+p.id).then(data=>{
          if(version!==id || data.id!==id || data.node!==p.id)return;
          if(data.preview && data.preview!==items.get(p.id)?.preview)return;
          if(shapes.size>=32)shapes.delete(shapes.keys().next().value);
          shapes.set(p.id,data);planet.drawSoon();
        }).catch(e=>{if(version===id && items.get(p.id)?.state!=="failed")banner(e.message);})
          .finally(()=>{if(version===id)fetching.delete(p.id);});
      }
    }
    if(!blocked && zoom>=16 && !planet.spinning && !planet.drawing && (!waiting || waiting.through))aim(nearest);
  }
  function zoom(factor,x,y) {
    if(!version||!onPlanet()||planet.drawing)return;
    pointer=[x,y];blocked=false;
    automatic=factor>1 && planet.camera.zoom>=64;
    if(factor<1 && waiting)waiting=null;
    if(planet.camera.zoom<16)turn();
  }
  $("coverage").onclick=()=>{
    show=!show;$("coverage").setAttribute("aria-pressed",show);
    legend();planet.drawSoon();planet.actions.changed();
  };
  $("openAtlas").onclick=()=>{
    $("rangeFrom").value=planet.selection?.id??0;
    $("caseList").hidden=$("auditDetail").hidden=true;
    $("atlasFilter").value="";
    $("atlasError").textContent="";$("atlasDialog").showModal();status();refresh();
  };
  $("atlasFilter").oninput=status;
  $("selectAllGroups").onclick=()=>{$("rangeFrom").value=0;$("rangeCount").value=planet.planet.count;};
  async function manage(action) {
    try {
      $("atlasError").textContent="";
      const start=+$("rangeFrom").value,count=+$("rangeCount").value;
      await request(api(),action==="region"?{action:"review",center:start,radius:count}:{action,start,count});
      refresh();
    } catch(e) { $("atlasError").textContent=e.message; }
  }
  $("precompute").onsubmit=e=>{e.preventDefault();manage($("reviewMode").value);};
  $("pauseBatch").onclick=()=>manage(paused?"resume":"pause");
  $("stopBatch").onclick=()=>manage("stop");
  $("freezeIsland").onclick=async()=>{
    try {
      const s=await request(api(),{action:"freeze",node:+$("islands").dataset.node,island:+$("islandSelect").value});
      toast("已固定 "+s.name+" · 可从液态水实验台读取");
    } catch(e){toast(e.message);}
  };
  $("sampleOpen").addEventListener("click",async()=>{
    try {
      const samples=await request("/api/samples");
      $("savedSamples").replaceChildren(...samples.map(s=>{
        const article=document.createElement("div");
        article.className="sample-card";article.textContent=s.name;
        const name=document.createElement("small");name.textContent="离线实验编号 · "+s.key;
        article.append(name);
        if(s.version===version)article.append(button("查看来源",()=>{ $("sampleLibrary").close();open(s.node,null,s.island); }));
        return article;
      }));
    }catch(e){toast(e.message);}
  });
  if(initial.has("coverage")) {
    show=true;
    $("coverage").setAttribute("aria-pressed",true);
  }
  return {sync,draw,go,turn,zoom,refresh,coverage:()=>show&&!!version&& (layer.value==="state"?"1":layer.value)};
}
