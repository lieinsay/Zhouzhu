import assert from "node:assert/strict";
import {setTimeout as delay} from "node:timers/promises";

// 从同一版种子 42 的已展开群开始。只使用浏览器事件，不直接修改相机。
export async function checkFlight({send,evaluate,expect,click,snap,base,saved,errors}) {
  const stage="new URL(location.href).searchParams.get('view')";
  const wheel=async(id,deltaY)=>{
    const xy=await evaluate("(()=>{const r=document.getElementById('"+id+"').getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()");
    await send("Input.dispatchMouseEvent",{type:"mouseWheel",...xy,deltaX:0,deltaY});
    await delay(260);
  };
  const service=await (await fetch(base+"api/atlas/"+saved.id)).json();
  assert.ok(service.groups.some(r=>r.node===3680 && r.state==="ready"),"请先展开本版 3680 群");
  await send("Page.navigate",{url:base+"?v="+saved.id+"&group=3680&zoom=20"});
  await expect("document.querySelector('#atlasCount')?.textContent.includes('8000')");
  await click("#coverage");
  if(service.groups.find(r=>r.node===3680)?.audit) {
    await click("#openAtlas");
    await evaluate("document.querySelector('#atlasFilter').value='3680';document.querySelector('#atlasFilter').dispatchEvent(new Event('input'))");
    await expect("document.querySelector('#atlasList').textContent.includes('逐岛')");
    await evaluate("[...document.querySelectorAll('#atlasList button')].find(b=>b.textContent==='逐岛').click()");
    await expect("document.querySelectorAll('#auditDetail tr').length===25");
    await click("#showReview");
    await expect("new URL(location.href).searchParams.get('coverage')==='review'");
  }
  await send("Page.reload",{ignoreCache:true});
  await expect("document.querySelector('#coverage')?.getAttribute('aria-pressed')==='true' && new URL(location.href).searchParams.has('coverage') && document.querySelector('#atlasCount').textContent.includes('8000')");
  await snap("flight-planet");
  for(let i=0;i<3;i++)await wheel("sphere",-240);
  await expect(stage+"==='group'");
  await evaluate("document.querySelector('#islandSelect').value='4';document.querySelector('#islandSelect').dispatchEvent(new Event('change'))");
  await click("#zoomIsland");
  await delay(350);
  for(let i=0;i<4;i++)await wheel("relief",-220);
  await expect(stage+"==='island'");
  assert.equal(await evaluate("document.querySelector('#islandSelect').value"),"4");
  await click("#seeInside");
  await expect("!document.querySelector('#underground').hidden");
  for(let k=0;k<=6;k++) {
    await evaluate("document.querySelector('#terrainLayer').value='"+k+"';document.querySelector('#terrainLayer').dispatchEvent(new Event('change'))");
    await delay(100);
    assert.equal(await evaluate("document.querySelector('#relief').getContext('webgl2').getError()"),0);
  }
  await snap("flight-island");
  for(let i=0;i<6 && await evaluate(stage)==="island";i++)await wheel("relief",240);
  await expect(stage+"==='group'");
  await snap("flight-group");
  for(let i=0;i<14 && await evaluate(stage)==="group";i++)await wheel("relief",240);
  await expect("document.querySelector('#islands').hidden && "+stage+"===null");
  assert.equal(await evaluate("new URL(location.href).searchParams.get('group')"),"3680");
  assert.deepEqual(errors,[]);
  console.log("行星、群、单岛双向缩放与七个静态图层通过");
}
