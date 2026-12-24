import {globals,kinds} from "./recipe.mjs";
import {readPlanet,nearest} from "./planet.mjs";
import {position} from "./probe.mjs";

const $=id=>document.getElementById(id);
const num=(x,unit="")=>x.toFixed(2)+" "+unit;
const mean=values=>values.reduce((a,b)=>a+b,0)/values.length;
const cap=r=>r?`${kinds[r.kind]??"定点永暴"} · ${position(r.lat,r.lon,4)} · ${r.radius}°${r.speed?" · "+r.speed+" m/s":""}${r.factor?" · "+r.factor+" 倍":""}`:"无";
const states={hit:"命中",full:"全量重算",invalid:"校验失败后重算",miss:"未命中，已重算",derive:"按参数派生"};
const reasons=["","天文与历法","自转与风带、信风、永暴","风场、种子、板块、区域","上游结果、轴倾角、气温与水汽"];

export function stageReport(job) {
  if(job.schema!==2) return "";
  if(job.imported) return "<small>已校验导入快照，未运行生成任务。复制为草稿后可全量复算。</small>";
  const stages=job.log.filter(l=>l.cache && l.step<5);
  if(!stages.length) return "";
  return '<div class="stages">'+stages.map(l=>{
    const next=job.log.find(n=>n.step===l.step+1);
    const time=(next?.ms??job.ms??l.ms)-l.ms;
    return `<div><b>${l.step} · ${l.stage}</b><span class="${l.cache==="hit"?"passed":""}">${states[l.cache]} · ${time} ms</span>
      <small>依赖 · ${reasons[l.step]}　${l.key?.slice(0,8)??""}</small></div>`;
  }).join("")+'</div>';
}

function comparison(a,b,pa,pb,point,title) {
  const rows=[];
  function row(label,x,y,changed=x!==y) {
    rows.push(`<tr class="${changed?"different":""}"><th>${label}</th><td>${x}</td><td>${y}</td></tr>`);
  }
  const both=[pa,pb];
  row("规则","v"+a.schema,"v"+b.schema);
  row("种子",a.seed,b.seed);
  for(const [key,g] of Object.entries(globals)) {
    const value=job=>{
      const v=job.input?.[key]??(key==="tilt"?(job.id===a.id?pa:pb).head.tilt_deg[0]:job.legacy?.[key]);
      return Number.isFinite(v)?v+" "+g.unit:"旧版缺少可核实值";
    };
    row(g.name,value(a),value(b));
  }
  row("定点永暴",...[a,b].map((job,k)=>job.input?cap(job.input.storm):"旧版 · "+position(...both[k].head.g_storm.slice(0,2))));
  const max=Math.max(a.input?.regions.length??0,b.input?.regions.length??0);
  for(let i=0;i<max;i++) row("区域 #"+(i+1),cap(a.input?.regions[i]),cap(b.input?.regions[i]));
  row("群数",pa.count,pb.count);
  row("岛上均温",...both.map(p=>num(mean(p.groups.temp),"°C")));
  row("群心平均年雨量",...both.map(p=>num(mean(p.groups.precip_mm),"mm/年")));
  row("最近距均值",...both.map(p=>p.natural?num(mean(p.groups.nearest_km),"km"):"缺失"));
  row("毛集水总量",...both.map(p=>p.natural?num(mean(p.groups.catchment_m3_year)*p.count/1e9,"km³/年"):"缺失"));
  const idx=both.map(p=>nearest(p,point.lat,point.lon));
  row("同格年雨量",...both.map((p,j)=>num(p.fields.precip[idx[j]]*p.head.precip_mm_ref[0],"mm/年")));
  row("同格零点温度",...both.map((p,j)=>num(p.fields.temp[idx[j]],"°C")));
  row("同格风速",...both.map((p,j)=>num(Math.hypot(p.fields.u[idx[j]],p.fields.v[idx[j]]),"m/s")));
  const keys=p=>Array.from(p.groups.lat,(v,i)=>v+","+p.groups.lon[i]);
  const coords=new Set(keys(pa));
  const common=keys(pb).filter(k=>coords.has(k)).length;
  const fieldDiff=(key,scale)=>mean(pa.fields[key].map((x,i)=>Math.abs(x-pb.fields[key][i])*scale));
  return `<h3>参数与结果对照<button id="hideCompare">收起</button></h3>
    <p>${a.sha256===b.sha256?"两份行星包逐字节一致。":"行星包不同。"}相同群心坐标 ${common} 处。按经纬度比较，群号不代表跨版本身份。</p>
    <small>同格位置取 ${position(point.lat,point.lon)} 附近的格心。表中高亮差异项。</small>
    <table><thead><tr><th>项目</th><th>当前 · ${a.id.slice(0,8)}</th><th>对照 · ${b.id.slice(0,8)}</th></tr></thead><tbody>${rows.join("")}</tbody></table>
    <p>全网格平均绝对差 · 年降水 ${num(fieldDiff("precip",pa.head.precip_mm_ref[0]),"mm/年")}，年温差 ${num(fieldDiff("season_range",1),"°C")}。</p>
    <button id="sameView">以同一镜头打开 ${title(b)}</button>`;
}

export function versions({api,active,scene,refresh,open,copy,title,stamp,toast}) {
  const dialog=$("versionsDialog");
  const fail=error=>{
    $("versionError").hidden=false;
    $("versionError").textContent=error.message;
    $("versionError").scrollIntoView({block:"nearest"});
  };
  let generation=0;
  function action(label,callback,disabled=false) {
    const button=document.createElement("button");
    button.textContent=label;
    button.disabled=disabled;
    button.onclick=async()=>{
      button.disabled=true;
      try { await callback(); } catch(e) { fail(e); } finally { button.disabled=false; }
    };
    return button;
  }
  async function show() {
    const request=++generation;
    $("comparison").hidden=$("versionError").hidden=true;
    // 切版后列表顺序可能已变。刷新期间不保留上一版可点击的固定、删除按钮。
    $("versionRows").textContent="正在读取本机版本…";
    if(!dialog.open) dialog.showModal();
    const current=active();
    try {
      const jobs=await refresh();
      if(request!==generation) return;
      const ready=jobs.filter(j=>j.status==="ready");
      $("versionRows").replaceChildren();
      if(!ready.length) $("versionRows").textContent="暂无已保存版本。可导入文件或手动生成。";
      for(const job of ready) {
        const selected=job.id===current?.id;
        const row=document.createElement("article");
        row.dataset.id=job.id;
        const label=document.createElement("h3");
        label.textContent=title(job);
        if(selected) label.append(" · 当前");
        const info=document.createElement("small");
        info.textContent=stamp(job)+(job.imported?" · 导入":"")+(job.parent?" · 来自 "+job.parent.slice(0,8):"")+
          (job.input?" · 轴倾 "+job.input.tilt+"° · "+job.input.regions.length+" 区域":" · 历史规则");
        const buttons=document.createElement("div");
        buttons.className="version-actions";
        const download=document.createElement("a");
        download.href="/api/jobs/"+job.id+"/export";
        download.download="planet-"+job.id+".zzn";
        download.textContent="导出";
        buttons.append(
          action("打开",async()=>{dialog.close();await open(job);},selected),
          action(job.schema===1?"沿用种子":"复制为草稿",async()=>{dialog.close();await copy(job);}),
          action("对照",async()=>{
            const data=await api("/"+job.id+"/planet.bin");
            if(request!==generation || active()?.id!==current.id) return;
            const other=readPlanet(data,job.seed);
            const params=new URLSearchParams(location.search);
            params.set("v",job.id);
            const point=scene.selection??scene.camera;
            params.delete("group");
            params.set("point",point.lat+","+point.lon);
            const block=$("comparison");
            block.innerHTML=comparison(current,job,scene.planet,other,point,title);
            block.hidden=false;
            $("sameView").onclick=()=>{dialog.close();open(job,params);};
            $("hideCompare").onclick=()=>block.hidden=true;
            dialog.scrollTop=0;
          },selected||!current),
          download
        );
        if(job.schema===2) {
          buttons.append(action(job.pinned?"解除固定":"固定",async()=>{
            await api("/"+job.id+"/pin",{pinned:!job.pinned});
            await show();
          }));
          const remove=action("删除",()=>{
            $("deleteText").textContent=title(job)+" 将移入本机回收目录，对应的深链接会失效。已生成的其他版本不受影响。";
            $("confirmDelete").onclick=async()=>{
              $("deleteDialog").close();
              try {
                await api("/"+job.id+"/delete",{confirm:job.id});
                await show();
              } catch(e) { fail(e); }
            };
            $("deleteDialog").showModal();
          },job.pinned||selected);
          remove.title=job.pinned?"固定版本受保护":selected?"请先切换到其他版本":"移到回收目录";
          buttons.append(remove);
        }
        row.append(label,info,buttons);
        $("versionRows").append(row);
      }
    } catch(e) { fail(e); }
  }
  $("library").onclick=show;
  $("importBtn").onclick=()=>$("bundle").click();
  $("bundle").onchange=async()=>{
    const file=$("bundle").files[0];
    if(!file) return;
    $("bundle").value="";
    try {
      if(file.size>16*1024*1024) throw Error("文件超过 16 MiB");
      const response=await fetch("/api/import",{method:"POST",headers:{"Content-Type":"application/octet-stream"},body:file});
      const job=await response.json();
      if(!response.ok) throw Error(job.error);
      await refresh();
      dialog.close();
      if(await open(job)) toast("已导入并固定 · "+job.id.slice(0,8));
    } catch(e) { fail(e); }
  };
}
