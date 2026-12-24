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
  for(const [i,name] of [[2,"pool"],[3,"bay"],[4,"cliff"],[5,"inlet"],[7,"join"]]) {
    await click("#locations button:nth-child("+i+")");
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
  await click("#seeIsland");
  await visible("ordinary-whole");
  await click("#locations button:first-child");
  await visible("ordinary-near");
  const xy=await evaluate("(()=>{const r=document.querySelector('#relief').getBoundingClientRect();return{x:r.left+r.width/2,y:r.top+r.height/2}})()");
  await mouse("mousePressed",xy);await mouse("mouseReleased",xy);
  await expect("document.querySelector('#readings').innerText.includes('点选位置')");
  await mouse("mousePressed",xy);await mouse("mouseMoved",{...xy,x:xy.x+65,y:xy.y-12,buttons:1});
  await mouse("mouseReleased",{...xy,x:xy.x+65,y:xy.y-12});
  await click("#terrainPlus");
  await delay(600);
  await evaluate("Object.defineProperty(navigator,'clipboard',{value:{writeText:text=>window.copied=text}})");
  await click("#copyIsland");
  const location=await evaluate("window.copied");
  assert.equal(new URL(location).searchParams.get("v"),saved.id);
  await click("#leaveIsland");
  assert.equal(await evaluate("document.querySelector('#title').innerText"),"岛群 #3680");
  await send("Page.navigate",{url:location});
  await visible("reopened");
  assert.equal(await evaluate("location.href"),location);
  await click("#trail button:first-child");
  await visible("returned");
  await click("#leaveIsland");
  assert.equal(await evaluate("document.querySelector('#title').innerText"),"岛群 #3680");
  assert.deepEqual(errors,[]);
}
