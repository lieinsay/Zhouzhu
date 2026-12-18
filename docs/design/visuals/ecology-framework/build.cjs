// 只生成本目录的讨论图与离线查看页；不读取或运行游戏、生成器。
const fs = require('node:fs');
const path = require('node:path');
const chapters = [
  { id:'01-route', title:'逐种加入 · 从实际需求出发', kind:'一份整案的内容，不是五层审批或演化阶段', nodes:[
    ['添加需求','为什么现在需要它','景观、材料、食物或交互'],
    ['具体个体','它长什么样、怎样生活','形态、尺度与玩家接触'],
    ['生活与延续','在哪里、生长繁殖与死亡','只核对必需环境'],
    ['必需关系','已有对象或明确背景简化','缺项不自动扩展成新物种'],
    ['加入后的影响','与已有内容核对反馈','完整整案讨论后明确确认']
  ], notes:[
    '用户已定按需求逐种加入，不先建完整生态系统。实际需求与首个对象尚未选定。',
    '从具体个体出发；不因此自动要求所有生物逐个模拟，模拟粒度以后按需求讨论。',
    '解释本种怎样生活和延续，只核对成立所必需的环境与尺度，不预先遍历全世界。',
    '优先引用已有关系；背景简化须声明边界，关键缺项须讨论取舍，不无限展开依赖物种。',
    '这五项一起构成完整推荐方案，不逐项零散审批；明确确认本项以后才可讨论下一项。'
  ]},
  { id:'02-causality', title:'本种总因果 · 只展开必需关系', kind:'自然因果示意；添加需求不是生物形成原因', nodes:[
    ['必需环境与来源','本种直接需要的条件','引用现有数据并标明缺项'],
    ['个体生活与繁殖','生长、获取资源、延续','不预定具体物种或机制'],
    ['产物、死亡与去向','使用、转移、消耗和遗留','必要背景过程明确简化'],
    ['已有生物及相关活动','相遇、利用、竞争等','仅讨论直接相关的联系'],
    ['局部影响与反馈','作用回到环境和个体','无关地区与深时保留未知']
  ], edges:[[0,1],[1,2],[3,1],[2,4],[4,0],[4,1]], notes:[
    '只调查本种必需条件；不先闭合全球生境、养分循环、迁移网和演化历史。',
    '完整解释个体的生活与延续。具体机制、时间尺度和形态随对象讨论，不由环境唯一推得。',
    '必要来源与去向要能说明，但不必立刻给所有关联角色独立命名和设计物种。',
    '已有关系优先复用；可选丰富内容另列候选，不作为本项的默认前置。',
    '直接反馈和冲突需要说明，关键缺项不能冒充已满足；也不为凑需求设无限资源。'
  ]},
  { id:'03-existing', title:'现有机制 · 能复用什么，缺少什么', kind:'静态源码和正式资源表调查；未运行验收', nodes:[
    ['环境数据','地形、气候、天气、水系','新设计与正式包分列'],
    ['自然覆盖分类','温雨、坡度及土壤代理','并非完整生态群落'],
    ['资源与树木表现','林木资源片、散布与季相','并非物种谱系和种群账'],
    ['农田与作物','宜垦、弃耕、简化生长','并非完整水肥与生理模型'],
    ['本项需要的缺口','只核对与所选对象相关者','不要求先补全生物圈']
  ], edges:[[0,1],[1,2],[1,3],[2,4],[3,4]], notes:[
    '已有环境场可作为入口，但已确认水文方案、当前核心切片和正式世界数据不能混为一谈。',
    'soil 是岛龄等构成的代理，wet 主要按雨量等估计；不是土层米数或养分质量。',
    '正式6068资源表有针叶/混交/阔叶标签；这些只证明当前资源分类，不决定本轮物种。',
    '游戏以近水/肥地代理湿度，温度积雪调生长；现有成长倍率不作为生态尺度依据。',
    '保留的是初次静态调查线索。讨论具体生物时核对直接相关路径，缺少完整生物圈不阻碍开始。'
  ]},
  { id:'04-review', title:'审核方式 · 一种生物一份整案', kind:'逐种方式已定；具体需求和生物方案尚未选定', nodes:[
    ['只读调查','已有、简化、缺项','核对新方案关系'],
    ['整案与图解','来源→过程→结果→反馈','总图及分类SVG动画'],
    ['讨论与修改','讲清取舍、失败和未知','现实／设定／历史选择'],
    ['用户明确确认','已定／推荐／讨论／待验','不等于实现或验证通过'],
    ['后续对象','确认本项后才继续讨论','冲突回审，不自动扩展']
  ], notes:[
    '先读约定与相关已确认讨论；只读调查不改另一河流会话文件、进程和Git状态。',
    '每次一次给完整推荐及本种总图和分类动画，不先建整个生态系统，不把整案拆成零散问答。',
    '逐项区分现实参照、世界设定、历史选择；已有现实证据也不代表用户已采用。',
    '用户已定逐种方式，具体生物尚未确认；背景简化的确认不等于依赖物种已经设计完成。',
    '确认只允许继续讨论；不实现、不编译、不启动游戏、不重生成、不迁移、不提交或推送。'
  ]}
];
const esc = s => String(s).replaceAll('&','&amp;').replaceAll('<','&lt;').replaceAll('>','&gt;').replaceAll('"','&quot;');
function svg(c) {
  const n=c.nodes.length, duration=n*6;
  // 两列纵向布置，使独立SVG可在常规窗口清楚阅读。
  const positions=c.nodes.map((_,i)=>[35+(i%2)*335,105+Math.floor(i/2)*143]);
  const bottom=105+Math.ceil(n/2)*143;
  const edges=c.edges||c.nodes.slice(1).map((_,i)=>[i,i+1]);
  const scene=(step)=>{
    let out=edges.map(([a,b])=>{
      const [x,y]=positions[a],[u,v]=positions[b];
      const same=y===v;
      const d=b<a?`M${x} ${y+48} H14 V${v+48} H${u-9}`:same?`M${x+280} ${y+48} L${u-9} ${v+48}`:`M${x+140} ${y+96} C${x+140} ${y+121} ${u+140} ${v-28} ${u+140} ${v-7}`;
      return `<path d="${d}" fill="none" stroke="${b===step?'#286c60':'#9caaa5'}" stroke-width="${b===step?3:1.5}" marker-end="url(#arrow)"/>`;
    }).join('');
    out+=c.nodes.map((lines,i)=>{
      const [x,y]=positions[i],active=i===step;
      return `<g><rect x="${x}" y="${y}" width="280" height="96" rx="8" fill="${active?'#d5e9df':'#f2f3ed'}" stroke="${active?'#286c60':'#bcc6bf'}" stroke-width="${active?3:1}"/><text x="${x+14}" y="${y+27}" font-size="18" font-weight="bold">${i+1} ${esc(lines[0])}</text><text x="${x+14}" y="${y+53}" font-size="15">${esc(lines[1])}</text><text x="${x+14}" y="${y+77}" font-size="14" fill="#536b61">${esc(lines[2])}</text></g>`;
    }).join('');
    const [px,py]=positions[step];
    out+=`<circle cx="${px+264}" cy="${py+14}" r="4" fill="#286c60"><animate attributeName="r" values="4;7;4" dur="2s" repeatCount="indefinite"/></circle>`;
    return out;
  };
  return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 700 ${bottom+35}" role="img" aria-labelledby="title desc"><title id="title">${esc(c.title)}</title><desc id="desc">${esc(c.kind)}。${c.nodes.map((x,i)=>`${i+1} ${x.join('，')}`).join('；')}。非比例示意，图形秒数不对应世界时间。</desc><defs><marker id="arrow" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto"><path d="M0 0 L8 4 L0 8" fill="none" stroke="#617d72"/></marker></defs><rect width="700" height="${bottom+35}" fill="#fafaf5"/><g font-family="Microsoft YaHei,sans-serif" fill="#203e35"><text x="35" y="38" font-size="22" font-weight="bold">${esc(c.title)}</text><text x="35" y="69" font-size="14">${esc(c.kind)}</text>${c.nodes.map((_,i)=>{
    const values=Array.from({length:n+1},(_,j)=>j%n===i?1:0).join(';');
    const times=Array.from({length:n+1},(_,j)=>j/n).join(';');
    return `<g data-step="${i}" opacity="${i===0?1:0}"><animate attributeName="opacity" values="${values}" keyTimes="${times}" calcMode="discrete" dur="${duration}s" repeatCount="indefinite"/>${scene(i)}</g>`;
  }).join('')}<text x="35" y="${bottom+10}" font-size="14">逐种方式已定 · 生物未选 · 图示不是实现或生态验证</text></g></svg>`;
}
for(const c of chapters) fs.writeFileSync(path.join(__dirname,c.id+'.svg'),svg(c),'utf8');
const html=`<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>生态环境与生物圈 · 讨论框架</title><style>
*{box-sizing:border-box}body{margin:0;background:#f0f2eb;color:#203e35;font-family:'Microsoft YaHei',sans-serif}main{max-width:1120px;margin:auto;padding:24px}h1{font-size:26px;margin:8px 0}p{line-height:1.7}nav,.controls{display:flex;gap:8px;flex-wrap:wrap;margin:16px 0}button,select{font:inherit;color:inherit;background:#fafaf5;border:1px solid #aebfb3;border-radius:6px;padding:9px 12px}button[aria-selected=true],button[aria-current=step]{background:#d5e9df;border-color:#286c60}button:focus-visible,a:focus-visible,input:focus-visible{outline:3px solid #9272b5;outline-offset:3px}.layout{display:grid;grid-template-columns:minmax(0,700px) minmax(220px,1fr);gap:20px}.panel svg{display:block;width:100%;height:auto}.panel[hidden]{display:none}.steps{display:flex;flex-direction:column;gap:8px}.steps button{text-align:left}.controls input{flex:1;min-width:120px}#note{min-height:110px}a{color:#286c60}.status,footer{font-size:14px;color:#536b61}.toolbar{margin-top:0}aside h2{font-size:18px;margin-top:0}@media(max-width:850px){.layout{grid-template-columns:1fr}aside{max-width:700px}.steps{display:grid;grid-template-columns:1fr 1fr}}@media(max-width:500px){main{padding:16px 10px}.steps{grid-template-columns:1fr}.panel{overflow-x:auto}.panel svg{min-width:620px}.controls input{flex-basis:100%}}
</style></head><body><main><h1>生态环境与生物圈：按需求逐种加入</h1><p>实际需求 → 具体个体 → 生活延续 → 必需关系 → 加入后的影响</p><p class="status">逐种方式已由用户确定。首个需求与生物尚未选定；不要求先建完整生态系统。</p><nav aria-label="图解分类">${chapters.map((c,i)=>`<button type="button" aria-selected="${i===0}">${esc(c.title.split(' · ')[0])}</button>`).join('')}</nav><div class="layout"><section><div id="panels">${chapters.map((c,i)=>`<div class="panel" ${i?'hidden':''}>${svg(c)}</div>`).join('')}</div><div class="controls"><button id="prev" type="button">上一步</button><button id="play" type="button">播放</button><button id="next" type="button">下一步</button><button id="reset" type="button">重头</button><label for="progress">进度</label><input id="progress" type="range" min="0" step="0.01" value="0"><output id="count"></output></div></section><aside><h2 id="chapter"></h2><div id="steps" class="steps" aria-label="点选步骤"></div><p id="note" aria-live="polite"></p><p><a id="download">单独查看本类SVG</a></p><p><a href="../../DISCUSS-ECOLOGY.md">讨论记录与调查依据</a></p></aside></div><footer>非比例因果说明；播放秒数不代表世界时长。不运行游戏、生成器或任何物理模拟。</footer></main><script>
const chapters=${JSON.stringify(chapters)};
const panels=[...document.querySelectorAll('.panel')], svgs=panels.map(p=>p.querySelector('svg'));
// 每类独立SVG嵌入后，修正重复marker/title标识的文档作用域。
svgs.forEach((s,i)=>{s.querySelectorAll('[id]').forEach(e=>{e.id+='-'+i});s.setAttribute('aria-labelledby','title-'+i+' desc-'+i);s.querySelectorAll('[marker-end]').forEach(e=>e.setAttribute('marker-end','url(#arrow-'+i+')'));s.pauseAnimations();s.setCurrentTime(0)});
let current=0,playing=false,last=-1;
const play=document.getElementById('play'),progress=document.getElementById('progress'),steps=document.getElementById('steps');
function render(){const c=chapters[current],duration=c.nodes.length*6,time=svgs[current].getCurrentTime()%duration,step=Math.min(c.nodes.length-1,Math.floor(time/6));progress.value=time;document.getElementById('count').textContent=(step+1)+' / '+c.nodes.length;if(last!==step){last=step;[...steps.children].forEach((b,j)=>b.setAttribute('aria-current',j===step?'step':'false'));document.getElementById('note').textContent=c.notes[step]}}
function seek(t){playing=false;play.textContent='播放';svgs[current].pauseAnimations();svgs[current].setCurrentTime(Math.max(0,Math.min(chapters[current].nodes.length*6-.01,t)));render()}
function select(i){svgs.forEach(s=>s.pauseAnimations());current=i;last=-1;playing=false;panels.forEach((p,j)=>p.hidden=j!==i);document.querySelectorAll('nav button').forEach((b,j)=>b.setAttribute('aria-selected',j===i));const c=chapters[i];document.getElementById('chapter').textContent=c.title;document.getElementById('download').href=c.id+'.svg';progress.max=c.nodes.length*6-.01;steps.replaceChildren();c.nodes.forEach((n,j)=>{const b=document.createElement('button');b.type='button';b.textContent=(j+1)+' '+n[0];b.onclick=()=>seek(j*6+.01);steps.append(b)});seek(0)}
document.querySelectorAll('nav button').forEach((b,i)=>b.onclick=()=>select(i));play.onclick=()=>{playing=!playing;play.textContent=playing?'暂停':'播放';playing?svgs[current].unpauseAnimations():svgs[current].pauseAnimations()};document.getElementById('prev').onclick=()=>seek((last-1)*6+.01);document.getElementById('next').onclick=()=>seek((last+1)*6+.01);document.getElementById('reset').onclick=()=>seek(0);progress.oninput=()=>seek(Number(progress.value));select(0);function tick(){render();requestAnimationFrame(tick)}tick();
</script></body></html>`;
fs.writeFileSync(path.join(__dirname,'index.html'),html,'utf8');
console.log('已生成4类'+chapters.reduce((sum,c)=>sum+c.nodes.length,0)+'步SVG与离线查看页');
