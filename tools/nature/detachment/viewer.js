// 每段标记为海水、留床岩石、留床浮石、脱离岩石、脱离浮石之一。
function decode({n,ny,grid}) {
  const data=atob(grid), field=new Uint8Array(n*n*ny);
  let offset=0;
  for(let i=0;i<data.length;i+=2) {
    const count=data.charCodeAt(i), value=data.charCodeAt(i+1);
    if(!count || !(value<=4)) throw Error("游程无效");
    field.fill(value,offset,offset+count);
    offset+=count;
  }
  if(offset!==field.length) throw Error("格数不匹配");
  return field;
}

// 每个暴露面贡献一个面心和法线给四角。共享角点局部平均，原始格用于全部量测。
function skin({n,ny,field},mode) {
  const inside=mode==="body" ? v=>v>=3 : mode==="source" ? v=>v===2 || v===4 : v=>v===4;
  const corners=new Map(), faces=[];
  const strides=[1,n*n,n];
  for(let i=0;i<field.length;i++) {
    if(!inside(field[i])) continue;
    const xyz=[i%n,Math.floor(i/(n*n)),Math.floor(i/n)%n];
    const ore=field[i]===4 || field[i]===2;
    for(let axis=0;axis<3;axis++) for(const sign of [-1,1]) {
      if(inside(field[i+sign*strides[axis]])) continue;
      const point=[xyz[0]+.5-n/2,ny/2-xyz[1]-.5,xyz[2]+.5-n/2];
      const normal=axis===1 ? -sign : sign;
      point[axis]+=normal*.5;
      const ids=[];
      for(const [s,t] of [[0,0],[0,1],[1,1],[1,0]]) {
        const p=xyz.slice();
        p[axis]+=+(sign===1);
        p[(axis+1)%3]+=s;
        p[(axis+2)%3]+=t;
        const index=p[0]+(n+1)*(p[2]+(n+1)*p[1]);
        if(!corners.has(index)) corners.set(index,[0,0,0,0,0,0,0]);
        const v=corners.get(index);
        for(let k=0;k<3;k++) v[k]+=point[k];
        v[axis+3]+=normal;
        v[6]++;
        ids.push(v);
      }
      faces.push({ids,ore});
    }
  }
  const low=[Infinity,Infinity,Infinity], high=low.map(v=>-v);
  for(const v of corners.values()) {
    const len=Math.hypot(v[3],v[4],v[5])||1;
    for(let k=0;k<3;k++) {
      v[k]/=v[6];
      low[k]=Math.min(low[k],v[k]);
      high[k]=Math.max(high[k],v[k]);
      v[k+3]/=len;
    }
  }
  const vertices=new Float32Array(faces.length*6*7);
  let pos=0;
  for(const {ids,ore} of faces) for(const k of [0,1,2,0,2,3]) {
    const v=ids[k];
    for(let j=0;j<6;j++) vertices[pos++]=v[j];
    vertices[pos++]=+ore;
  }
  return {vertices,low,high};
}

const vs=`#version 300 es
layout(location=0) in vec3 point;
layout(location=1) in vec3 normal;
layout(location=2) in float ore;
uniform mat3 view;
uniform vec3 center,scale;
out vec3 p,n;
out float m;
void main(){
  p=point;n=view*normal;m=ore;
  gl_Position=vec4((view*(p-center))*scale,1.);
}`;
const fs=`#version 300 es
precision highp float;
in vec3 p,n;
in float m;
uniform float plane;
out vec4 color;
float hash(vec3 q){
  q=fract(q*.1031);q+=dot(q,q.yzx+33.33);
  return fract((q.x+q.y)*q.z);
}
float noise(vec3 v){
  vec3 i=floor(v),a=fract(v);a=a*a*(3.-2.*a);
  vec2 u=vec2(1,0);
  return mix(mix(mix(hash(i),hash(i+u.xyy),a.x),mix(hash(i+u.yxy),hash(i+u.xxy),a.x),a.y),
             mix(mix(hash(i+u.yyx),hash(i+u.xyx),a.x),mix(hash(i+u.yxx),hash(i+1.),a.x),a.y),a.z);
}
void main(){
  vec3 N=normalize(n+vec3(.0001));
  float grain=noise(p*1.83)*.35+noise(p*.38)*.65;
  float band=noise(p*vec3(.13,1.63,.11)+noise(p*.2)*.8);
  vec3 base=mix(vec3(.84,.68,.49),vec3(.29,.78,.72),m);
  vec3 light=normalize(vec3(-.61,.74,.55));
  float shade=.52+.58*max(0.,dot(N,light))+.13*max(0.,N.y);
  vec3 c=base*shade*(.73+.31*grain+.20*band);
  c+=vec3(.07,.11,.14)*pow(1.-clamp(abs(N.z),0.,1.),3.);
  float w=max(.045,fwidth(p.z));
  color=vec4(mix(c,vec3(1.,.95,.73),1.-smoothstep(.6*w,1.3*w,abs(p.z-plane))),1.);
}`;

function renderer(canvas) {
  const gl=canvas.getContext("webgl2",{antialias:true,alpha:true});
  if(!gl) {
    canvas.replaceWith("此设备未启用 WebGL 2，请查看下方原位剖面。");
    return {upload(){},draw(){}};
  }
  const program=gl.createProgram();
  for(const [kind,code] of [[gl.VERTEX_SHADER,vs],[gl.FRAGMENT_SHADER,fs]]) {
    const shader=gl.createShader(kind);
    gl.shaderSource(shader,code);
    gl.compileShader(shader);
    if(!gl.getShaderParameter(shader,gl.COMPILE_STATUS)) throw Error(gl.getShaderInfoLog(shader));
    gl.attachShader(program,shader);
  }
  gl.linkProgram(program);
  if(!gl.getProgramParameter(program,gl.LINK_STATUS)) throw Error(gl.getProgramInfoLog(program));
  gl.useProgram(program);
  gl.enable(gl.DEPTH_TEST);
  gl.bindBuffer(gl.ARRAY_BUFFER,gl.createBuffer());
  for(const a of [0,1,2]) {
    gl.enableVertexAttribArray(a);
    gl.vertexAttribPointer(a,a===2 ? 1 : 3,gl.FLOAT,false,28,a*12);
  }
  const uniform=name=>gl.getUniformLocation(program,name);
  let count=0;
  return {
    upload(vertices) {
      count=vertices.length/7;
      gl.bufferData(gl.ARRAY_BUFFER,vertices,gl.STATIC_DRAW);
    },
    draw(view,center,px) {
      const w=canvas.clientWidth,h=canvas.clientHeight,f=Math.min(2,devicePixelRatio);
      if(!w || !h) return;
      if(canvas.width!==Math.round(w*f)) canvas.width=Math.round(w*f);
      if(canvas.height!==Math.round(h*f)) canvas.height=Math.round(h*f);
      gl.viewport(0,0,canvas.width,canvas.height);
      gl.clear(gl.COLOR_BUFFER_BIT|gl.DEPTH_BUFFER_BIT);
      gl.uniformMatrix3fv(uniform("view"),false,view);
      gl.uniform3fv(uniform("center"),center);
      gl.uniform3f(uniform("scale"),2*px/w,2*px/h,-.008);
      gl.uniform1f(uniform("plane"),el("mark").checked ? slicePosition() : 1e4);
      gl.drawArrays(gl.TRIANGLES,0,count);
    }
  };
}

const el=id=>document.getElementById(id);
const state={seed:"42",lift:"6",mode:"body",yaw:-18,pitch:-10,zoom:1};
const panes=["flat","folded","diffuse"].map((key,i)=>{
  const card=el("card").content.firstElementChild.cloneNode(true);
  const title=["缓变单层","起伏单层","穿插矿体"][i];
  const tag="ABC"[i];
  card.querySelector("h2").innerHTML="<b>"+tag+"</b>"+title;
  el("models").append(card);
  const canvas=card.querySelector("canvas");
  canvas.setAttribute("aria-label",title+"三维模型");
  const cut=document.createElement("canvas");
  cut.className="cut";
  cut.setAttribute("aria-label",title+"剖面");
  el("cuts").append(cut);
  return {key,tag,card,canvas,cut,gpu:renderer(canvas)};
});

function section({cut,record,tag}) {
  const {n,ny,field}=record, z=Number(el("slice").value);
  const ctx=cut.getContext("2d");
  const w=cut.clientWidth, h=cut.clientHeight;
  const f=Math.min(2,devicePixelRatio);
  cut.width=Math.round(w*f); cut.height=Math.round(h*f);
  ctx.scale(cut.width/n,cut.height/ny);
  const palette=["#14384a","#424f58","#24645f","#dbb78d","#57c5b3"];
  ctx.beginPath();
  for(let y=0;y<ny;y++) for(let x=0;x<n;x++) {
    const i=(y*n+z)*n+x;
    ctx.fillStyle=palette[field[i]];
    ctx.fillRect(x,y,1.05,1.05);
    if(field[i]<3) continue;
    for(const [d,s,t,u,v] of [[1,1,0,1,1],[-1,0,0,0,1],[n*n,0,1,1,1],[-n*n,0,0,1,0]]) {
      if(field[i+d]>=3) continue;
      ctx.moveTo(x+s,y+t); ctx.lineTo(x+u,y+v);
    }
  }
  ctx.lineWidth=1.4*n/w;ctx.strokeStyle="#e9ffff";ctx.stroke();
  ctx.setTransform(f,0,0,f,0,0);
  ctx.fillStyle="#0b161de6";ctx.fillRect(8,h-31,24,23);
  ctx.fillStyle="#f7fbfa";ctx.font="bold 13px sans-serif";ctx.fillText(tag,15,h-15);
}

function draw() {
  const a=state.yaw*Math.PI/180, b=state.pitch*Math.PI/180;
  const ca=Math.cos(a),sa=Math.sin(a),cb=Math.cos(b),sb=Math.sin(b);
  const view=[ca,-sa*sb,sa*cb,0,cb,sb,-sa,-ca*sb,ca*cb];
  const low=[],high=[];
  for(let k=0;k<3;k++) {
    low.push(Math.min(...panes.map(p=>p.mesh.low[k])));
    high.push(Math.max(...panes.map(p=>p.mesh.high[k])));
  }
  const center=low.map((v,k)=>(v+high[k])/2);
  const screen=[0,1].map(k=>low.reduce((sum,v,j)=>sum+Math.abs(view[3*j+k])*(high[j]-v),0));
  const {canvas}=panes[0];
  const px=state.zoom*.89*Math.min(canvas.clientWidth/screen[0],canvas.clientHeight/screen[1]);
  for(const pane of panes) {
    pane.gpu.draw(view,center,px);
    pane.card.querySelector(".bar").style.width=500*px/pane.record.step+"px";
  }
}

function slicePosition() {
  return Number(el("slice").value)+.5-panes[0].record.n/2;
}
function slices() {
  el("distance").textContent="Z = "+(slicePosition()*panes[0].record.step)+" m";
  panes.forEach(section);
}

// 只统计脱离后确实被两段浮石夹住的岩石，不把还在海床中的夹层计入。
function mostInclusions({n,ny,field}) {
  let best=-1,site=0;
  for(let z=0;z<n;z++) {
    let count=0;
    for(let x=0;x<n;x++) {
      let layers=0;
      for(let y=0;y<ny;y++) {
        const i=(y*n+z)*n+x;
        if(field[i]===4 && field[i-n*n]!==4) layers++;
      }
      if(layers>1) count++;
    }
    if(count>best) { best=count; site=z; }
  }
  return site;
}

function loadPair() {
  for(const pane of panes) {
    const record=cases.find(c=>c.seed===+state.seed && c.lift===+state.lift && c.key===pane.key);
    pane.record={...record,field:decode(record)};
    const p=record.parts[0];
    const text=pane.card.querySelector(".status");
    text.classList.toggle("fail",!p || p.liftRatio<1);
    text.textContent=!p ? "未脱离" : p.liftRatio<1 ? "离水后升力不足" : "升力足以负担自重";
    const values=p ? [p.nearFullM+" m",p.sandwich,p.liftRatio.toFixed(3),p.offsetM.toFixed(1)+" m"] : Array(4).fill("—");
    pane.card.querySelectorAll("strong").forEach((e,i)=>e.textContent=values[i]);
    pane.mesh=skin(pane.record,state.mode);
    pane.gpu.upload(pane.mesh.vertices);
  }
  for(const id of ["seed","lift","mode"]) for(const btn of el(id).querySelectorAll("button"))
    btn.setAttribute("aria-pressed",(btn.value||btn.textContent)===state[id]);
  const percent=p=>(p.record.overlapWithC*100).toFixed(1)+"%";
  el("overlap").textContent="脱离岩体的空间重合度　 A 与 C  "+percent(panes[0])+"　 ·　 B 与 C  "+percent(panes[1]);
  draw();slices();
}

for(const id of ["seed","lift","mode","angle"]) el(id).onclick=e=>{
  if(e.target.tagName!=="BUTTON") return;
  const choice=e.target.value||e.target.textContent;
  if(id==="angle") {
    const reset=choice==="reset";
    state.yaw=reset ? -18 : 0;state.pitch=reset ? -10 : Number(choice);state.zoom=1;
    draw();
  } else {
    state[id]=choice;loadPair();
  }
};
el("slice").oninput=()=>{ slices(); if(el("mark").checked) draw(); };
el("mark").onchange=draw;
el("locate").onclick=()=>{
  el("slice").value=mostInclusions(panes[2].record);
  el("mark").checked=true;
  slices();draw();
};
for(const {canvas} of panes) {
  let start;
  canvas.onpointerdown=e=>{
    canvas.setPointerCapture(e.pointerId);start=[e.clientX,e.clientY,state.yaw,state.pitch];
  };
  canvas.onpointermove=e=>{
    if(!canvas.hasPointerCapture(e.pointerId)) return;
    state.yaw=start[2]-(e.clientX-start[0])*.45;
    state.pitch=Math.max(-90,Math.min(90,start[3]+(e.clientY-start[1])*.45));
    draw();
  };
  canvas.onwheel=e=>{
    e.preventDefault();
    state.zoom=Math.max(.5,Math.min(3,state.zoom*Math.exp(-.001*e.deltaY)));draw();
  };
}
loadPair();
new ResizeObserver(()=>{ draw();slices(); }).observe(el("models"));
