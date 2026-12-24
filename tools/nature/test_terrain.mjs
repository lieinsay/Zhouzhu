import assert from "node:assert/strict";
import {setTimeout as delay} from "node:timers/promises";

export async function checkTerrain({send,evaluate,expect,click,setSize,snap,mouse,base,saved,errors}) {
  async function visible(name) {
    for(let i=0;i<420;i++){
      const state=await evaluate(`(()=>{const el=document.querySelector('#loadingBody');return !el || document.querySelector('#islands').hidden ? 'wait':el.hidden?'ready':el.querySelector('button').hidden?'wait':el.innerText})()`);
      if(state==="ready") break;
      if(state!=="wait"||i===419)throw Error(name+" "+state);
      await delay(220);
    }
    await delay(600);
    await snap("island-"+name);
    console.log(name,await evaluate("document.querySelector('#readings').innerText.slice(0,110)"),await evaluate("location.href"));
    assert.equal(await evaluate("document.getElementById('relief').getContext('webgl2').getError()"),0);
  }
  const sample=base+"?sample=p1&island=1&spot=bend";
  await send("Page.navigate",{url:sample});
  await visible("bend");
  const field=()=>evaluate("new URL(location.href).searchParams.get('eye').split(',').map(Number)");
  async function detailReady() {
    for(let i=0;i<420;i++) {
      const [state,text]=await evaluate("(()=>{const t=document.querySelector('#detailStatus');return [t.dataset.state,t.textContent]})()");
      if(state==="ready")return;
      if(state==="error")throw Error(text);
      await delay(200);
    }
    throw Error("精细区加载超时");
  }
  await detailReady();
  assert.ok(await evaluate("parseFloat(document.querySelector('#mapScale').style.width)>0"));
  const start=await field();
  await click("#detailOutline");
  for(const size of [200,2000,500]) {
    await evaluate("(()=>{const t=document.querySelector('#detailSize');t.value='"+size+"';t.dispatchEvent(new Event('change'))})()");
    await expect("document.querySelector('#detailStatus').dataset.state==='ready' && document.querySelector('#detailStatus').textContent.includes('"+(size===2000?"2 km":size+" m")+"')");
    assert.deepEqual(await field(),start,"变更精细边长不应重设镜头");
  }
  await snap("island-detail-boundary");
  await click("#detailLock");
  await expect("new URL(location.href).searchParams.has('lock')");
  const pin=()=>evaluate("new URL(location.href).searchParams.get('lock')");
  const fixed=await pin();
  const drag=async(dx,dy,button)=>{
    const origin={x:420,y:360,button},buttons={left:1,right:2,middle:4}[button];
    const end={x:420+dx,y:360+dy,button};
    await send("Input.dispatchMouseEvent",{type:"mousePressed",...origin,buttons,clickCount:1});
    await send("Input.dispatchMouseEvent",{type:"mouseMoved",...end,buttons});
    await send("Input.dispatchMouseEvent",{type:"mouseReleased",...end,buttons:0,clickCount:1});
    await delay(400);
  };
  await drag(160,0,"right");
  await expect("+new URL(location.href).searchParams.get('eye').split(',')[0]!=="+start[0]);
  assert.equal(await pin(),fixed);
  assert.notEqual((await field())[0],start[0]);
  await click("#detailLock");
  await expect("!new URL(location.href).searchParams.has('lock')");
  await detailReady();
  await click("#detailLock");
  await expect("new URL(location.href).searchParams.has('lock')");
  assert.notEqual(await pin(),fixed,"解除锁定后精细区必须跟随镜头");
  await drag(60,-140,"left");
  await expect("+new URL(location.href).searchParams.get('eye').split(',')[4]<15");
  const low=await field();
  assert.ok(low[4]<15);
  assert.equal(low[3],start[3],"低角度旋转不应改变倍率");
  await snap("island-detail-low");
  await drag(-80,55,"middle");
  const moved=await field();
  assert.notDeepEqual(moved.slice(0,3),low.slice(0,3),"中键平移");
  assert.deepEqual(moved.slice(3),low.slice(3),"中键不改变距离和朝向");
  for(const [control,angle] of [["topView",90],["sideView",0],["underView",-50]]) {
    await click("#"+control);
    await expect("+new URL(location.href).searchParams.get('eye').split(',')[4]==="+angle);
  }
  await click("#expandTerrain");
  await expect("document.getElementById('islands').classList.contains('expanded')");
  await send("Input.dispatchKeyEvent",{type:"keyDown",key:"Escape",code:"Escape"});
  await expect("!document.getElementById('islands').classList.contains('expanded')");
  await click("#detailLock");
  await click("#detailOutline");
  await click("#terrainReset");
  await expect("document.querySelector('#detailStatus').dataset.state==='far' && +new URL(location.href).searchParams.get('eye').split(',')[3]>5000");
  assert.ok((await field())[3]>5000);
  await evaluate("(()=>{const t=document.querySelector('#detailSize');t.value='1000';t.dispatchEvent(new Event('change'))})()");
  for(const [i,name] of [[2,"pool"],[3,"bay"],[4,"cliff"],[5,"inlet"],[7,"join"]]) {
    await click("#locations button:nth-child("+i+")");
    await expect("document.querySelector('#loadingBody').hidden && document.querySelector('#detailStatus').dataset.state!=='far'");
    await detailReady();
    await visible(name);
    const measured={pool:"4.789 m",bay:"1.436 m",inlet:"1.389 m",cliff:"干地"}[name];
    if(measured)assert.ok((await evaluate("document.querySelector('#readings').innerText")).includes(measured));
  }
  await click("#showWater");
  await snap("island-dry");
  assert.equal(await evaluate("document.querySelector('#showWater').getAttribute('aria-pressed')"),"false");
  await click("#showWater");
  await click("#showSection");
  await expect("!document.querySelector('#slice').hidden");
  await snap("island-slice");
  await click("#showSection");
  await setSize(388,850);
  await click("#locations button:nth-child(1)");
  await visible("narrow");
  assert.ok(await evaluate("document.querySelector('#islands').scrollWidth<=innerWidth"));
  await setSize(1440,900);
  if(process.argv.includes("--p1-only")) return;
  await click("#locations button:nth-child(10)");
  await visible("basin");
  await click("#seeIsland");
  await visible("whole");
  await click("#trail button:first-child");
  await visible("group");
  await click("#zoomIsland");
  await delay(500);
  await snap("island-group-lake");
  await click("#terrainReset");
  await delay(400);
  await click("#leaveIsland");
  await expect("document.querySelector('#islands').hidden");
  await send("Page.navigate",{url:base+"?v="+saved.id+"&group=3680"});
  await expect("document.querySelector('#groupOpen')?.hidden===false");
  await click("#groupOpen");
  await visible("ordinary");
  const groupEye=await field();
  await drag(90,40,"middle");
  const shifted=await field();
  assert.notDeepEqual(groupEye.slice(0,3),shifted.slice(0,3),"群级也支持中键");
  assert.deepEqual(groupEye.slice(3),shifted.slice(3));
  await click("#terrainReset");
  await click("#seeIsland");
  await visible("ordinary-whole");
  await click("#locations button:first-child");
  await visible("ordinary-near");
  await detailReady();
  const xy=await evaluate("(()=>{const r=document.querySelector('#relief').getBoundingClientRect();return{x:r.left+r.width/2,y:r.top+r.height/2}})()");
  await mouse("mousePressed",xy);await mouse("mouseReleased",xy);
  await expect("document.querySelector('#readings').innerText.includes('点选位置')");
  await mouse("mousePressed",xy);await mouse("mouseMoved",{...xy,x:xy.x+65,y:xy.y-12,buttons:1});
  await mouse("mouseReleased",{...xy,x:xy.x+65,y:xy.y-12});
  await click("#terrainPlus");
  await delay(600);
  await detailReady();
  await click("#detailLock");
  await click("#detailOutline");
  await expect("new URL(location.href).searchParams.has('lock') && new URL(location.href).searchParams.has('outline')");
  await evaluate("Object.defineProperty(navigator,'clipboard',{value:{writeText:text=>window.copied=text}})");
  await click("#copyIsland");
  const location=await evaluate("window.copied");
  assert.equal(new URL(location).searchParams.get("v"),saved.id);
  await click("#leaveIsland");
  assert.equal(await evaluate("document.querySelector('#title').innerText"),"岛群 #3680");
  await send("Page.navigate",{url:location});
  await visible("reopened");
  await detailReady();
  assert.ok(await evaluate("['detailLock','detailOutline'].every(id=>document.getElementById(id).getAttribute('aria-pressed')==='true')"));
  assert.equal(await evaluate("location.href"),location);
  await click("#trail button:first-child");
  await visible("returned");
  await click("#leaveIsland");
  assert.equal(await evaluate("document.querySelector('#title').innerText"),"岛群 #3680");
  assert.deepEqual(errors,[]);
}
