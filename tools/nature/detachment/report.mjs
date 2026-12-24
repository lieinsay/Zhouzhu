import {readFileSync,writeFileSync} from "node:fs";

// 两个小样各输出一个离线页面，共用网格读取、三维视口和相机。
export function report(out,views,emergence) {
  const read=name=>readFileSync(new URL(name,import.meta.url),"utf8");
  const html=read(emergence ? "emergence.html" : "viewer.html")
    .replace("/*STYLE*/",()=>read("viewer.css"))
    .replace("/*CASES*/",()=>JSON.stringify(views))
    .replace("/*VIEWER*/",()=>read(emergence ? "emergence-view.js" : "seabed-view.js"))
    .replace("/*SCENE*/",()=>read("viewer.js"));
  const name=emergence ? "emergence.html" : "index.html";
  writeFileSync(new URL(name,out),html);
  console.log("实验完成，打开 build/nature-detachment/"+name);
}
