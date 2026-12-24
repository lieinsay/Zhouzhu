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
uniform bool geology,showShade,sculpted;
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
uniform int layer;
uniform int metric;
uniform vec2 islandStats[128];
uniform vec3 region;
uniform bool outline;
uniform float farPlane;
uniform highp sampler2D nearColor,nearDepth;
// 按同一条正交视线定位精细点。局部无覆盖时显示整岛，外圈只混合颜色。
float localWeight(){
  if(layer!=2)return 0.;
  float z=texelFetch(nearDepth,ivec2(gl_FragCoord.xy),0).r;
  if(z>=1.)return 0.;
  float delta=(gl_FragCoord.z-z)*2.*farPlane;
  if(delta<0. && (n.y<0. || -delta>max(20.,region.z*.08)))return 0.;
  vec2 d=abs(point.xz+delta*front.xz-region.xy);
  return 1.-smoothstep(.88,1.,max(d.x,d.y)/region.z);
}
void main(){
  if(mode==2){
    float d=floor(gl_FragCoord.z*16777215.);
    pixel=vec4(mod(d,256.),mod(floor(d/256.),256.),floor(d/65536.),floor(attrs.w+.5)+1.)/255.;
    if(localWeight()>.5)pixel=texelFetch(nearColor,ivec2(gl_FragCoord.xy),0);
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
    if(sculpted ? dot(normal,face)<0. : normal.y*face.y<0.)face=-face;
    float rock=smoothstep(.24,.63,1.-abs(face.y));
    float wall=1.-smoothstep(.04,.33,abs(face.y));
    float steep=1.-smoothstep(.56,.94,normal.y);
    float blend=sculpted && normal.y<-.1 ? max(.24*rock,.29*wall) : max(rock*.85,wall);
    normal=normalize(mix(normal,face,blend));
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
    if(sculpted && wall>.0){
      // 陡壁用连续岩面法线，避免封边各层的插值法线在同一高度突然翻转。
      vec2 plane=vec2(dot(point.xz,vec2(.78,.63)),point.y);
      vec2 fissure=vec2(fbm(plane*vec2(.014,.004)),fbm(plane*vec2(.006,.019)+8.))-.5;
      vec3 relief=normalize(face+vec3(face.z*fissure.x,fissure.y*.62,-face.x*fissure.x));
      normal=normalize(mix(normal,relief,wall));
    }
    if(!geology && normal.y<-.1 && !sculpted)ground=stone*.76;
    if(!geology && sculpted)ground=mix(ground,stone*.76,1.-smoothstep(-.42,.14,normal.y));
    vec3 shadeNormal=normalize(mix(normal,face,.19)*vec3(1.,.55,1.));
    float diffuse=.36+.98*max(0.,dot(shadeNormal,light))+.18*max(0.,normal.y);
    float edge=1.-smoothstep(.02,2.,shore);
    col=ground*diffuse*sunlight*(1.-.29*edge);
    col+=vec3(.035,.06,.09)*(1.-max(0.,dot(normal,light)));
    if(abs(selected-attrs.w)<.2)col+=vec3(.045,.037,.012);
  }
  float haze=clamp(-dot(local,front)/height*.16,0.,.30);
  if(metric>0){
    vec2 info=islandStats[clamp(int(attrs.w+.5),0,127)];
    float t=metric==1?point.y/3000.:metric==2?acos(clamp(abs(face.y),0.,1.))/1.5707963:
      metric==3?max(0.,attrs.y)/3.:metric==4?max(0.,depth)/5.:metric==5?info.x/4000.:info.y;
    t=clamp(t,0.,1.);
    vec3 mid=vec3(.255,.725,.68);
    vec3 tint=t<.5?mix(vec3(.137,.278,.475),mid,t*2.):mix(mid,vec3(1.,.89,.6),t*2.-1.);
    if(metric==4 && (mode!=1||depth<=0.))tint=vec3(.32,.36,.37);
    col=tint*(.67+.33*max(0.,dot(face,light)));
  }
  pixel=vec4(mix(col,vec3(.55,.72,.79),haze),1.);
  float weight=localWeight();
  if(weight>0.)pixel=mix(pixel,texelFetch(nearColor,ivec2(gl_FragCoord.xy),0),weight);
  if(outline && layer!=1 && n.y>=0.){
    vec2 d=abs(point.xz-region.xy);
    float edge=max(d.x,d.y)-region.z;
    float px=max(fwidth(edge),.001);
    pixel.rgb=mix(pixel.rgb,vec3(1.,.84,.46),1.-smoothstep(.65,1.65,abs(edge)/px));
  }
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
// 整岛索引本身按相邻地形排列。只记录连续三角形的包围盒，保留原拓扑和绘制次序。
function batches({data,indices},start,count,water) {
  const blocks=[];
  for(let i=start;i<start+count;i+=6144) {
    const end=Math.min(start+count,i+6144);
    let x0=Infinity,y0=Infinity,z0=Infinity,x1=-Infinity,y1=-Infinity,z1=-Infinity;
    for(let j=i;j<end;j++){
      const k=indices[j]*10,x=data[k],y=data[k+1]+(water?data[k+8]:0),z=data[k+2];
      x0=Math.min(x,x0);x1=Math.max(x,x1);
      y0=Math.min(y,y0);y1=Math.max(y,y1);
      z0=Math.min(z,z0);z1=Math.max(z,z1);
    }
    blocks.push({start:i,end,x:(x0+x1)/2,y:(y0+y1)/2,z:(z0+z1)/2,rx:(x1-x0)/2,ry:(y1-y0)/2,rz:(z1-z0)/2});
  }
  return blocks;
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
    for(const key of "target right up front width height farPlane stretch mode selected geology showShade shade lightView scale layer region outline nearColor nearDepth sculpted metric islandStats".split(" "))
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
    gl.uniform1i(this.u.nearColor,1);gl.uniform1i(this.u.nearDepth,2);
    gl.enable(gl.DEPTH_TEST);gl.depthFunc(gl.LEQUAL);
    this.water=true;this.geology=false;this.stretch=1;this.selected=-1;
    this.bind();
    new ResizeObserver(()=>this.schedule()).observe(canvas);
  }
  upload(mesh) {
    const {gl}=this;
    const gpu={vao:gl.createVertexArray(),vertices:gl.createBuffer(),indices:gl.createBuffer(),meta:mesh.meta};
    gl.bindVertexArray(gpu.vao);
    gl.bindBuffer(gl.ARRAY_BUFFER,gpu.vertices);
    gl.bufferData(gl.ARRAY_BUFFER,mesh.data,gl.STATIC_DRAW);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,gpu.indices);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER,mesh.indices,gl.STATIC_DRAW);
    for(const [index,count,offset] of [[0,3,0],[1,3,12],[2,4,24]]) {
      gl.enableVertexAttribArray(index);
      gl.vertexAttribPointer(index,count,gl.FLOAT,false,40,offset);
    }
    if(mesh.meta.probe) {
      gpu.shore=gl.createBuffer();
      gl.bindBuffer(gl.ARRAY_BUFFER,gpu.shore);
      gl.bufferData(gl.ARRAY_BUFFER,shoreDistances(mesh),gl.STATIC_DRAW);
      gl.enableVertexAttribArray(3);
      gl.vertexAttribPointer(3,1,gl.FLOAT,false,4,0);
    } else gl.vertexAttrib1f(3,24);
    gl.bindVertexArray(null);
    if(gl.getError()!==gl.NO_ERROR) {
      this.dispose(gpu);
      throw Error("显存不足，无法显示此三维网格");
    }
    return gpu;
  }
  dispose(gpu) {
    if(!gpu)return;
    const {gl}=this;
    gl.deleteVertexArray(gpu.vao);
    gl.deleteBuffer(gpu.vertices);gl.deleteBuffer(gpu.indices);
    if(gpu.shore)gl.deleteBuffer(gpu.shore);
  }
  setDetail(mesh,region) {
    const next=mesh ? {...this.upload(mesh),...region} : null;
    if(next) {
      try { this.detailTarget(this.canvas.width,this.canvas.height); }
      catch(e) { this.dispose(next);throw e; }
    } else this.freeTarget();
    this.dispose(this.detail);
    this.detail=next;
    this.schedule();
  }
  install(mesh) {
    const base=this.upload(mesh);
    const {ground,wet,islands}=mesh.meta;
    if(!islands && ground>750000) {
      base.blocks=[batches(mesh,0,ground,false),batches(mesh,ground,wet,true)];
    }
    this.release();
    this.base=base;
    this.meta=mesh.meta;
    const stats=new Float32Array(256);
    for(const r of this.meta.islands??[this.meta]) {
      stats[2*r.id]=r.rain;
      stats[2*r.id+1]=r.age;
    }
    this.gl.uniform2fv(this.u.islandStats,stats);
    let x0=Infinity,x1=-Infinity,y0=Infinity,y1=-Infinity,z0=Infinity,z1=-Infinity;
    const d=mesh.data;
    for(let i=0;i<d.length;i+=10){
      x0=Math.min(x0,d[i]);x1=Math.max(x1,d[i]);
      y0=Math.min(y0,d[i+1]);y1=Math.max(y1,d[i+1]);
      z0=Math.min(z0,d[i+2]);z1=Math.max(z1,d[i+2]);
    }
    const ratio=this.canvas.clientWidth/Math.max(1,this.canvas.clientHeight);
    const size=this.size=Math.max(x1-x0,z1-z0,y1-y0);
    const target=[(x0+x1)*.5,(y0+y1)*.5,(z0+z1)*.5];
    const span=size*1.17/Math.min(1.08,ratio);
    this.home={target,span,pitch:mesh.meta.islands?43:34,yaw:-18};
    this.bounds={x0,x1,z0,z1};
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
    this.cancelGesture();
    this.dispose(this.base);this.dispose(this.detail);
    this.base=this.detail=null;
    this.anchor=null;
    this.meta=null;
    this.freeTarget();
  }
  freeTarget() {
    const {gl,offscreen}=this;
    if(!offscreen)return;
    gl.deleteTexture(offscreen.color);gl.deleteTexture(offscreen.depth);
    gl.deleteFramebuffer(offscreen.frame);
    this.offscreen=null;
  }
  detailTarget(width,height) {
    if(this.offscreen?.width===width&&this.offscreen.height===height)return this.offscreen;
    this.freeTarget();
    const {gl}=this;
    const frame=gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER,frame);
    const attach=(format,slot)=>{
      const texture=gl.createTexture();
      gl.bindTexture(gl.TEXTURE_2D,texture);
      gl.texStorage2D(gl.TEXTURE_2D,1,format,width,height);
      gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.NEAREST);
      gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MAG_FILTER,gl.NEAREST);
      gl.framebufferTexture2D(gl.FRAMEBUFFER,slot,gl.TEXTURE_2D,texture,0);
      gl.bindTexture(gl.TEXTURE_2D,null);
      return texture;
    };
    this.offscreen={frame,width,height,color:attach(gl.RGBA8,gl.COLOR_ATTACHMENT0),depth:attach(gl.DEPTH_COMPONENT24,gl.DEPTH_ATTACHMENT)};
    const ok=gl.checkFramebufferStatus(gl.FRAMEBUFFER)===gl.FRAMEBUFFER_COMPLETE;
    gl.bindFramebuffer(gl.FRAMEBUFFER,null);
    if(!ok) { this.freeTarget(); throw Error("无法分配近景画面"); }
    return this.offscreen;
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
    gl.uniform1i(u.sculpted,(meta.islands?.[0]??meta).rimProfile==="RIM1");
    gl.uniform1i(u.metric,this.metric??0);
    gl.bindVertexArray(this.base.vao);
    gl.uniform1i(u.layer,0);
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
    basis(vectors,c.span*ratio,c.span,farPlane);
    gl.viewport(0,0,width,height);
    gl.clearColor(0,0,0,0);
    let x,y;
    if(pick) {
      x=clamp(Math.floor(pick.x*scale),0,width-1);
      y=clamp(height-1-Math.floor(pick.y*scale),0,height-1);
      gl.enable(gl.SCISSOR_TEST);gl.scissor(x,y,1,1);
    }
    const outside=(b,v,extent)=>Math.abs((b.x-c.target[0])*v[0]+(b.y-c.target[1])*v[1]*this.stretch+(b.z-c.target[2])*v[2])
      >extent+Math.abs(v[0])*b.rx+Math.abs(v[1])*b.ry*this.stretch+Math.abs(v[2])*b.rz+1;
    const visible=(gpu,mode,len,offset=0)=>{
      if(!gpu.blocks || c.span>this.size*.4) return draw(mode,len,offset);
      let start=-1,end=0;
      for(const b of gpu.blocks[mode===1?1:0]) {
        if(outside(b,vectors[0],c.span*ratio/2)||outside(b,vectors[1],c.span/2))continue;
        if(start<0 || end!==b.start) {
          if(start>=0)draw(mode,end-start,start);
          start=b.start;
        }
        end=b.end;
      }
      if(start>=0)draw(mode,end-start,start);
    };
    const paint=(gpu,layer)=>{
      gl.bindVertexArray(gpu.vao);
      gl.uniform1i(u.layer,layer);
      gl.clear(gl.COLOR_BUFFER_BIT|gl.DEPTH_BUFFER_BIT);
      const {ground,wet}=gpu.meta;
      visible(gpu,pick?2:0,ground);
      if(!pick && this.water && wet)visible(gpu,1,wet,ground);
    };
    const detail=this.detail;
    const useDetail=detail && c.span<=Math.max(2000,detail.span*8);
    gl.uniform1i(u.outline,!!detail&&!!this.outline);
    if(detail)gl.uniform3f(u.region,detail.x,detail.z,detail.span);
    if(useDetail) {
      const target=this.detailTarget(width,height);
      gl.bindFramebuffer(gl.FRAMEBUFFER,target.frame);
      gl.bindTexture(gl.TEXTURE_2D,this.shadow);
      paint(detail,1);
      gl.bindFramebuffer(gl.FRAMEBUFFER,null);
      gl.activeTexture(gl.TEXTURE1);gl.bindTexture(gl.TEXTURE_2D,target.color);
      gl.activeTexture(gl.TEXTURE2);gl.bindTexture(gl.TEXTURE_2D,target.depth);
      gl.activeTexture(gl.TEXTURE0);
    }
    paint(this.base,useDetail?2:0);
    if(useDetail) {
      gl.activeTexture(gl.TEXTURE1);gl.bindTexture(gl.TEXTURE_2D,null);
      gl.activeTexture(gl.TEXTURE2);gl.bindTexture(gl.TEXTURE_2D,null);
      gl.activeTexture(gl.TEXTURE0);
    }
    if(pick) {
      const px=new Uint8Array(4);
      gl.readPixels(x,y,1,1,gl.RGBA,gl.UNSIGNED_BYTE,px);
      gl.disable(gl.SCISSOR_TEST);
      this.schedule();
      if(!px[3]) return;
      const dist=(1-(px[0]+px[1]*256+px[2]*65536)/16777215*2)*farPlane;
      const xyz=c.target.map((v,i)=>v+((x+.5-width/2)/height*c.span*vectors[0][i]+
        (y+.5-height/2)/height*c.span*vectors[1][i]+dist*vectors[2][i])/(i===1?this.stretch:1));
      return {id:px[3]-1,x:xyz[0],y:xyz[1],z:xyz[2]};
    }
    this.events.frame(c);
  }
  reset() {
    this.events.turn?.();
    this.camera=structuredClone(this.home);
    this.anchor=null;
    this.shadowDirty=true;
    this.schedule();
  }
  orient(pitch) {
    if(!this.meta)return;
    this.events.turn?.();
    this.camera.pitch=pitch;
    if(pitch===90)this.camera.yaw=0;
    this.anchor=null;
    this.schedule();
  }
  focus(xyz) {
    if(!this.meta)return;
    if(!xyz) {
      const hit=this.render({x:this.canvas.clientWidth/2,y:this.canvas.clientHeight/2});
      if(!hit)return;
      xyz=[hit.x,hit.y,hit.z];
    }
    const c=this.camera;
    c.target=xyz.slice();
    c.span=Math.max(this.minSpan(),Math.min(c.span*.5,this.meta.islands?this.home.span*.25:1000));
    this.anchor=null;
    this.shadowDirty=true;
    this.schedule();
  }
  minSpan() { return this.meta.islands ? Math.min(200,this.home.span*.01) : 8; }
  pan(dx,dy,pinch=false) {
    if(!pinch)this.events.turn?.();
    const c=this.camera;
    const [right,up,front]=axes(c.yaw,c.pitch);
    // 俯看时平移在地面上，平视时改用屏幕平面。
    const horizontal=!this.meta.islands&&front[1]>.25 ? up[1]/front[1] : 0;
    c.target=c.target.map((v,i)=>v+(-dx*right[i]+dy*(up[i]-horizontal*front[i]))*c.span/this.canvas.clientHeight);
    this.anchor=null;
    this.shadowDirty=true;
    this.schedule();
  }
  zoom(factor,x=this.canvas.clientWidth/2,y=this.canvas.clientHeight/2) {
    const c=this.camera;
    const span=clamp(c.span*factor,this.minSpan(),Math.max(this.home.span*2.5,this.exitSpan??0));
    if(span===c.span)return;
    // 优先锚定指针下的真实地表。指向空白时保持目标平面上的位置。
    const a=this.anchor;
    if(!a || a.camera!==c || Math.hypot(a.x-x,a.y-y)>6 || performance.now()-a.time>450)
      this.anchor={x,y,camera:c,point:this.render({x,y})};
    const p=this.anchor.point;
    this.anchor.time=performance.now();
    const [right,up]=axes(c.yaw,c.pitch);
    const dx=x-this.canvas.clientWidth*.5,dy=this.canvas.clientHeight*.5-y;
    const fixed=p?[p.x,p.y,p.z]:c.target.map((v,i)=>v+(dx*right[i]+dy*up[i])*c.span/this.canvas.clientHeight);
    c.target=fixed.map((v,i)=>v+(c.target[i]-v)*span/c.span);
    this.shadowDirty=true;
    c.span=span;
    this.events.zoom?.(factor,p,c);
    this.schedule();
  }
  bind() {
    const el=this.canvas,held=new Map();
    let moved,start,tap;
    const pair=()=>{
      const [a,b]=held.values();
      return {x:(a.offsetX+b.offsetX)/2,y:(a.offsetY+b.offsetY)/2,
        distance:Math.max(1,Math.hypot(a.clientX-b.clientX,a.clientY-b.clientY))};
    };
    const cancel=()=>{held.clear();tap=null;this.anchor=null;el.style.cursor="";};
    this.cancelGesture=cancel;
    window.addEventListener("blur",cancel);
    el.oncontextmenu=el.onauxclick=e=>e.preventDefault();
    el.onpointerdown=e=>{
      if(!this.meta || e.button>2 || held.size>=2)return;
      e.preventDefault();
      el.focus({preventScroll:true});
      this.anchor=null;
      el.setPointerCapture(e.pointerId);
      held.set(e.pointerId,e);
      moved=held.size>1;
      if(moved || e.button!==0 || e.shiftKey)tap=null;
      start=e;
      el.style.cursor=e.button!==0 || e.shiftKey || moved?"move":"grabbing";
    };
    el.onpointermove=e=>{
      const prev=held.get(e.pointerId);
      if(!prev||!this.meta)return;
      const before=held.size===2?pair():null;
      held.set(e.pointerId,e);
      if(before) {
        const after=pair();
        if(Math.abs(after.distance-before.distance)>.01)this.zoom(before.distance/after.distance,before.x,before.y);
        this.pan(after.x-before.x,after.y-before.y,true);
        return;
      }
      if(!moved && Math.hypot(e.clientX-start.clientX,e.clientY-start.clientY)<3)return;
      moved=true;tap=null;
      const dx=e.clientX-prev.clientX,dy=e.clientY-prev.clientY;
      if((e.buttons&6) || start.button!==0 || e.shiftKey)return this.pan(dx,dy);
      this.events.turn?.();
      const c=this.camera;
      c.yaw=(c.yaw-dx*.38)%360;
      c.pitch=clamp(c.pitch+dy*.33,-90,90);
      this.schedule();
    };
    el.onpointercancel=cancel;
    el.onlostpointercapture=e=>{if(held.has(e.pointerId))cancel();};
    el.onpointerup=e=>{
      if(!held.delete(e.pointerId)||!this.meta)return;
      if(!held.size)el.style.cursor="";
      if(moved||e.button!==0||e.shiftKey||start.button!==0)return;
      const x=e.offsetX,y=e.offsetY;
      const point=this.render({x,y});
      if(!point){tap=null;return;}
      const twice=tap && e.timeStamp-tap.time<400 && Math.hypot(x-tap.x,y-tap.y)<9;
      if(twice) {
        this.focus([point.x,point.y,point.z]);
        tap=null;
      } else {
        this.events.pick(point);
        tap={time:e.timeStamp,x,y};
      }
    };
    el.onwheel=e=>{
      if(!this.meta)return;
      e.preventDefault();
      this.zoom(Math.exp(clamp(e.deltaY*(e.deltaMode?16:1),-240,240)*.0018),e.offsetX,e.offsetY);
    };
    el.onkeydown=e=>{
      if(!this.meta||e.ctrlKey||e.altKey||e.metaKey)return;
      const key=e.key.toLowerCase(),step=e.shiftKey?120:45;
      const dx=Number(["a","arrowleft"].includes(key))-Number(["d","arrowright"].includes(key));
      const dy=Number(["w","arrowup"].includes(key))-Number(["s","arrowdown"].includes(key));
      if(dx||dy)this.pan(dx*step,dy*step);
      else if(key==="home"||key==="r")this.reset();
      else if(key==="f")this.events.focusSelection();
      else if(key==="+"||key==="=")this.zoom(.75);
      else if(key==="-")this.zoom(1/.75);
      else if(["t","v","b"].includes(key))this.orient({t:90,v:0,b:-50}[key]);
      else return;
      e.preventDefault();
    };
  }
}
