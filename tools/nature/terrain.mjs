// N3D1 专用 WebGL2 视口。地面和水面共用 xz 与地面顶点，沿水深零等值线裁出湿面。
const vertex=`#version 300 es
precision highp float;
precision highp int;
layout(location=0) in vec3 xyz;
layout(location=1) in vec3 normal;
layout(location=2) in vec4 properties;
layout(location=3) in float shoreDistance;
uniform vec3 target,right,up,front;
uniform float width,height,farPlane,stretch;
uniform int mode;
out vec3 point;
out vec3 local;
out vec3 n;
out vec4 attrs;
out float shore;
void main(){
  shore=shoreDistance;
  point=xyz;
  if(mode==1)point.y+=properties.z;
  local=point-target;
  local.y*=stretch;
  n=normal*vec3(1,1./stretch,1);
  attrs=properties;
  gl_Position=vec4(dot(local,right)*2./width,dot(local,up)*2./height,-dot(local,front)/farPlane,1.);
}`;

const fragment=`#version 300 es
precision highp float;
precision highp int;
in vec3 point;
in vec3 local;
in vec3 n;
in vec4 attrs;
in float shore;
uniform vec3 front;
uniform int mode;
uniform float height,selected;
uniform bool geology,showShade;
uniform highp sampler2D shade;
uniform mat3 lightView;
uniform float scale;
out vec4 pixel;
float hash(vec2 p){
  vec3 p3=fract(vec3(p.xyx)*.1031);
  p3+=dot(p3,p3.yzx+33.33);
  return fract((p3.x+p3.y)*p3.z);
}
float noise(vec2 p){
  vec2 a=floor(p),f=fract(p);
  f=f*f*(3.-2.*f);
  return mix(mix(hash(a),hash(a+vec2(1,0)),f.x),mix(hash(a+vec2(0,1)),hash(a+vec2(1,1)),f.x),f.y);
}
float fbm(vec2 p){
  mat2 m=mat2(1.62,1.24,-1.24,1.62);
  float f=0.;
  float a=.54;
  for(int i=0;i<4;++i){f+=a*noise(p);p=m*p+17.38;a*=.51;}
  return f;
}
float shadow(vec3 face){
  if(!showShade)return 1.;
  vec3 p=lightView*local;
  vec2 uv=p.xy/scale+.5;
  if(min(uv.x,uv.y)<.005||max(uv.x,uv.y)>.995)return 1.;
  vec2 stepUV=1./vec2(textureSize(shade,0));
  vec3 plane=lightView*face;
  vec2 slope=.5*plane.xy/(sign(plane.z)*max(.1,abs(plane.z))+.00001);
  vec2 origin=(floor(uv/stepUV)+.5)*stepUV;
  float lit=0.;
  for(int x=-1;x<2;x++)for(int y=-1;y<2;y++){
    vec2 tap=origin+stepUV*vec2(x,y);
    float d=texture(shade,tap).r;
    lit+=smoothstep(-.00015,.00015,d-.5+p.z/(scale*2.)-dot(slope,tap-uv)+.00045);
  }
  return mix(.51,1.,lit/9.);
}
vec3 material(int id){
  if(id==1)return vec3(.74,.59,.36);
  if(id==2)return vec3(.49,.38,.23);
  if(id==3)return vec3(.63,.51,.42);
  if(id==4)return vec3(.8,.77,.63);
  if(id==5)return vec3(.60,.46,.32);
  if(id==6)return vec3(.31,.36,.39);
  if(id==7)return vec3(.23,.47,.39);
  if(id==8)return vec3(.82,.48,.27);
  if(id==9)return vec3(.60,.56,.67);
  return vec3(.29,.29,.29);
}
void main(){
  if(mode==2){
    float d=floor(gl_FragCoord.z*16777215.);
    pixel=vec4(mod(d,256.),mod(floor(d/256.),256.),floor(d/65536.),floor(attrs.w+.5)+1.)/255.;
    return;
  }
  if(mode==3){pixel=vec4(1.);return;}
  float depth=attrs.z;
  if(mode==1 && depth<=0.)discard;
  vec3 face=normalize(cross(dFdx(local),dFdy(local)));
  vec3 light=normalize(vec3(-.83,.40,.48));
  float sunlight=shadow(face);
  vec3 col;
  if(mode==1){
    // 只调节水面的反射与透射颜色，不用纹理偏移高程、边界或水深。
    vec2 uv=point.xz;
    float waveScale=clamp(height/950.,1.,18.);
    vec2 ripple=uv*vec2(.11,.46)/waveScale;
    float waves=noise(ripple+noise(uv*.04/waveScale)*1.4);
    float flicker=fbm(ripple*1.67);
    float attenuation=1.-exp(-depth*.78);
    col=mix(vec3(.48,.67,.56),vec3(.07,.42,.44),attenuation);
    col=mix(col,vec3(.035,.225,.30),smoothstep(1.,7.,depth));
    float glint=pow(clamp(.5*waves+.5*flicker,0.,1.),8.);
    float sky=pow(1.-abs(front.y),2.);
    col+=vec3(.13,.21,.28)*sky+vec3(.09,.115,.13)*(flicker-.50)+vec3(.23,.31,.34)*glint;
    col=mix(col,vec3(.71,.78,.65),.29*(1.-smoothstep(.005,.11,depth)));
    col*=.46+.56*sunlight;
  } else {
    vec3 normal=normalize(n);
    if(normal.y*face.y<0.)face=-face;
    float rock=smoothstep(.24,.63,1.-abs(face.y));
    float wall=1.-smoothstep(.04,.33,abs(face.y));
    float steep=1.-smoothstep(.56,.94,normal.y);
    normal=normalize(mix(normal,face,max(rock*.85,wall)));
    float soil=attrs.y;
    int mat=int(floor(attrs.x+.5));
    float unit=clamp(height/1200.,.72,100.);
    vec2 coord=(point.xz+vec2(.73,.26)*point.y)/unit;
    float grain=fbm(coord*.55);
    float broad=fbm(coord*.012);
    float strata=fbm(vec2((point.x+point.z)*.012,point.y*.18)/unit);
    float bare=max(max(steep,rock),1.-smoothstep(.02,.4,soil));
    vec3 grass=mix(vec3(.205,.33,.235),vec3(.48,.54,.32),.36*broad+.35*grain+.29*clamp(soil*.44,0.,1.));
    vec3 sand=mix(vec3(.43,.41,.32),vec3(.78,.69,.48),.45*broad+.55*grain);
    vec3 stone=mix(vec3(.24,.25,.27),vec3(.83,.82,.76),.25*broad+.45*strata+.30*grain);
    float bank=(1.-smoothstep(.2,10.+14.*broad,shore))*.9;
    float alluvium=(1.-smoothstep(.0,1.5,abs(attrs.x-1.)))*(.14+.22*broad);
    vec3 ground=mix(grass,sand,max(bank,alluvium));
    ground=mix(ground,stone,bare);
    ground*=.84+.21*grain+.10*broad;
    if(geology)ground=material(mat)*(.88+.24*grain);
    if(!geology && normal.y<-.1)ground=stone*.76;
    vec3 shadeNormal=normalize(mix(normal,face,.19)*vec3(1.,.55,1.));
    float diffuse=.36+.98*max(0.,dot(shadeNormal,light))+.18*max(0.,normal.y);
    float edge=1.-smoothstep(.02,2.,shore);
    col=ground*diffuse*sunlight*(1.-.29*edge);
    col+=vec3(.035,.06,.09)*(1.-max(0.,dot(normal,light)));
    if(abs(selected-attrs.w)<.2)col+=vec3(.045,.037,.012);
  }
  float haze=clamp(-dot(local,front)/height*.16,0.,.30);
  pixel=vec4(mix(col,vec3(.55,.72,.79),haze),1.);
}`;

const rad=Math.PI/180;
const clamp=(v,min,max)=>Math.max(min,Math.min(max,v));

// 只用于湿岸材质渐变，取到实测水边的平面距离。无水哨值和分类号不能充当距离。
function shoreDistances({meta,data}) {
  const cells=new Map(),out=new Float32Array(meta.vertices);
  function key(i,dx=0,dz=0) {
    return (Math.floor(data[i]/24)+dx)*65536+Math.floor(data[i+2]/24)+dz;
  }
  for(let i=0;i<data.length;i+=10) if(data[i+8]===0) {
    const k=key(i);
    if(!cells.has(k)) cells.set(k,[]);
    cells.get(k).push(i);
  }
  for(let i=0;i<data.length;i+=10) {
    let sq=24*24;
    if(data[i+8]>=0) continue;
    for(let dx=-1;dx<=1;dx++) for(let dz=-1;dz<=1;dz++) {
      const ids=cells.get(key(i,dx,dz));
      if(ids) for(const j of ids) sq=Math.min(sq,(data[i]-data[j])**2+(data[i+2]-data[j+2])**2);
    }
    out[i/10]=Math.sqrt(sq);
  }
  return out;
}
function axes(yaw,pitch) {
  const sa=Math.sin(yaw*rad),ca=Math.cos(yaw*rad),sb=Math.sin(pitch*rad),cb=Math.cos(pitch*rad);
  return [[ca,0,-sa],[-sa*sb,cb,-ca*sb],[sa*cb,sb,ca*cb]];
}
export function decode(buffer) {
  const dv=new DataView(buffer);
  if(dv.getUint32(0)!==0x4e334431) throw Error("视图头不符");
  const start=dv.getUint32(4,true)+8;
  const meta=JSON.parse(new TextDecoder().decode(new Uint8Array(buffer,8,start-8)));
  const {vertices,ground,wet}=meta;
  if(!vertices||!ground||ground%3||wet%3||start+(vertices*10+ground+wet)*4!==buffer.byteLength)
    throw Error("场景三角网截断");
  return {meta,data:new Float32Array(buffer,start,vertices*10),indices:new Uint32Array(buffer,start+vertices*40)};
}

export class Terrain {
  constructor(canvas,events) {
    this.canvas=canvas;
    this.events=events;
    const gl=this.gl=canvas.getContext("webgl2",{premultipliedAlpha:false,antialias:true,alpha:true});
    if(!gl) throw Error("此视口未启用 WebGL 2，请在支持 WebGL 2 的浏览器中打开同一链接");
    const program=this.program=gl.createProgram();
    for(const [kind,text] of [[gl.VERTEX_SHADER,vertex],[gl.FRAGMENT_SHADER,fragment]]) {
      const shader=gl.createShader(kind);
      gl.shaderSource(shader,text);gl.compileShader(shader);
      if(!gl.getShaderParameter(shader,gl.COMPILE_STATUS)) throw Error(gl.getShaderInfoLog(shader));
      gl.attachShader(program,shader);
      gl.deleteShader(shader);
    }
    gl.linkProgram(program);
    if(!gl.getProgramParameter(program,gl.LINK_STATUS)) throw Error(gl.getProgramInfoLog(program));
    gl.useProgram(program);
    this.u={};
    for(const key of "target right up front width height farPlane stretch mode selected geology showShade shade lightView scale".split(" "))
      this.u[key]=gl.getUniformLocation(program,key);
    this.shadow=gl.createTexture(); this.frame=gl.createFramebuffer();
    gl.bindTexture(gl.TEXTURE_2D,this.shadow);
    gl.texImage2D(gl.TEXTURE_2D,0,gl.DEPTH_COMPONENT24,1536,1536,0,gl.DEPTH_COMPONENT,gl.UNSIGNED_INT,null);
    gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MAG_FILTER,gl.NEAREST);
    gl.bindFramebuffer(gl.FRAMEBUFFER,this.frame);
    gl.framebufferTexture2D(gl.FRAMEBUFFER,gl.DEPTH_ATTACHMENT,gl.TEXTURE_2D,this.shadow,0);
    gl.drawBuffers([gl.NONE]);gl.readBuffer(gl.NONE);
    gl.bindFramebuffer(gl.FRAMEBUFFER,null);
    this.vbo=gl.createBuffer(); this.ebo=gl.createBuffer();this.shore=gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER,this.vbo);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,this.ebo);
    for(const [index,count,offset] of [[0,3,0],[1,3,12],[2,4,24]]) {
      gl.enableVertexAttribArray(index);
      gl.vertexAttribPointer(index,count,gl.FLOAT,false,40,offset);
    }
    gl.enable(gl.DEPTH_TEST);gl.depthFunc(gl.LEQUAL);
    this.water=true;this.geology=false;this.stretch=1;this.selected=-1;
    this.bind();
    new ResizeObserver(()=>this.schedule()).observe(canvas);
  }
  install(mesh,pose) {
    const {gl}=this;
    this.meta=mesh.meta;
    gl.bindBuffer(gl.ARRAY_BUFFER,this.vbo);
    gl.bufferData(gl.ARRAY_BUFFER,mesh.data,gl.STATIC_DRAW);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER,mesh.indices,gl.STATIC_DRAW);
    if(mesh.meta.probe) {
      gl.bindBuffer(gl.ARRAY_BUFFER,this.shore);
      gl.bufferData(gl.ARRAY_BUFFER,shoreDistances(mesh),gl.STATIC_DRAW);
      gl.enableVertexAttribArray(3);
      gl.vertexAttribPointer(3,1,gl.FLOAT,false,4,0);
    } else {
      gl.disableVertexAttribArray(3);
      gl.vertexAttrib1f(3,24);
    }
    gl.bindBuffer(gl.ARRAY_BUFFER,this.vbo);
    if(gl.getError()!==gl.NO_ERROR) throw Error("显存不足，无法显示此三维网格");
    let x0=Infinity,x1=-Infinity,y0=Infinity,y1=-Infinity,z0=Infinity,z1=-Infinity;
    const d=mesh.data;
    for(let i=0;i<d.length;i+=10){
      x0=Math.min(x0,d[i]);x1=Math.max(x1,d[i]);
      y0=Math.min(y0,d[i+1]);y1=Math.max(y1,d[i+1]);
      z0=Math.min(z0,d[i+2]);z1=Math.max(z1,d[i+2]);
    }
    const ratio=this.canvas.clientWidth/Math.max(1,this.canvas.clientHeight);
    const size=this.size=Math.max(x1-x0,z1-z0,y1-y0);
    const probe=mesh.meta.probe;
    const target=probe?[probe.x,probe.y,probe.z]:[(x0+x1)*.5,(y0+y1)*.5,(z0+z1)*.5];
    const span=probe ? pose.view/Math.min(1,ratio) : size*1.17/Math.min(1.08,ratio);
    this.home={target,span,pitch:probe?pose.pitch:mesh.meta.islands?43:34,yaw:probe?pose.yaw:-18};
    this.windowSpan=probe?pose.view:0;
    this.camera=structuredClone(this.home);
    this.shadowDirty=true;
    this.schedule();
  }
  project(x,y,z) {
    const c=this.camera,basis=axes(c.yaw,c.pitch);
    const v=[x-c.target[0],(y-c.target[1])*this.stretch,z-c.target[2]];
    const dot=a=>a[0]*v[0]+a[1]*v[1]+a[2]*v[2];
    const scale=this.canvas.clientHeight/c.span;
    return [this.canvas.clientWidth/2+dot(basis[0])*scale,this.canvas.clientHeight/2-dot(basis[1])*scale];
  }
  release() {
    this.meta=null;
    this.gl.bufferData(this.gl.ARRAY_BUFFER,0,this.gl.STATIC_DRAW);
    this.gl.bufferData(this.gl.ELEMENT_ARRAY_BUFFER,0,this.gl.STATIC_DRAW);
  }
  schedule() {
    if(!this.meta || this.queued) return;
    this.queued=requestAnimationFrame(()=>{this.queued=0;this.render();});
  }
  render(pick=null) {
    if(!this.meta||!this.canvas.clientWidth) return;
    const {gl,canvas,u,meta,camera:c}=this;
    const scale=Math.min(devicePixelRatio,1.7,1900/canvas.clientWidth);
    const width=Math.round(canvas.clientWidth*scale),height=Math.round(canvas.clientHeight*scale);
    if(width!==canvas.width||height!==canvas.height){canvas.width=width;canvas.height=height;}
    const ratio=width/height;
    const basis=(a,w,h,d)=>{
      gl.uniform3fv(u.right,a[0]);gl.uniform3fv(u.up,a[1]);gl.uniform3fv(u.front,a[2]);
      gl.uniform1f(u.width,w);gl.uniform1f(u.height,h);gl.uniform1f(u.farPlane,d);
    };
    const draw=(mode,len,offset=0)=>{
      gl.uniform1i(u.mode,mode);gl.drawElements(gl.TRIANGLES,len,gl.UNSIGNED_INT,offset*4);
    };
    gl.uniform3fv(u.target,c.target);
    gl.uniform1f(u.stretch,this.stretch);
    gl.uniform1f(u.selected,this.selected);
    gl.uniform1i(u.geology,this.geology);
    const shadows=meta.ground<4500000;
    if(this.shadowDirty&&shadows&&!pick) {
      const light=axes(-60,23),range=this.size*1.65;
      gl.bindFramebuffer(gl.FRAMEBUFFER,this.frame);
      gl.bindTexture(gl.TEXTURE_2D,null);
      gl.viewport(0,0,1536,1536);
      gl.clear(gl.DEPTH_BUFFER_BIT);
      basis(light,range,range,range);
      gl.uniformMatrix3fv(u.lightView,false,light[0].flatMap((_,i)=>light.map(v=>v[i])));
      gl.uniform1f(u.scale,range);
      draw(3,meta.ground);
      gl.bindFramebuffer(gl.FRAMEBUFFER,null);
      this.shadowDirty=false;
    }
    gl.bindTexture(gl.TEXTURE_2D,this.shadow);
    gl.uniform1i(u.showShade,shadows);
    const vectors=axes(c.yaw,c.pitch), farPlane=this.size*2*this.stretch;
    if(this.windowSpan && c.pitch>15) {
      const sa=Math.abs(Math.sin(c.yaw*rad)),ca=Math.abs(Math.cos(c.yaw*rad)), invSin=1/Math.sin(c.pitch*rad);
      const fit=1.85*this.windowSpan/Math.max(ratio*ca+sa*invSin,ratio*sa+ca*invSin);
      c.span=Math.min(fit,c.span);
    }
    basis(vectors,c.span*ratio,c.span,farPlane);
    gl.viewport(0,0,width,height);
    gl.clearColor(0,0,0,0);
    if(pick) {
      const x=Math.floor(pick.x*scale),y=height-1-Math.floor(pick.y*scale);
      const px=new Uint8Array(4);
      gl.enable(gl.SCISSOR_TEST);gl.scissor(x,y,1,1);
      gl.clear(gl.DEPTH_BUFFER_BIT|gl.COLOR_BUFFER_BIT); draw(2,meta.ground);
      gl.readPixels(x,y,1,1,gl.RGBA,gl.UNSIGNED_BYTE,px);
      gl.disable(gl.SCISSOR_TEST);
      this.schedule();
      if(!px[3]) return;
      const dist=(1-(px[0]+px[1]*256+px[2]*65536)/16777215*2)*farPlane;
      const xyz=c.target.map((v,i)=>v+((x+.5-width/2)/height*c.span*vectors[0][i]+
        (y+.5-height/2)/height*c.span*vectors[1][i]+dist*vectors[2][i])/(i===1?this.stretch:1));
      return {id:px[3]-1,x:xyz[0],z:xyz[2]};
    }
    gl.clear(gl.DEPTH_BUFFER_BIT|gl.COLOR_BUFFER_BIT);
    draw(0,meta.ground);
    if(this.water && meta.wet) draw(1,meta.wet,meta.ground);
    this.events.frame(c);
  }
  zoom(factor) {
    this.camera.span=clamp(this.camera.span*factor,this.home.span*.07,this.home.span*2.5);
    this.schedule();
  }
  bind() {
    const el=this.canvas,held=new Map();
    let moved,start;
    const length=()=>{const [a,b]=held.values();return Math.hypot(a.clientX-b.clientX,a.clientY-b.clientY);};
    el.oncontextmenu=e=>e.preventDefault();
    el.onpointerdown=e=>{
      if(!this.meta) return;
      el.setPointerCapture(e.pointerId);
      held.set(e.pointerId,e);
      moved=held.size>1;
      start=e;
    };
    el.onpointermove=e=>{
      const prev=held.get(e.pointerId);
      if(!prev||!this.meta) return;
      const before=held.size===2?length():0;
      held.set(e.pointerId,e);
      if(before){this.zoom(before/Math.max(.1,length()));return;}
      if(!moved && Math.hypot(e.clientX-start.clientX,e.clientY-start.clientY)<3)return;
      moved=true;
      const dx=e.clientX-prev.clientX,dy=e.clientY-prev.clientY;
      const c=this.camera;
      if(e.buttons===2 || e.shiftKey) {
        const [right,up]=axes(c.yaw,c.pitch);
        c.target=c.target.map((v,i)=>v+(-dx*right[i]+dy*up[i])*c.span/el.clientHeight);
        this.shadowDirty=true;
      } else {
        c.yaw=(c.yaw-dx*.38)%360;c.pitch=clamp(c.pitch+dy*.33,-80,89.9);
      }
      this.schedule();
    };
    el.onpointercancel=e=>held.delete(e.pointerId);
    el.onpointerup=e=>{
      if(!held.delete(e.pointerId)||!this.meta)return;
      if(!moved) {
        const point=this.render({x:e.offsetX,y:e.offsetY});
        if(point)this.events.pick(point);
      }
    };
    el.onwheel=e=>{
      if(!this.meta)return;
      e.preventDefault();
      this.zoom(Math.exp(clamp(e.deltaY,-240,240)*.0018));
    };
  }
}
