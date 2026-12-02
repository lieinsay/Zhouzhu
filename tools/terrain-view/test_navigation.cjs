// 在已启动的本机地形服务上，以独立的 Chrome 配置验证真实鼠标输入。
const assert = require('node:assert/strict');
const {spawn} = require('node:child_process');
const {once} = require('node:events');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {setTimeout: delay} = require('node:timers/promises');

async function until(read, timeout = 20000) {
  const end = Date.now() + timeout;
  while (Date.now() < end) {
    const value = await read();
    if (value) return value;
    await delay(80);
  }
  throw Error('等待地形页或浏览器超时');
}

async function connect(url) {
  const socket = new WebSocket(url);
  await once(socket, 'open');
  let seq = 0;
  const calls = new Map();
  socket.addEventListener('message', event => {
    const reply = JSON.parse(event.data), call = calls.get(reply.id);
    if (!call) return;
    calls.delete(reply.id);
    if (reply.error) call.reject(Error(reply.error.message));
    else call.resolve(reply.result);
  });
  socket.addEventListener('close', () => {
    for (const call of calls.values()) call.reject(Error('浏览器调试连接已关闭'));
    calls.clear();
  });
  return {
    socket,
    send(method, params = {}) {
      const id = ++seq;
      return new Promise((resolve, reject) => {
        calls.set(id, {resolve, reject});
        socket.send(JSON.stringify({id, method, params}));
      });
    }
  };
}

async function check(page, url) {
  async function read(expression) {
    const reply = await page.send('Runtime.evaluate', {expression, returnByValue: true});
    if (reply.exceptionDetails) throw Error(reply.exceptionDetails.exception?.description || reply.exceptionDetails.text);
    return reply.result.value;
  }
  const mouse = (type, x, y, extra) => page.send('Input.dispatchMouseEvent', {type, x, y, ...extra});
  // 读取分享链接使用的机位坐标。测试不写入系统剪贴板。
  const camera = () => read("new URL(viewURL(true), location.href).searchParams.get('camera').split(',').map(Number)");
  await page.send('Emulation.setDeviceMetricsOverride', {width: 1100, height: 650, deviceScaleFactor: 1, mobile: false});
  await page.send('Page.navigate', {url});
  await until(() => read("document.getElementById('busy')?.hidden && document.getElementById('lineLength')?.textContent"));
  await read('window.scrollTo(0,90)');
  await until(() => read('window.scrollY > 0'));
  const rect = await read("document.getElementById('stage').getBoundingClientRect().toJSON()");
  const x = Math.round(rect.left + (rect.right - rect.left) * .3);
  const y = Math.round(rect.top + (rect.bottom - rect.top) * .35);
  const outside = Math.round(rect.right + 45);
  assert.equal(await read(`document.elementFromPoint(${x},${y})?.id`), 'terrain');
  const top = await read('window.scrollY');
  await read(`window.dragAudit = {maxScroll: 0, middleDefaultCancelled: false};
    document.addEventListener('scroll', () => {
      dragAudit.maxScroll = Math.max(dragAudit.maxScroll, Math.abs(scrollY - ${top}));
    });
    document.addEventListener('pointerdown', e => {
      if (e.isTrusted && e.button === 1) dragAudit.middleDefaultCancelled = e.defaultPrevented;
    });`);
  const before = await camera();
  await mouse('mouseMoved', x, y, {});
  await mouse('mousePressed', x, y, {button: 'middle', buttons: 4, clickCount: 1});
  await mouse('mouseMoved', x + 65, y + 90, {buttons: 4});
  await delay(420);
  const during = await camera();
  await mouse('mouseMoved', outside, y + 100, {buttons: 4});
  await delay(200);
  await mouse('mouseReleased', outside, y + 100, {button: 'middle', buttons: 0, clickCount: 1});
  await delay(160);
  const after = await camera();
  await mouse('mouseMoved', x, y, {});
  await delay(180);
  const measurements = await read('dragAudit');
  const distance = (a, b) => Math.hypot(a[0] - b[0], a[2] - b[2]);
  const insidePan = distance(before, during), outsidePan = distance(during, after);
  console.log(`中键拖动时页面滚动 ${measurements.maxScroll} px，地图在框内、外分别平移 ${insidePan.toFixed(2)} m、${outsidePan.toFixed(2)} m。`);
  assert.equal(measurements.maxScroll, 0, '拖动中网页发生滚动');
  assert.ok(measurements.middleDefaultCancelled, '中键按下的浏览器默认动作未取消');
  assert.ok(insidePan > 1 && outsidePan > 1, '地图未连续平移到视图外');
  assert.deepEqual(after.slice(3), before.slice(3), '平移改变了旋转角或缩放');
  assert.deepEqual(await camera(), after, '释放中键后地图仍在移动');

  await mouse('mousePressed', x, y, {button: 'left', buttons: 1, clickCount: 1});
  await mouse('mouseMoved', x + 40, y, {buttons: 1});
  await mouse('mouseReleased', x + 40, y, {button: 'left', buttons: 0, clickCount: 1});
  assert.notEqual((await camera())[3], after[3], '左键拖动没有旋转地图');

  await mouse('mouseWheel', x, y, {deltaX: 0, deltaY: -80});
  await until(async () => (await camera())[5] < after[5]);
  assert.equal(await read('window.scrollY'), top, '视图内滚轮同时滚动了页面');
  await mouse('mouseWheel', outside, y, {deltaX: 0, deltaY: 120});
  await until(() => read(`window.scrollY > ${top}`));
  console.log('松手停止平移，左键可旋转，图内滚轮缩放，图外滚轮翻页。');

  const canCompare = await read("!document.getElementById('formationSwap').hidden");
  if (process.env.TERRAIN_REQUIRE_PAIR) assert.ok(canCompare, '缺少两份真实成形床面');
  if (canCompare) {
    const pose = () => read('[...add(camera.target,scene.origin),camera.yaw,camera.pitch,camera.distance]');
    const locked = await pose();
    const line = await read('section.line');
    const source = await read('scene.sha256');
    await read("document.getElementById('formationSwap').click()");
    await until(() => read("scene?.formation?.after && !!section?.formed && document.getElementById('busy').hidden"), 45000);
    const newSource = await read('scene.sha256');
    assert.notEqual(newSource, source);
    const moved = await pose();
    moved.forEach((value, i) => assert.ok(Math.abs(value - locked[i]) < 1e-7));
    assert.deepEqual(await read('section.line'), line);
    assert.equal(await read('mode'), 'base');
    const readings = await read('section.formed.map(p=>p?.slice(0,2))');
    assert.ok(readings.some(p => p && Math.abs(p[1] - p[0]) > .001));
    assert.equal(await read("document.getElementById('plotTrial').textContent"), '输土后床面');
    await read("document.getElementById('formationSwap').click()");
    await until(() => read('scene?.formation?.after===false && !!section?.formed'), 45000);
    assert.deepEqual(await read('section.formed.map(p=>p?.slice(0,2))'), readings);
    assert.equal(await read('scene.sha256'), source);
    console.log('同一世界机位和剖线往返切换两份独立源包，实测高程逐点对应。');
  }
}

async function main() {
  const chrome = process.argv[2] || process.env.CHROME_BIN ||
      (process.platform === 'win32' ? path.join(process.env.ProgramFiles, 'Google/Chrome/Application/chrome.exe') : 'chromium');
  const root = fs.realpathSync(os.tmpdir());
  const profile = fs.mkdtempSync(path.join(root, 'zhouzhu-pan-'));
  const child = spawn(chrome, [
    '--headless=new', '--window-size=1200,850', '--no-first-run', '--disable-background-networking', '--disable-sync',
    '--enable-unsafe-swiftshader', '--remote-debugging-port=0', '--user-data-dir=' + profile, 'about:blank'
  ], {windowsHide: true, stdio: 'ignore'});
  const closed = new Promise(resolve => child.once('close', resolve));
  let page;
  try {
    await once(child, 'spawn');
    const portFile = path.join(profile, 'DevToolsActivePort');
    const port = await until(() => fs.existsSync(portFile) && Number(fs.readFileSync(portFile, 'utf8').split(/\r?\n/)[0]));
    const list = await (await fetch('http://127.0.0.1:' + port + '/json/list')).json();
    page = await connect(list.find(target => target.type === 'page').webSocketDebuggerUrl);
    const url = new URL(process.env.TERRAIN_VIEW_URL || 'http://127.0.0.1:8648/');
    url.search = new URLSearchParams({source: 'terrain-sample-v3', node: 6068, island: 1, station: 'corner', mode: 'trial'});
    await check(page, url.href);
  } finally {
    if (page) {
      await Promise.race([page.send('Browser.close').catch(() => {}), delay(1000)]);
      page.socket.close();
    }
    const finished = await Promise.race([closed.then(() => true), delay(2000, false)]);
    if (!finished) child.kill();
    await closed;
    assert.equal(path.dirname(fs.realpathSync(profile)), root);
    fs.rmSync(profile, {recursive: true, force: true, maxRetries: 5, retryDelay: 150});
  }
}
main().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
