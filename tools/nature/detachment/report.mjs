import {readFileSync,writeFileSync} from "node:fs";

// 每种小样各输出一个离线页面，共用网格读取、三维视口和相机。
export function report(out,views,experiment="seabed") {
  const read=name=>readFileSync(new URL(name,import.meta.url),"utf8");
  const html=read(experiment==="seabed" ? "viewer.html" : experiment+".html")
    .replace("/*STYLE*/",()=>read("viewer.css"))
    .replace("/*CASES*/",()=>JSON.stringify(views))
    .replace("/*VIEWER*/",()=>read(experiment+"-view.js"))
    .replace("/*SCENE*/",()=>read("viewer.js"));
  const name=experiment==="seabed" ? "index.html" : experiment+".html";
  writeFileSync(new URL(name,out),html);
  console.log("实验完成，打开 build/nature-detachment/"+name);
}

// 保存实际岩格和起拔结果，剖面及外表面读取同一份单元。按深度层行优先游程编码。
export function encode(rock,mask) {
  const bytes=[];
  for(let i=0;i<rock.length;) {
    let count=1;
    while(count<255 && rock[i+count]===rock[i] && mask[i+count]===mask[i]) count++;
    bytes.push(count,rock[i]+2*mask[i]);
    i+=count;
  }
  return Buffer.from(bytes).toString("base64");
}
