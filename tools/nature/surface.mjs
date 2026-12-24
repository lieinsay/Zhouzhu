import {clamp} from "./planet.mjs";
import {colorTable} from "./layers.mjs";

const deg = Math.PI/180;
const texW = 1440, texH = 720;

// 唯一的装饰纹理。云带深浅由实际水汽、风暴和风场调制，不参与采样、图层或验收。
function makeNoise() {
  let seed = 721;
  const noise = Float32Array.from({length:512*512}, () => {
    seed = (Math.imul(seed,1664525) + 1013904223) >>> 0;
    return seed/4294967296;
  });
  return (u,v,size) => {
    const x = u*size, y = v*size;
    const i = Math.floor(x), j = Math.floor(y);
    const i0 = i & (size-1), i1 = (i+1) & (size-1), j0 = (j&511)*512, j1 = ((j+1)&511)*512;
    let a=x-i, b=y-j;
    a *= a*(3-2*a);
    b *= b*(3-2*b);
    return (noise[j0+i0]*(1-a)+noise[j0+i1]*a)*(1-b)+(noise[j1+i0]*(1-a)+noise[j1+i1]*a)*b;
  };
}

function sample(field, top, bottom, x, x1, fx, fy) {
  return (field[top+x]*(1-fx)+field[top+x1]*fx)*(1-fy) + (field[bottom+x]*(1-fx)+field[bottom+x1]*fx)*fy;
}

export function makeSurface({fields:f,axis,head}) {
  const {width,rows} = axis;
  const [stormLat,stormLon,radius] = head.g_storm;
  const pixels = new Uint8ClampedArray(texW*texH*4);
  const noise = makeNoise();
  for (let y=0; y<texH; y++) {
    const v=(y+.5)/texH, lat=v*180-90;
    const gy=clamp(v*rows-.5,0,rows-1), y0=Math.floor(gy), fy=gy-y0;
    const top=y0*width, bottom=Math.min(y0+1,rows-1)*width;
    const dx=Math.cos(stormLat*deg), dy=lat-stormLat;
    for (let x=0; x<texW; x++) {
      const u=(x+.5)/texW, lon=u*360-180;
      const gx=u*width-.5, i=Math.floor(gx), fx=gx-i;
      const x0=(i+width)%width, x1=(i+1)%width;
      const at = field => sample(field,top,bottom,x0,x1,fx,fy);
      const q=at(f.q), storm=at(f.storm), rain=at(f.precip), land=at(f.land);
      const d=((lon-stormLon+540)%360-180)*dx, r=radius>0?Math.sqrt(d*d+dy*dy)/radius:Infinity;
      const vortex=Math.exp(-r*r*.3);
      const warp = noise(u,v*.8,16)-.5;
      const a = u + .05*warp + at(f.u)*.0005;
      const b = v + .024*warp + .01*(noise(u,v,32)-.5) + .001*at(f.v);
      const grain = noise(a,b,64)*.31 + noise(a,b*1.8,128)*.23 +
        noise(a,b*1.8,256)*.18 + noise(a,b*1.65,512)*.15 + noise(a*2,b*3,512)*.13;
      const spiral = vortex ? vortex*Math.sin(Math.atan2(d,dy)*3 + r*10 + grain*4) : 0;
      const polar = Math.max(0,(Math.abs(lat)-60)/30);
      const clouds = clamp((grain-.55)*2.25 + .42*storm + .32*rain + .18*q + .27*polar +
        vortex*.48 + spiral*.23 - .15,0,1) * (1-Math.exp(-r*r*65));
      const sea = .26*q + .36*land + .27*rain + grain*.11;
      const j=(y*texW+x)*4;
      pixels[j] = 6 + 16*sea + polar*53;
      pixels[j+1] = 32 + 144*sea + polar*76;
      pixels[j+2] = 68 + 128*sea + polar*65;
      pixels[j+3] = clouds*255;
    }
  }
  return pixels;
}

// 平行投影逐像素求视线与三维单位球前半面的交点。着色和反查探针共用相机基底。
export function paintSphere(image, scene, pixelRatio, config) {
  const {camera, planet, layer, values, surface, cx, cy, radius} = scene;
  const {width,rows} = planet.axis;
  const lat=camera.lat*deg, cos=Math.cos(lat), sin=Math.sin(lat), turn=camera.lon/360+.5;
  const shade = values && !layer.group;
  const lookup = shade && colorTable(layer);
  const low=layer.range?.[0], span=layer.range?.[1]-low;
  const alpha=config.opacity, atm=config.atmosphere;
  const {data,width:w,height:h}=image;
  const centerX=cx*pixelRatio, centerY=cy*pixelRatio, R=radius*pixelRatio;
  const wind = ["speed","background","band"].includes(layer.key);
  const bounds = config.plates;
  const plates=planet.fields.plate_id;
  const border=clamp(.48*width/(R*2*Math.PI),.015,.27);
  const contour=shade && config.contours && layer.step;
  const delta=clamp(30/R,.01,.12);
  for(let y=Math.max(0,Math.floor(centerY-R)); y<Math.min(h,centerY+R); y++) {
    const ny=(centerY-y-.5)/R, len=1-ny*ny;
    if (len<=0) continue;
    const extent=Math.sqrt(len)*R;
    const xmax=Math.min(w,centerX+extent);
    for(let x=Math.max(0,Math.floor(centerX-extent)); x<xmax; x++) {
      const nx=(x+.5-centerX)/R, z2=len-nx*nx;
      if(z2<=0) continue;
      const nz=Math.sqrt(z2);
      let u=turn+Math.atan2(nx,nz*cos-ny*sin)/(Math.PI*2);
      u-=Math.floor(u);
      const v=.5+Math.asin(clamp(ny*cos+nz*sin,-1,1))/Math.PI;
      const tx=u*texW-.5, ty=clamp(v*texH-.5,0,texH-1);
      const col0=Math.floor(tx), row0=Math.floor(ty);
      const x0=4*(col0<0 ? texW-1 : col0), x1=4*((col0+1)%texW);
      const t=4*row0*texW, bottom=4*Math.min(row0+1,texH-1)*texW;
      const fx=tx-col0, fy=ty-row0;
      const cloud=config.clouds ? sample(surface,t+3,bottom+3,x0,x1,fx,fy)/255 : 0;
      let r=sample(surface,t,bottom,x0,x1,fx,fy)*(1-cloud)+cloud*229;
      let g=sample(surface,t+1,bottom+1,x0,x1,fx,fy)*(1-cloud)+cloud*244;
      let b=sample(surface,t+2,bottom+2,x0,x1,fx,fy)*(1-cloud)+cloud*250;
      if (shade || bounds) {
        const gx=u*width, gy=Math.min(v*rows,rows-1e-6);
        const col=Math.floor(gx), row=Math.floor(gy), idx=row*width+col;
        if (shade) {
          let value=values[idx], stripe=false;
          if (!layer.labels) {
            const ix=Math.floor(gx-.5), iy=Math.floor(gy-.5);
            value=sample(values,Math.max(iy,0)*width,Math.min(iy+1,rows-1)*width,
              ix<0?width-1:ix,ix+1===width?0:ix+1,gx-.5-ix,gy-.5-iy);
            if(contour) stripe=Math.abs(value/layer.step-Math.round(value/layer.step)) < delta;
          }
          const color = lookup[layer.labels ? value%lookup.length : clamp(Math.round((value-low)*255/span),0,255)];
          const mix=layer.key==="btype" ? alpha*(.07+.93*planet.fields.boundary_kernel[idx]) : alpha;
          r=r*(1-mix)+color[0]*mix;
          g=g*(1-mix)+color[1]*mix;
          b=b*(1-mix)+color[2]*mix;
          if(stripe) { r*=.65; g*=.65; b*=.65; }
        }
        if(bounds && ((gx-col < border && plates[idx]!==plates[col?idx-1:idx+width-1]) ||
          (gy-row < border && row>0 && plates[idx]!==plates[idx-width]))) {
          r=255; g=232; b=172;
        }
      }
      const sun=Math.max(0,nz*.69-nx*.57+ny*.45);
      const rim=(1-nz)*(1-nz);
      const shine=shade ? 0 : 36*Math.pow(Math.max(0,nz*.92-nx*.31+ny*.23),42)*(1-cloud);
      const light=(shade ? .55+.53*sun : .16+.96*sun)*(wind ? .87 : 1);
      const glow=atm ? rim*(.55+sun) : 0;
      const i=(y*w+x)*4;
      data[i]=r*light + shine + glow*(34+rim*80);
      data[i+1]=g*light + shine + glow*(105+rim*80);
      data[i+2]=b*light + shine + glow*(153+rim*80);
      data[i+3]=Math.min(255,z2*R*150);
    }
  }
}
