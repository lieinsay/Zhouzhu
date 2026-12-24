import {clamp, longitude, nearest, wrap} from "./planet.mjs";
import {colorIndex, colorTable, layerData, layers} from "./layers.mjs";
import {makeSurface, paintSphere} from "./surface.mjs";
import {distance,regionColors} from "./recipe.mjs";

const deg = Math.PI / 180, tau = Math.PI * 2;
export const home = () => ({lat:15,lon:8,zoom:1});
export const defaults = () => ({
  markers:true, atmosphere:true, clouds:true, grid:false, plates:false, streams:false, contours:false, opacity:.95
});

function vector(lat,lon) {
  const c = Math.cos(lat*deg);
  return [c*Math.sin(lon*deg), Math.sin(lat*deg), c*Math.cos(lon*deg)];
}

export function backdrop(canvas) {
  const rect=canvas.getBoundingClientRect(), ratio=Math.min(devicePixelRatio,2);
  const w=rect.width, h=rect.height;
  canvas.width=w*ratio;
  canvas.height=h*ratio;
  const ctx=canvas.getContext("2d");
  ctx.scale(ratio,ratio);
  let n=2369;
  function rand() { n=Math.imul(16807,n)>>>0; return n/4294967296; }
  for(let i=0;i<w*h/480;i++) {
    const x=rand()*w, y=rand()*h, size=.3+rand()**7*.98;
    ctx.fillStyle=i%7 ? "#bfddf9" : "#ffdfbb";
    ctx.globalAlpha=.12+rand()*.66;
    ctx.beginPath();
    ctx.arc(x,y,size,0,tau);
    ctx.fill();
    if(size>1.18) {
      ctx.globalAlpha=.19;
      ctx.fillRect(x-4,y-.35,8,.7);
      ctx.fillRect(x-.35,y-4,.7,8);
    }
  }
}

export class Globe {
  constructor(canvas, actions) {
    this.canvas=canvas;
    this.actions=actions;
    this.buffer=document.createElement("canvas");
    this.camera=home();
    this.config=defaults();
    this.pointers=new Map();
    this.bindControls();
    new ResizeObserver(() => this.resize()).observe(canvas);
  }
  resize() {
    const {width:w,height:h}=this.canvas.getBoundingClientRect();
    this.w=w; this.h=h;
    this.ratio=Math.min(devicePixelRatio,2);
    this.cx=w/2;
    this.cy=h/2;
    this.drawSoon();
  }
  open(planet, camera, config, layer, selection) {
    const surface=makeSurface(planet);
    const points=Array.from(planet.groups.lat, (lat,id) => {
      const g=planet.groups;
      return {id,lat,lon:g.lon[id],xyz:vector(lat,g.lon[id]),size:clamp(Math.sqrt(g.area_km2[id])/52,.35,2.6)};
    });
    this.pause();
    this.cancelDrawing();
    this.draft=null;
    Object.assign(this,{planet,surface,points,camera,config,selection});
    this.setLayer(layer);
  }
  setLayer(key) {
    this.layer=layers[key];
    this.values=layerData(this.planet,key);
    if (this.layer.group) {
      const t=colorTable(this.layer);
      for (const p of this.points) p.color="rgb("+t[colorIndex(this.layer,this.values[p.id])].join(",")+")";
    }
    this.drawSoon();
  }
  // 固定项在切层后恢复用户先前的选择。面板与绘制共用这一份有效状态。
  get locked() {
    const {key,group,step}=this.layer;
    const fixed={};
    if(group) fixed.markers=true;
    if(key==="speed" || key==="background") fixed.streams=true;
    if(key==="plate_id" || key==="btype") fixed.plates=true;
    if(!step) fixed.contours=false;
    if(!group && key!=="overview" && key!=="btype" && this.config.opacity===1) fixed.clouds=false;
    return fixed;
  }
  get display() { return {...this.config,...this.locked}; }
  project([a,b,c]) {
    const x=a*this.cosLon-c*this.sinLon, z=a*this.sinLon+c*this.cosLon;
    return [this.cx+x*this.radius, this.cy-(b*this.cosLat-z*this.sinLat)*this.radius, b*this.sinLat+z*this.cosLat];
  }
  at(lat,lon) { return this.project(vector(lat,lon)); }
  pick(x,y,reach=7) {
    if (!this.planet || !this.radius) return null;
    let nearestPoint=null, best=reach*reach;
    if (this.display.markers) {
      for (const p of this.points) {
        if (!p.visible) continue;
        const d=(p.x-x)**2+(p.y-y)**2;
        if (d<best) { nearestPoint=p; best=d; }
      }
    }
    if(nearestPoint) {
      const {lat,lon,id}=nearestPoint;
      return {lat,lon,id};
    }
    const nx=(x-this.cx)/this.radius, ny=(this.cy-y)/this.radius, z2=1-nx*nx-ny*ny;
    if(z2<0) return null;
    const nz=Math.sqrt(z2);
    return {lat:Math.asin(clamp(ny*this.cosLat+nz*this.sinLat,-1,1))/deg,
      lon:longitude(this.drawnLon+Math.atan2(nx,nz*this.cosLat-ny*this.sinLat)/deg)};
  }
  drawSoon(moving=false) {
    if (!this.planet) return;
    if (moving) {
      this.moving=true;
      clearTimeout(this.refine);
      this.refine=setTimeout(() => { this.moving=false; this.drawSoon(); },110);
    }
    if (this.queued) return;
    this.queued=requestAnimationFrame(() => {
      this.queued=0;
      this.draw();
    });
  }
  draw() {
    if (!(this.w>0 && this.h>0)) return;
    const {canvas,buffer,layer,camera,w,h,cx,cy,ratio}=this;
    const config=this.display;
    // 等到本帧实际重绘时才调整底图尺寸，避免面板收放时在两帧之间清空画布。
    if(canvas.width!==Math.round(w*ratio)) canvas.width=Math.round(w*ratio);
    if(canvas.height!==Math.round(h*ratio)) canvas.height=Math.round(h*ratio);
    const ctx=canvas.getContext("2d");
    const radius=Math.min(w,h)*.474*camera.zoom;
    this.radius=radius;
    this.drawnLon=camera.lon;
    this.cosLat=Math.cos(camera.lat*deg);
    this.sinLat=Math.sin(camera.lat*deg);
    this.cosLon=Math.cos(camera.lon*deg);
    this.sinLon=Math.sin(camera.lon*deg);
    const res=Math.min(ratio,(this.moving ? 520 : 1400)/Math.min(w,h));
    const width=Math.round(w*res), height=Math.round(h*res);
    if(buffer.width!==width || buffer.height!==height) {
      buffer.width=width; buffer.height=height;
    }
    const image=new ImageData(width,height);
    paintSphere(image,this,res,config);
    buffer.getContext("2d").putImageData(image,0,0);
    ctx.setTransform(ratio,0,0,ratio,0,0);
    ctx.clearRect(0,0,w,h);
    if(config.atmosphere) {
      const halo=ctx.createRadialGradient(cx,cy,radius*.96,cx,cy,radius*1.23);
      halo.addColorStop(0,"#62cfffcc");
      halo.addColorStop(.16,"#50adf388");
      halo.addColorStop(.28,"#268be639");
      halo.addColorStop(1,"#14498400");
      ctx.fillStyle=halo;
      ctx.fillRect(0,0,w,h);
    }
    ctx.drawImage(buffer,0,0,w,h);
    ctx.save();
    ctx.beginPath();
    ctx.arc(cx,cy,radius,0,tau);
    ctx.clip();
    if(config.grid) this.graticule(ctx);
    if(layer.key==="band") this.edges(ctx);
    if(config.streams) this.wind(ctx);
    this.markers(ctx,config);
    this.overlays(ctx);
    ctx.restore();
    if(this.selection) this.reticle(ctx);
    this.actions.drawn();
  }
  graticule(ctx) {
    const spacing=this.camera.zoom>4 ? 5 : 15;
    ctx.lineWidth=.7; ctx.strokeStyle="#c2eef24d";
    ctx.beginPath();
    for(let lon=-180;lon<180;lon+=spacing) {
      let last=false;
      for(let lat=-90;lat<=90;lat+=1) {
        const [x,y,z]=this.at(lat,lon);
        if(z>=0) last ? ctx.lineTo(x,y) : ctx.moveTo(x,y);
        last=z>=0;
      }
    }
    for(let lat=-90+spacing;lat<90;lat+=spacing) {
      let last=false;
      for(let lon=-180;lon<=180;lon++) {
        const [x,y,z]=this.at(lat,lon);
        if(z>=0) last ? ctx.lineTo(x,y) : ctx.moveTo(x,y);
        last=z>=0;
      }
    }
    ctx.stroke();
  }
  edges(ctx) {
    const {axis,fields}=this.planet;
    ctx.lineWidth=1.25; ctx.strokeStyle="#fff8dcdb";
    ctx.beginPath();
    for(let row=0;row<8;row++) {
      let last=false;
      for(let i=0;i<=axis.width;i++) {
        const [x,y,z]=this.at(fields.edges[row*axis.width+i%axis.width],axis.lon0+i*axis.dx);
        if(z>0) last ? ctx.lineTo(x,y) : ctx.moveTo(x,y);
        last=z>0;
      }
    }
    ctx.stroke();
  }
  wind(ctx) {
    const {planet,radius}=this, fields=planet.fields, bg=this.layer.key==="background";
    const u=bg?fields.u_bg:fields.u, v=bg?fields.v_bg:fields.v;
    const spacing=clamp(40/radius/deg,1.2,12);
    ctx.lineWidth=1.15;
    ctx.strokeStyle="rgba(243,255,249,.8)";
    ctx.beginPath();
    for(let j=0; j*spacing<178; j++) {
      const base=-89+j*spacing;
      if(Math.abs(base-this.camera.lat)>Math.asin(Math.min(1,(this.h/2+80)/radius))/deg+10) continue;
      const count=Math.max(1,Math.round(360*Math.cos(base*deg)/spacing));
      for(let col=0;col<count;col++) {
        let lat=base, lon=-180+(col+(j%2)*.5)*360/count;
        let [x,y,z]=this.at(lat,lon);
        if(z<.15 || x< -50 || y< -50 || x>this.w+50 || y>this.h+50) continue;
        ctx.moveTo(x,y);
        for(let step=0;step<6;step++) {
          const idx=nearest(planet,lat,lon), speed=Math.hypot(u[idx],v[idx]);
          if(speed<.25) break;
          const len=spacing*(.065+Math.min(1,speed/13)*.07)/speed;
          lon+=len*u[idx]/Math.max(.08,Math.cos(lat*deg));
          lat=clamp(lat+v[idx]*len,-89.9,89.9);
          const [x2,y2,z2]=this.at(lat,lon);
          if(z2<.09) break;
          ctx.lineTo(x2,y2);
          if(step===5) {
            const angle=Math.atan2(y2-y,x2-x);
            for(const a of [angle-.52,angle+.52]) {
              ctx.moveTo(x2,y2);
              ctx.lineTo(x2-5*Math.cos(a),y2-5*Math.sin(a));
            }
          }
          x=x2; y=y2;
        }
      }
    }
    ctx.stroke();
  }
  markers(ctx,config) {
    const {layer,camera,points}=this;
    const main=layer.key==="overview", colored=layer.group;
    const scale=clamp(Math.sqrt(camera.zoom)*Math.sqrt(this.radius/360/camera.zoom),.68,3);
    if (config.markers) {
      ctx.fillStyle=main ? "#fff0aa" : "#fff6d9";
      ctx.lineWidth=colored ? 1.1 : .65;
      ctx.strokeStyle=main ? "#573711cf" : "#061526ce";
      ctx.globalAlpha=colored||main ? 1 : .69;
      for(const p of points) {
        const [x,y,z]=this.project(p.xyz);
        p.visible=z>.005 && x>=-6 && x<=this.w+6 && y>=-6 && y<=this.h+6;
        if(!p.visible) continue;
        p.x=x; p.y=y;
        const r=(colored ? 2.6 : main ? .6+p.size : .85)*scale*(.42+.58*z);
        if(colored) ctx.fillStyle=p.color;
        ctx.beginPath();
        ctx.arc(x,y,r,0,tau);
        ctx.stroke();
        ctx.fill();
      }
      ctx.globalAlpha=1;
    }
    if(!["overview","storm","speed"].includes(layer.key)) return;
    const [lat,lon,r]=this.planet.head.g_storm;
    if(!r) return;
    const [x,y,z]=this.at(lat,lon);
    this.cap(ctx,{lat,lon,radius:r},"#fff5dbca","",true);
    if(z<.18) return;
    if (this.radius>190 && !this.selection) {
      ctx.font="12px system-ui"; ctx.fillStyle="#fff5dc"; ctx.shadowColor="#07131b"; ctx.shadowBlur=4;
      ctx.fillText("永暴",x+this.radius*r*deg+5,y+3);
      ctx.shadowBlur=0;
    }
  }
  // 正交投影真实小圆。在极区、跨 ±180° 和背半球均使用同一个三维基底。
  cap(ctx,cap,color,label,dashed) {
    const lat=cap.lat*deg, lon=cap.lon*deg, a=cap.radius*deg;
    const center=vector(cap.lat,cap.lon), east=[Math.cos(lon),0,-Math.sin(lon)];
    const north=[-Math.sin(lat)*Math.sin(lon),Math.cos(lat),-Math.sin(lat)*Math.cos(lon)];
    const steps=Math.max(96,Math.min(720,Math.ceil(this.radius*Math.sin(a))));
    ctx.save();
    ctx.beginPath();
    let visible=false;
    for(let i=0;i<=steps;i++) {
      const t=i*tau/steps, e=Math.sin(a)*Math.sin(t), n=Math.sin(a)*Math.cos(t);
      const [x,y,z]=this.project(center.map((v,j)=>v*Math.cos(a)+e*east[j]+n*north[j]));
      if(z>=0) visible?ctx.lineTo(x,y):ctx.moveTo(x,y);
      visible=z>=0;
    }
    if(dashed) ctx.setLineDash(label?[7,4]:[3,3]);
    ctx.strokeStyle=color;
    ctx.lineWidth=label?2:1.25;
    ctx.shadowColor="#081019"; ctx.shadowBlur=3;
    ctx.stroke();
    const [x,y,z]=this.project(center);
    if(label && z>0) {
      ctx.font="bold 12px system-ui";
      ctx.fillStyle="#08151dec"; ctx.fillRect(x-5,y-11,ctx.measureText(label).width+12,22);
      ctx.fillStyle=color; ctx.fillText(label,x+1,y+4);
    }
    ctx.restore();
  }
  overlays(ctx) {
    const recipe=this.draft??this.input;
    if(!recipe) return;
    recipe.regions.forEach((r,i)=>this.cap(ctx,r,regionColors[r.kind],"#"+(i+1),!!this.draft));
    if(this.draft?.storm) this.cap(ctx,this.draft.storm,regionColors.storm,"永暴草稿",true);
    if(this.tracing) this.cap(ctx,this.tracing,regionColors[this.drawing],this.tracing.radius.toFixed(1)+"°",true);
  }
  cancelDrawing() {
    this.tracing=null;
    this.drawing=null;
    this.canvas.classList.remove("drawing");
    this.actions.guide?.(null);
    this.drawSoon();
  }
  drawRegion(kind) {
    this.pause();
    this.actions.hover(null);
    this.drawing=kind;
    this.canvas.classList.add("drawing");
    this.actions.guide(kind);
  }
  reticle(ctx) {
    const {lat,lon,id}=this.selection;
    const [x,y,z]=this.at(lat,lon);
    if(z<0 || x<0 || x>this.w || y<0 || y>this.h) return;
    ctx.save(); ctx.translate(x,y);
    ctx.strokeStyle="#fcf4ce"; ctx.lineWidth=2;
    ctx.shadowColor="#05121e"; ctx.shadowBlur=4;
    ctx.beginPath();
    ctx.arc(0,0,11,0,tau);
    for(let i=0;i<4;i++) {
      ctx.moveTo(0,8); ctx.lineTo(0,16); ctx.rotate(tau/4);
    }
    ctx.stroke();
    if(id!==undefined) {
      ctx.font="bold 13px system-ui";
      const label="#"+id, width=ctx.measureText(label).width+16;
      const left=x+22+width>this.w ? -width-19 : 19;
      ctx.fillStyle="#061624e6"; ctx.fillRect(left,-13,width,26);
      ctx.fillStyle="#ffdf99"; ctx.fillText(label,left+8,5);
    }
    ctx.restore();
  }
  moveTo(target) {
    this.pause();
    const from={...this.camera}, delta=longitude(target.lon-from.lon);
    const start=performance.now();
    const frame = t => {
      const x=clamp((t-start)/550,0,1), f=x*x*(3-2*x);
      this.camera={lon:longitude(from.lon+delta*f),lat:from.lat+(target.lat-from.lat)*f,zoom:from.zoom+(target.zoom-from.zoom)*f};
      this.drawSoon(x<1);
      if(x<1) this.animation=requestAnimationFrame(frame);
      else this.actions.changed();
    };
    if(matchMedia("(prefers-reduced-motion: reduce)").matches) frame(start+550);
    else this.animation=requestAnimationFrame(frame);
  }
  zoom(factor) {
    this.pause();
    this.camera.zoom=clamp(this.camera.zoom*factor,.7,32);
    this.drawSoon(true); this.actions.changed();
  }
  pause() {
    cancelAnimationFrame(this.animation);
    this.spinning=false;
    this.actions.spin(false);
  }
  spin() {
    if(this.spinning) return this.pause();
    this.pause();
    this.spinning=true; this.actions.spin(true);
    let last=performance.now();
    const frame = t => {
      this.camera.lon=longitude(this.camera.lon+Math.min(80,t-last)*.005);
      last=t; this.drawSoon(true);
      this.animation=requestAnimationFrame(frame);
    };
    this.animation=requestAnimationFrame(frame);
  }
  bindControls() {
    const {canvas,pointers}=this;
    const separation=() => {
      const [a,b]=pointers.values();
      return Math.hypot(a.clientX-b.clientX,a.clientY-b.clientY);
    };
    canvas.onpointerdown = e => {
      if(e.button!==0 || !this.planet) return;
      this.pause();
      this.actions.hover(null);
      if(this.drawing) {
        const center=this.pick(e.offsetX,e.offsetY,0);
        if(!center || this.tracing) return;
        canvas.setPointerCapture(e.pointerId);
        this.tracing={...center,radius:this.drawing==="storm"?4:8,id:e.pointerId};
        this.drawSoon();
        return;
      }
      canvas.setPointerCapture(e.pointerId);
      pointers.set(e.pointerId,e);
      this.dragged=pointers.size>1;
      this.origin=e;
    };
    canvas.onpointermove = e => {
      if(this.drawing) {
        if(this.tracing?.id===e.pointerId) {
          const edge=this.pick(e.offsetX,e.offsetY,0);
          if(edge) {
            this.tracing.radius=Number(distance(this.tracing,edge).toFixed(2));
            this.drawSoon(true);
          }
        }
        return;
      }
      const prev=pointers.get(e.pointerId);
      if(!prev) {
        if(!this.spinning && e.pointerType!=="touch") this.actions.hover(this.pick(e.offsetX,e.offsetY),e);
        return;
      }
      const before=pointers.size===2 ? separation() : 0;
      pointers.set(e.pointerId,e);
      if(before) return this.zoom(separation()/before);
      if(Math.hypot(e.clientX-this.origin.clientX,e.clientY-this.origin.clientY)>3) this.dragged=true;
      if(!this.dragged) return;
      const factor=1/(this.radius*deg);
      this.camera.lon=longitude(this.camera.lon-(e.clientX-prev.clientX)*factor/Math.max(.25,this.cosLat));
      this.camera.lat=clamp(this.camera.lat+(e.clientY-prev.clientY)*factor,-90,90);
      this.drawSoon(true);
    };
    canvas.onpointerleave = () => this.actions.hover(null);
    canvas.onpointercancel = e => { pointers.delete(e.pointerId); this.dragged=true; this.cancelDrawing(); };
    canvas.onpointerup = e => {
      if(this.tracing?.id===e.pointerId) {
        const {lat,lon,radius}=this.tracing,kind=this.drawing;
        this.cancelDrawing();
        this.actions.addCap(kind,{lat:Number(lat.toFixed(4)),lon:Number(lon.toFixed(4)),radius});
        return;
      }
      if (!pointers.delete(e.pointerId)) return;
      if(!this.dragged) this.actions.select(this.pick(e.offsetX,e.offsetY,e.pointerType==="touch"?13:7));
      this.actions.changed();
    };
    canvas.onwheel = e => {
      if(!this.planet) return;
      e.preventDefault();
      this.actions.hover(null);
      this.zoom(Math.exp(-clamp(e.deltaY*(e.deltaMode?16:1),-240,240)*.0017));
    };
    canvas.onkeydown = e => {
      if(!this.planet) return;
      const dx=Number(e.key==="ArrowRight")-Number(e.key==="ArrowLeft");
      const dy=Number(e.key==="ArrowUp")-Number(e.key==="ArrowDown");
      if(!dx && !dy) return;
      e.preventDefault();
      this.pause();
      this.camera.lon=longitude(this.camera.lon+dx*8/this.camera.zoom);
      this.camera.lat=clamp(this.camera.lat+dy*8/this.camera.zoom,-90,90);
      this.drawSoon(true); this.actions.changed();
    };
  }
}
