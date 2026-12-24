import {nearest,wrap} from "./planet.mjs";
import {bands,boundaries,geometry,formatValue,colors} from "./layers.mjs";

const num = (v,d=1) => v.toFixed(d);
const pct = v => num(v*100)+"%";
const temp = v => num(v)+" °C";
const idx = v => num(v,3);
const speed = v => num(v,2)+" m/s";
export const position = (lat,lon,digits=2) => num(Math.abs(lat),digits)+"°"+(lat<0?"S":"N")+"  "+num(Math.abs(lon),digits)+"°"+(lon<0?"W":"E");
export const lines = data => '<dl class="lines">'+Object.entries(data).map(([k,v]) =>
  `<dt>${k}</dt><dd>${v}</dd>`).join("")+"</dl>";
const metrics = rows => '<dl class="metrics">'+rows.map(([label,v,u=""]) =>
  `<div><dt>${label}</dt><dd>${v}<span>${u}</span></dd></div>`).join("")+"</dl>";
const section = (title,data,open=false) => `<details ${open?"open":""}><summary>${title}</summary>${lines(data)}</details>`;

function wind(f,i) {
  const s=Math.hypot(f.u[i],f.v[i]);
  if (s<.001) return ["静风",speed(s)];
  const angle=wrap(Math.atan2(-f.u[i],-f.v[i])*180/Math.PI,360);
  return [["北","东北","东","东南","南","西南","西","西北"][Math.round(angle/45)%8]+" "+num(angle)+"°",speed(s)];
}

function reading(scene,location) {
  const {planet,layer,values}=scene;
  if(!values) return "";
  const {lat,lon,id}=location;
  if(layer.group && id===undefined) return "请点选岛群标记";
  const j=layer.group ? id : nearest(planet,lat,lon);
  return (layer.group?"群心":"最近格")+" · "+layer.title+"  "+formatValue(layer,values[j]);
}

export function tooltip(scene,location) {
  const {lat,lon,id}=location;
  const {fields:f,groups:g,head}=scene.planet;
  const i=nearest(scene.planet,lat,lon), [dir,velocity]=wind(f,i);
  const text=id===undefined ? `<b>${position(lat,lon)}</b><br>零点 ${temp(f.temp[i])}　${num(f.precip[i]*head.precip_mm_ref[0])} mm/年` :
    `<b>岛群 #${id}</b>　${num(g.height_m[id],0)} m<br>岛上 ${temp(g.temp[id])}　${num(g.precip_mm[id])} mm/年`;
  const value=reading(scene,location);
  return text + `<br>格点来风 ${dir} · ${velocity}` + (value?"<br>"+value:"");
}

function gridInfo(planet,i,open) {
  const {fields:f,axis:a,head}=planet;
  const [dir,velocity]=wind(f,i);
  const lon=a.lon0+i%a.width*a.dx, lat=a.lat0+Math.floor(i/a.width)*a.dy;
  const edgeInfo={};
  ["北赤道带","北信风带","北静风带","北西风带","南赤道带","南信风带","南静风带","南西风带"].forEach((label,j)=>{
    const k=j*a.width+i%a.width;
    edgeInfo[label]=num(f.edges[k],2)+"° / "+num(f.dphi[k],2)+"°";
  });
  return section("附近格点 · "+position(lat,lon,1),{
    "板块": "#"+f.plate_id[i], "最近边界": boundaries[f.btype[i]], "边界影响":idx(f.boundary_kernel[i]),
    "汇聚强度":idx(f.conv_kernel[i]), "板块丰度":idx(f.factor[i])+" 倍","相对岛龄":idx(f.age[i]),
    "密度权重":idx(f.density[i]),"零点气温":temp(f.temp[i]),"零点年温差":temp(f.season_range[i]),
    "年降水":num(f.precip[i]*head.precip_mm_ref[0])+" mm/年", "相对降水":idx(f.precip[i]),"大陆性":idx(f.continentality[i])
  },open)+section("风与水汽 · 最近格",{
    "风带":bands[f.band[i]],"来向":dir,"风速":velocity,"向东分量":speed(f.u[i]),"向北分量":speed(f.v[i]),
    "背景东向":speed(f.u_bg[i]),"背景北向":speed(f.v_bg[i]),"局地风幅度":speed(f.v_local[i]),
    "风暴 / 背景":idx(f.storm[i])+" / "+idx(f.storm_no_g[i]), "稳定度":idx(f.stability[i]),"尾流":idx(f.wake[i]),
    "气流障碍":idx(f.obstacle[i]),"陆地影响":idx(f.land[i]),"气流辐合":idx(f.conv[i])+" 标准差",
    "水汽":idx(f.q[i]),"迎风抬升":idx(f.uplift[i]),"越过逆温层":pct(f.lift[i]),"降水效率":idx(f.eps[i])+" 倍"
  })+section("带界纬度 / 偏移 · 同经度",{"有效纬度":num(f.lat_eff[i],2)+"°",...edgeInfo});
}

export function details(scene) {
  const {planet,selection:s}=scene;
  const {head:h,fields:f,groups:g,axis}=planet;
  const [sea,base,top,gap,p0,height,oxygen]=h.vertical;
  const [year,n,m,d]=h.calendar;
  const [slat,slon,r]=h.g_storm;
  if(!s) return `<div class="pill">静态初始状态 · 种子 ${planet.seed}</div>`+
    metrics([["岛群总数",planet.count.toLocaleString("zh-CN"),"群"],["浮石板块",planet.plates,"块"],
             ["行星半径",h.radius_km[0].toLocaleString("zh-CN"),"km"],["轴倾角",num(h.tilt_deg[0]),"°"]])+
    `<p class="intro">拖动旋转，滚轮或双指缩放。悬停读数，点击标记查看岛群，点击空白球面锁定格点。</p>
    <div class="jump">${r?'<button id="stormFocus">定位永暴</button>':""}<button id="check">查看验收</button></div>`+
    section("行星与大气",{
      "相对日照":h.insolation_rel[0]+" 倍","自转周期":h.rotation_hr[0]+" h","历法":year+" 日 · "+n+" 季",
      "每季":m+" 月 × "+d+" 日","海面高度":sea+" m","云带高度":base+" 至 "+top+" m","岛底间距下限":gap+" m",
      "零点气压":p0+" atm","标高":height+" km","氧气占比":pct(oxygen),"定点永暴":r?position(slat,slon,1)+" · "+r+"°":"未指定"
    },true)+section("网格与季节统计",{
      "经纬网格":axis.width+" × "+axis.rows,"格距":axis.dx+"° × "+axis.dy+"°","水汽求解格距":h.moisture_res_deg[0]+"°",
      "年降水基准":h.precip_mm_ref[0]+" mm/年",...Object.fromEntries(h.season_shift.map((value,i)=>["第 "+(i+1)+" 季带界位移",num(value,2)+"°"]))
    });
  const i=nearest(planet,s.lat,s.lon), k=s.id, group=k!==undefined;
  const intro=`<small>${position(s.lat,s.lon,4)}</small><div class="readout">${reading(scene,s)}</div>
    ${group?'<small>最近格取离群心最近的格点中心。群心降水由周围格点插值，两处读数可能不同。</small>':""}
    <div class="jump"><button id="center">居中放大</button><button id="clear">清除选择</button></div>`;
  const season=section(group?"四季降水占比 · 群心":"四季降水占比 · 最近格",Object.fromEntries(
    [0,1,2,3].map(j=>["第 "+(j+1)+" 季",pct(group?g["share"+j][k]:f["share"+j][i])])));
  if(!group) return intro+metrics([["零点气温",num(f.temp[i]),"°C"],["格点年降水",num(f.precip[i]*h.precip_mm_ref[0]),"mm/年"],
    ["风速",num(Math.hypot(f.u[i],f.v[i]),2),"m/s"],["来向",wind(f,i)[0]]])+gridInfo(planet,i,true)+season;
  return intro+metrics([["陆地面积",num(g.area_km2[k]),"km²"],["浮高",num(g.height_m[k]),"m"],
    ["岛上年均温",num(g.temp[k]),"°C"],["群心年降水",num(g.precip_mm[k]),"mm/年"]])+
    (planet.natural ? section("群间几何与毛集水",{
      "几何分类":geometry[g.geometry[k]],"最近群心距":num(g.nearest_km[k],2)+" km",
      "六邻平均间距":num(g.spacing_km[k],2)+" km","相对间距":idx(g.separation[k])+" 倍",
      "毛集水潜力":num(g.catchment_m3_year[k],0)+" m³/年"
    },true)+'<small class="basis">相对间距按最近邻两群等面积圆半径之和折算。毛集水为陆地年受雨体积，未扣损失，河网尚未生成。</small>':"")+
    section("群心 · 地理",{
      "浮石板块":"#"+g.plate[k],"相对岛龄":idx(g.age[k]),"主岛面积":num(g.main_area_km2[k])+" km²",
      "主岛占比":pct(g.main_frac[k]),"群域估算":num(g.territory_km2[k])+" km²","陆地占比":pct(g.land_frac[k]),
      "壁高":num(g.wall_m[k])+" m","高度分层":g.layered[k]?"有":"无","密度权重":idx(g.density_at[k])
    },true)+section("群心 · 气候",{
      "零点年均温":temp(g.temp_sea[k]),"零点年温差":temp(g.season_range_sea[k]),"岛上年温差":temp(g.season_range[k]),
      "冬季 / 夏季":temp(g.temp_winter[k])+" / "+temp(g.temp_summer[k]), "相对降水":idx(g.precip[k]),
      "风暴强度":idx(g.storm[k]),"稳定度":idx(g.stability[k])
    },true)+season+gridInfo(planet,i,false);
}

export function legend(layer,planet) {
  const title="<strong>"+layer.title+"</strong>";
  const chip=(name,color)=>`<span class="key"><i style="background:${color}"></i>${name}</span>`;
  if(layer.key==="overview") return title+chip("岛群 · 点径随面积变化","#ffeca9")+
    (planet.head.g_storm[2]?'<span class="key"><i class="storm"></i>定点永暴</span>':"");
  if(layer.key==="plate_id") return title+'<span>同色同编号 · 悬停查编号</span>'+chip("板块边界","#ffe8ac");
  if(layer.labels) {
    const labels=layer.key==="band"?["赤道风暴","信风","静风","西风","极地"]:layer.labels;
    return title+labels.map((t,i)=>chip(t,colors[layer.colors][i])).join("");
  }
  const [a,b]=layer.range;
  return title+`<div class="scale"><div style="background:linear-gradient(90deg,${colors[layer.colors].join(",")})"></div>
    <span><b>${a}</b><b>${(a+b)/2}</b><b>${b}+</b></span></div><span>${layer.unit}</span>`;
}

export function source(scene,job) {
  const {planet,layer,selection}=scene;
  const grid=planet.axis.dx+"° 格心";
  const group=selection?.id!==undefined;
  const key=layer.key, name=planet.names[(layer.group?"group.":"grid.")+key] ||
    ({overview:"s03.lat / lon / area_km2",speed:"s04.wind_local.u / v",background:"s04.wind_local.u_bg / v_bg",
      island_temp:"s04.temp",island_age:"s03.age"})[key];
  return `<h3>${layer.title} · ${layer.group?"群心":grid}</h3><p>${layer.note}</p>
    <small>planet.bin · ${name}</small><small>${group?"群心为原生 s03 / s04 列，":"全球场按最近格读数，"}连续色带按格心插值。无单位指数为相对值。高度以浮层零点为准。</small>
    <small>版本 ${job.id.slice(0,8)} · 行星数据已校验<br>${planet.natural?"自然规则 v2 · 群号仅在本版本内有效。":"历史只读 v1 · 旧布局对密度等结果仍有影响。"}</small>`;
}
