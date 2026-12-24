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
  for(const layer of [3,2]) {
    ctx.beginPath();
    for(const island of shape.islands)for(const pts of island.loops) {
      for(let i=0;i<pts.length;i+=4) {
        const h=pts[i+layer]/R;
        const px=x+xx*pts[i]+zx*pts[i+1]+(x-planet.cx)*h;
        const py=y+xy*pts[i]+zy*pts[i+1]+(y-planet.cy)*h;
        if(i===0)ctx.moveTo(px,py);else ctx.lineTo(px,py);
      }
      ctx.closePath();
    }
    ctx.fillStyle=layer===3?"#34404b":"#80a268";
    ctx.fill("evenodd");
    ctx.strokeStyle=layer===3?"#283443":"#dbe3a8";ctx.lineWidth=.7;ctx.stroke();
  }
}

export function flight({planet,job,selectPoint,open,toast,initial}) {
  let version=null,items=new Map(),show=false,paused=false,poll,revision=0;
  let target=null,automatic=false,pointer=null,timer,waiting=null,blocked=false;
  const shapes=new Map(),fetching=new Set();
  const api=()=>"/api/atlas/"+version;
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
    planet.moveTo({lat:p.lat,lon:p.lon,zoom:18});
  };
  function status() {
    const all=[...items.values()],count=k=>all.filter(r=>r.state===k).length;
    const compact=count("outline"),ready=count("ready"),failed=count("failed"),queue=count("queued");
    const summary="已生成 "+(compact+ready)+" / "+planet.planet.count+" 群 · "+ready+" 群已展开 · "+queue+" 排队 · "+failed+" 失败";
    $("atlasCount").textContent=summary;
    $("atlasSummary").textContent=summary;
    $("pauseBatch").textContent=paused?"继续队列":"暂停队列";
    if(!$("atlasDialog").open)return;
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
      if(r.state!=="running")el.append(button(r.state==="failed"?"重试":"进入",()=>{
        $("atlasDialog").close();go(r.node);
      }));
      if(r.state==="ready"&&!job().pinned)el.append(button("清视图",async()=>{
        try {
          const result=await request(api(),{action:"prune",node:r.node});
          $("atlasError").textContent="已清理 "+(result.freed/1048576).toFixed(1)+" MB 可重建视图";
        } catch(e){$("atlasError").textContent=e.message;}
      }));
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
      status();planet.drawSoon();
      if(target!==null)settle();
      if(result.groups.some(r=>r.state==="running" || (!paused && r.state==="queued")))poll=setTimeout(refresh,1000);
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
    $("atlasKey").hidden=!version||!show;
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
    } else banner("#"+r.node+" · "+(r.stage||states[r.state])+" · 可转向其他岛群");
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
      if(zoom>=14 && ["ready","outline"].includes(r?.state))visible.push({p,d});
      if(show) {
        ctx.beginPath();ctx.arc(x,y,r?5:2,0,Math.PI*2);
        ctx.fillStyle=colors[r?.state]??"#657785";ctx.fill();
      }
    }
    if(planet.layer.key==="overview"||show)for(const {p} of visible.sort((a,b)=>a.d-b.d).slice(0,16)) {
      const shape=shapes.get(p.id);
      if(shape)projectCoast(ctx,planet,p,shape);
      else if(!fetching.has(p.id)) {
        const id=version;fetching.add(p.id);
        request(api()+"/"+p.id).then(data=>{
          if(version!==id || data.id!==id || data.node!==p.id)return;
          if(shapes.size>=32)shapes.delete(shapes.keys().next().value);
          shapes.set(p.id,data);planet.drawSoon();
        }).catch(e=>{if(version===id)banner(e.message);}).finally(()=>{if(version===id)fetching.delete(p.id);});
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
    $("atlasKey").hidden=!show;planet.drawSoon();planet.actions.changed();
  };
  $("openAtlas").onclick=()=>{
    $("rangeFrom").value=planet.selection?.id??0;
    $("atlasError").textContent="";$("atlasDialog").showModal();status();refresh();
  };
  $("atlasFilter").oninput=status;
  $("selectAllGroups").onclick=()=>{$("rangeFrom").value=0;$("rangeCount").value=planet.planet.count;};
  async function manage(action) {
    try {
      $("atlasError").textContent="";
      await request(api(),{action,start:+$("rangeFrom").value,count:+$("rangeCount").value});
      refresh();
    } catch(e) { $("atlasError").textContent=e.message; }
  }
  $("precompute").onsubmit=e=>{e.preventDefault();manage("batch");};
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
  return {sync,draw,go,turn,zoom,refresh,coverage:()=>show&&!!version};
}
