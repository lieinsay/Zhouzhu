import {recipe,globals,kinds,fixedStorm,regionColors,conflicts} from "./recipe.mjs";
import {position} from "./probe.mjs";

const $=id=>document.getElementById(id);
const labels={...kinds,storm:"定点永暴"};
const help={
  exclude:"硬约束 · 圈内不得有群心。尚无详细岸线，无法保证整座岛都在圈外。",
  require:"硬约束 · 圈内至少一个群心。位置仍由自然密度抽样，不直接放置。",
  activity:"自然成因 · 中心倍率改变板块丰度，至圈边平滑回到 1 倍，不保证群数。"
};
const short=id=>id.slice(0,8);
const center=({lat,lon})=>({lat:+lat.toFixed(4),lon:+lon.toFixed(4)});
const inputField=(name,key,value,step="any")=>`<label>${name}<input type="number" step="${step}" data-field="${key}" value="${Number.isFinite(value)?value:""}" required></label>`;

export function describeCap(cap,i,count) {
  const kind=cap.kind??"storm",label=cap.kind?"#"+(i+1)+" "+labels[kind]:labels[kind];
  const amount=kind==="activity"?cap.factor+" 倍":kind==="storm"?cap.speed+" m/s":"";
  return `<div class="cap-description"><strong style="color:${regionColors[kind]}">${label}</strong> ${amount}
    <small>${position(cap.lat,cap.lon)} · 半径 ${cap.radius}°${count!==undefined?" · "+count+" 群心":""}</small></div>`;
}

export function applied(job) {
  if(job.schema===1) return "<small>旧版 v1 仅供查看。以此为来源将使用 v2 默认参数和相同种子。</small>";
  const {input}=job;
  const globalsText=Object.entries(globals).map(([key,g])=>
    `<dt>${g.name}</dt><dd>${input[key]} ${g.unit} · ${input[key]===g.initial?"默认":"指定"}</dd>`).join("");
  return `<details open><summary>本版参数与范围</summary><dl class="lines">${globalsText}</dl>
    ${input.storm?describeCap(input.storm):""}
    ${input.regions.map((r,i)=>describeCap(r,i,job.checks.regions[i])).join("")}
    <small>${input.regions.length?"实线为已生效范围。无岛区只核验群心，未生成岸线。":"无区域干预。"}
    ${job.parent?"来源版本 "+short(job.parent):job.imported?"来自导入文件":"自然默认表 v2"}</small></details>`;
}

export class Editor {
  constructor(scene,submit) {
    this.scene=scene;
    this.drafts=new Map();
    this.submit=submit;
    $("closeEditor").onclick=()=>this.close();
    $("endDraw").onclick=()=>scene.cancelDrawing();
    $("ruleKind").onchange=()=>{scene.cancelDrawing();this.ruleHelp();};
    $("draw").onclick=()=>this.draw($("ruleKind").value);
    $("addRegion").onclick=()=>this.add($("ruleKind").value,{...center(scene.camera),radius:8});
    $("addStorm").onclick=()=>this.add("storm",{...center(scene.camera),radius:4});
    $("restore").onclick=()=>{this.commit(structuredClone(this.original));this.render();};
    $("undo").onclick=()=>{
      if(!this.draft.history.length) return;
      this.draft.value=this.draft.history.pop();
      this.render();
    };
    $("recipeForm").onchange=e=>{
      if(e.target.dataset.field) this.commit(this.read());
    };
    $("recipeForm").oninput=e=>{
      if(!e.target.dataset.field) return;
      const value=this.read();
      $("undo").disabled=!this.draft.history.length && JSON.stringify(value)===JSON.stringify(this.draft.value);
      this.preview(value);
    };
    $("recipeForm").onsubmit=e=>{
      e.preventDefault();
      const valid=this.preview(this.read());
      if(!valid) return;
      this.submit({...valid,parent:this.source.id,full:$("fullCompute").checked});
    };
    document.addEventListener("keydown",e=>{if(e.key==="Escape" && scene.drawing) scene.cancelDrawing();});
  }
  open(job,copy=false) {
    this.scene.pause();
    this.source=job;
    this.original=job.input??recipe({seed:job.seed});
    if(!this.drafts.has(job.id)) this.drafts.set(job.id,{value:structuredClone(this.original),history:[]});
    this.draft=this.drafts.get(job.id);
    if(copy) this.commit(structuredClone(this.original));
    $("inspect").hidden=true;
    $("editor").hidden=false;
    $("editor").scrollTop=0;
    $("editParams").setAttribute("aria-pressed",true);
    $("origin").textContent=(job.schema===1?"从旧版仅取种子，使用自然 v2 默认值。":"来源 "+short(job.id)+" · ")+
      "虚线表示草稿，点击生成才生效。";
    $("fullCompute").checked=false;
    this.render();
    if(innerWidth<=900) $("editor").scrollIntoView({block:"start"});
  }
  close() {
    this.scene.cancelDrawing();
    this.scene.draft=null;
    $("editor").hidden=true;
    $("inspect").hidden=false;
    $("editParams").setAttribute("aria-pressed",false);
  }
  ruleHelp() { $("ruleHelp").textContent=help[$("ruleKind").value]; }
  commit(value) {
    if(JSON.stringify(value)===JSON.stringify(this.draft.value)) return;
    this.draft.history.push(this.draft.value);
    if(this.draft.history.length>100) this.draft.history.shift();
    this.draft.value=value;
    $("undo").disabled=false;
    this.preview(value);
  }
  read() {
    const raw=structuredClone(this.draft.value);
    for(const el of $("recipeForm").querySelectorAll("input[data-field]")) {
      const [owner,key]=el.dataset.field.split(".");
      const target=owner==="global"?raw:owner==="storm"?raw.storm:raw.regions[Number(owner)];
      target[key]=el.valueAsNumber;
    }
    return raw;
  }
  preview(value) {
    let valid=null,error="";
    try {
      valid=recipe(value);
      error=conflicts(valid).join(" ");
    } catch(e) { error=e.message; }
    $("draftError").textContent=error;
    $("draftError").scrollTop=0;
    for(const row of $("regionInputs").children) {
      const number=Number(row.id.slice(4))+1;
      row.classList.toggle("conflict",error.split(/[^#\d]+/).includes("#"+number));
    }
    for(const el of $("recipeForm").querySelectorAll("[data-field]"))
      el.setAttribute("aria-invalid",String(el.value==="" || !Number.isFinite(el.valueAsNumber)));
    $("applyDraft").disabled=!!error||this.scene.drawing!=null||$("run").disabled;
    this.scene.draft=valid??{regions:[]};
    this.scene.drawSoon();
    for(const [key,g] of Object.entries(globals)) {
      const el=$("origin-"+key);
      if(el) el.textContent=value[key]===g.initial?"默认":value[key]===this.original[key]?"来源版":"已修改";
    }
    return error?null:valid;
  }
  draw(kind,index) {
    this.replacing=index;
    this.scene.drawRegion(kind);
    if(innerWidth<=900) $("sphere").scrollIntoView({block:"center"});
  }
  guide(kind) {
    $("drawGuide").hidden=!kind;
    if(kind) {
      $("drawGuide").querySelector("span").textContent=labels[kind]+" · 拖出范围，单击用默认半径";
      $("applyDraft").disabled=true;
    } else if(!$("editor").hidden) this.preview(this.draft.value);
  }
  add(kind,values,replace) {
    const raw=structuredClone(this.draft.value);
    if(kind==="storm") raw.storm={...fixedStorm,...raw.storm,...values};
    else if(replace!==undefined) raw.regions[replace]={...raw.regions[replace],...values};
    else raw.regions.push({kind,...values,...(kind==="activity"?{factor:1.8}:{})});
    this.commit(raw);
    this.render();
    const row=$(kind==="storm"?"cap-storm":"cap-"+(replace??raw.regions.length-1));
    row.scrollIntoView({block:"nearest"});
  }
  capControls(cap,id) {
    const kind=cap.kind??"storm",storm=kind==="storm";
    const panel=document.createElement("section");
    panel.id="cap-"+id;
    panel.className="cap-controls";
    panel.innerHTML=`<h3 style="color:${regionColors[kind]}">${storm?labels.storm:"#"+(id+1)+" "+labels[kind]}
      <button type="button" data-remove>移除</button></h3>
      <div class="cap-fields">
        ${inputField("纬度 °N",id+".lat",cap.lat)}
        ${inputField("经度 °E",id+".lon",cap.lon)}
        ${inputField("半径 °",id+".radius",cap.radius)}
        ${storm?inputField("风速 m/s",id+".speed",cap.speed):kind==="activity"?inputField("中心倍率",id+".factor",cap.factor):""}
      </div>
      <small>${storm?"角半径 1–20°，峰值 5–50 m/s，纬度 ±85°。":help[kind]}</small>
      <div class="action-row"><button type="button" data-center>定位</button><button type="button" data-redraw>重画</button></div>`;
    panel.querySelector("[data-remove]").onclick=()=>{
      const raw=structuredClone(this.draft.value);
      if(storm) raw.storm=null; else raw.regions.splice(id,1);
      this.commit(raw); this.render();
    };
    panel.querySelector("[data-center]").onclick=()=>{
      const value=storm?this.draft.value.storm:this.draft.value.regions[id];
      if(!(Math.abs(value.lat)<=90 && Math.abs(value.lon)<=180)) return;
      this.scene.moveTo({lat:value.lat,lon:value.lon,zoom:1});
      if(innerWidth<=900) $("sphere").scrollIntoView({block:"center"});
    };
    panel.querySelector("[data-redraw]").onclick=()=>this.draw(kind,id);
    return panel;
  }
  render() {
    this.scene.cancelDrawing();
    const value=this.draft.value;
    $("globalInputs").innerHTML=`<div>${inputField("种子","global.seed",value.seed,1)}</div>`+
      Object.entries(globals).map(([key,g])=>`<div>
        ${inputField(g.name+" · "+g.unit,"global."+key,value[key])}
        <small><span id="origin-${key}"></span> ${g.min}–${g.max} · ${g.effect}</small></div>`).join("");
    $("regionInputs").replaceChildren(...value.regions.map((r,i)=>this.capControls(r,i)));
    $("stormInputs").replaceChildren(...(value.storm?[this.capControls(value.storm,"storm")]:[]));
    $("undo").disabled=!this.draft.history.length;
    $("addStorm").hidden=!!value.storm;
    $("addRegion").disabled=$("draw").disabled=value.regions.length>=16;
    this.ruleHelp();
    this.preview(value);
  }
}
