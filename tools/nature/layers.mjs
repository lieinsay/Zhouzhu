import {clamp} from "./planet.mjs";

export const bands = ["赤道风暴带","北信风带","北静风带","北西风带","北极地风带","南信风带","南静风带","南西风带","南极地风带"];
export const boundaries = ["汇聚","离散","转换"];
export const geometry = ["紧密","邻近","分散","孤立"];
const palette = {
  water:"473547 ab7050 e4c380 75cec4 258db5 224985 352557",
  heat:"364783 4599ce 91d7da efe0ad ed9958 c74748",
  sea:"11263e 1d5672 20a5aa 81dfc1 f9e6a4",
  fire:"152d4b 5c5285 a75579 f98753 ffe291",
  wind:"202853 295886 1ba8ab 91daa7 f4d481 ec764a",
  diverge:"b05749 edb770 303759 33b3b6 b2f2ce",
  age:"fde28a ec945d bd586b 685aa0 354971",
  light:"1b3356 288ca8 64dbd3 fde98e f5974b",
  bands:"bb675f 379f95 e2bd6d 517bc4 9765af 379f95 e2bd6d 517bc4 9765af",
  faults:"ff9567 61ebe2 d4adff",
  geometry:"ffe599 56e4c0 69acff dcb0ff",
  plates:"367b93 a56360 547cac b18e55 6a6199 338984 a96785 627e56 875f9c 477cbd 9c8151 4a9c8a b56649 7566ac 427f66 99627a 50718b 879052 955557 306a82 b1827a 4e968a 9177b2 ab7348 517896 957063 53857e 7171ac"
};
const grid = (key, title, unit, range, colors, step, note) => ({key,title,unit,range,colors,step,note});
const group = (...args) => ({...grid(...args), group:true});
const index = "指数";
const unit = "倍";
const season = ["第 1 季","第 2 季","第 3 季","第 4 季"];

export const categories = {
  "地理与板块":[
    {key:"overview",title:"行星全景",note:"金点为岛群中心，大小随陆地面积变化。云纹按水汽与风暴指数示意。"},
    {key:"plate_id",title:"浮石板块",colors:"plates",labels:[],note:"分色区分板块编号。边界按相邻格编号变化绘制。"},
    {key:"btype",title:"板块边界",colors:"faults",labels:boundaries,note:"最近两个板块的边界类型，亮度表示边界影响强度。"},
    grid("boundary_kernel","边界影响",index,[0,1],"light",.2,"离板块交界越近，指数越高。"),
    grid("conv_kernel","汇聚强度",index,[0,1],"fire",.2,"仅汇聚边界有值。"),
    grid("factor","板块丰度",unit,[0,3],"light",.5,"板块对分布密度的乘数。"),
    grid("age","相对岛龄",index,[0,1],"age",.2,"0 最新、1 最老，无绝对年代。选群查看群心值。"),
    grid("density","分布密度","权重",[0,1.5],"sea",.25,"群心抽样的基础权重，结果约束在抽样时另行检查。")
  ],
  "岛群标记":[
    {key:"geometry",title:"群间几何分类",labels:geometry,colors:"geometry",group:true,v2:true,note:"按最近距与两群等面积圆半径之和的比值分档。分界为 1、2、4，未测岸线距离。"},
    {...group("nearest_km","最近群心距","km",[0,250],"light",0,"与最近一群的大圆距离。"),v2:true},
    {...group("spacing_km","近邻平均间距","km",[0,350],"sea",0,"最近六群的平均大圆距离。"),v2:true},
    {...group("separation","相对间距","倍",[0,6],"light",0,"最近群心距除以两群的等面积圆半径之和。"),v2:true},
    {...group("catchment_m3_year","毛集水潜力","亿 m³/年",[0,120],"water",0,"陆地面积 × 群心年雨量，未扣蒸散、下渗。不能据此判定河网或可用水量。"),v2:true},
    group("area_km2","陆地面积","km²",[0,10000],"light",0,"群内陆地总量，点径辅助表示面积。"),
    group("height_m","浮高","m",[0,3000],"light",0,"相对浮层零点的群台面高度。"),
    group("island_age","岛群岛龄",index,[0,1],"age",0,"按每群实际插值着色。0 最新、1 最老。"),
    group("main_area_km2","主岛面积","km²",[0,6000],"light",0,"宏观分配值，未生成详细岸线。"),
    group("land_frac","陆地占比","%",[0,35],"sea",0,"相对于群域估算面积。"),
    group("island_temp","岛上年均温","°C",[-20,30],"heat",0,"群心零点气温按浮高订正。"),
    group("precip_mm","岛群年降水","mm/年",[0,4000],"water",0,"群心插值后的年降水量。")
  ],
  "气温与降水":[
    grid("precip","年降水","mm/年",[0,4000],"water",500,"全球相对降水 × 本版基准雨量。选群查看群心插值。"),
    grid("temp","年均气温","°C",[-10,30],"heat",5,"零点气温。实际海面在零点之下，海面实温未导出。"),
    grid("season_range","年温差","°C",[0,40],"fire",5,"浮层零点全年温差。"),
    grid("continentality","大陆性",index,[0,.25],"light",.05,"表示陆地对温度年变化的影响。"),
    grid("q","大气水汽",index,[0,1],"sea",.2,"年均水汽按第 98 百分位归一化。"),
    grid("uplift","迎风抬升",index,[0,1],"sea",.2,"年均风遇气流障碍产生的抬升。雨影没有独立字段。"),
    grid("lift","越过逆温层","%",[0,100],"sea",20,"蒸发水汽被抬过逆温层的四季平均比例。"),
    grid("eps","降水效率",unit,[0,6],"light",1,"水汽模型四季平均效率因子。"),
    ...season.map((label,i) => grid("share"+i,label+"降水占比","%",[0,70],"sea",10,"本季占全年的份额。第 2 季中点为北半球夏至。"))
  ],
  "风与风暴":[
    grid("speed","风向与风速","m/s",[0,16],"wind",2,"箭头沿气流去向，颜色为年均风速。探针另列来向。"),
    {key:"band",title:"风带",colors:"bands",labels:bands,note:"南北同类风带同色。细线是当地经度的八条带界。"},
    grid("storm","风暴强度",index,[0,1],"fire",.2,"包含定点永暴。指数表示静态气候条件。"),
    grid("storm_no_g","背景风暴",index,[0,1],"fire",.2,"扣除定点永暴后的强度。"),
    grid("stability","稳定度",index,[0,1],"sea",.2,"1 减去风暴强度。"),
    grid("conv","气流辐合","标准差",[-2,2],"diverge",.5,"正值辐合，负值辐散。"),
    grid("wake","尾流",index,[0,1],"light",.2,"岛群下风侧的扰动强度，不能替代雨影。"),
    grid("obstacle","气流障碍",index,[0,.5],"light",.1,"陆地占比与壁高对环流的阻挡强度。"),
    grid("land","陆地影响",index,[0,1],"light",.2,"局地风模型的平滑增益场。"),
    grid("u","东西风速","m/s",[-14,14],"diverge",4,"向东为正。"),
    grid("v","南北风速","m/s",[-4,4],"diverge",1,"向北为正。"),
    grid("background","背景风速","m/s",[0,16],"wind",2,"未计入局地障碍扰动的风速。"),
    grid("v_local","局地风幅度","m/s",[0,4],"wind",1,"按陆地影响估算的局地分量幅度。"),
    grid("lat_eff","有效纬度","°",[-90,90],"diverge",15,"受局地风带偏移影响的纬度。")
  ]
};
export const layers = Object.fromEntries(Object.values(categories).flat().map(item => [item.key,item]));
export const colors = Object.fromEntries(Object.entries(palette).map(([name,list]) =>
  [name, list.split(" ").map(hex => "#" + hex)]));

export function colorTable(layer) {
  const rgb = colors[layer.colors].map(hex => [1,3,5].map(i => parseInt(hex.slice(i,i+2),16)));
  if (layer.labels) return rgb;
  return Array.from({length:256}, (_, i) => {
    const n = i / 255 * (rgb.length - 1), j = Math.min(rgb.length - 2, Math.floor(n));
    return rgb[j].map((v,k) => Math.round(v + (rgb[j+1][k] - v) * (n-j)));
  });
}

export function colorIndex(layer, value) {
  if (layer.labels) return value % colors[layer.colors].length;
  const [low,high] = layer.range;
  return clamp(Math.round((value-low) * 255 / (high-low)),0,255);
}

export function layerData(planet, key) {
  const g = planet.groups, f = planet.fields;
  switch (key) {
    case "overview": return null;
    case "island_age": return g.age;
    case "island_temp": return g.temp;
    case "precip": return f.precip.map(v => v * planet.head.precip_mm_ref[0]);
    case "background": return f.u_bg.map((v,i) => Math.hypot(v,f.v_bg[i]));
    case "speed": return f.u.map((v,i) => Math.hypot(v,f.v[i]));
    case "land_frac": return g.land_frac.map(v => v*100);
    case "catchment_m3_year": return g.catchment_m3_year.map(v=>v/1e8);
    case "lift": case "share0": case "share1": case "share2": case "share3":
      return f[key].map(v => v*100);
    default: return layers[key].group ? g[key] : f[key];
  }
}

export function formatValue(layer, value) {
  if (layer.key === "plate_id") return "板块 #" + value;
  if (layer.labels) return layer.labels[value];
  return value.toFixed(layer.range[1] <= 6 ? 3 : 1) + " " + layer.unit;
}
