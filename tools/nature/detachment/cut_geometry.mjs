// 在原材料坐标中量与留床岩格相接的侧壁。外缘取俯视投影边，包含直壁高度为零的边。
export function fractureGeometry(bed,rock,mask) {
  const {n,area,size,step}=bed;
  const columns=new Uint8Array(area);
  for(let i=0;i<size;i++) if(mask[i]) columns[i%area]=1;
  let perimeter=0,wall=0,sides=0,taper=0;
  const dirs=[-1,1,-n,n];
  for(let j=0;j<area;j++) if(columns[j])
    for(const d of dirs) if(!columns[j+d]) perimeter++;
  // 纵向各跨 240 m，两个区间的边界都至少后退一格。整段必须落在同一条连续剖线上。
  // 只统计上下高度都有对应侧壁的持续收窄，排除断崖直接转为平底造成的假斜面。
  const reach=240/step*area;
  if(!Number.isInteger(240/step)) throw Error("格距不能整分侧壁采样间距");
  for(let i=0;i<size;i++) if(mask[i]) for(const d of dirs) {
    const j=i+d;
    if(!rock[j] || mask[j]) continue;
    sides++;
    if(!columns[j%area]) wall++;
    const up=i-reach,down=i+reach;
    if(!mask[up] || !mask[up+d] || !rock[down] || mask[down]) continue;
    let u=up+d;
    while(mask[u+d]) u+=d;
    if(!rock[u+d]) continue;
    let back=i;
    while(mask[back] && mask[back-reach] && !mask[back+reach]) back-=d;
    if(mask[back] && mask[back-reach] && mask[back+reach]) taper++;
  }
  return {edgeM:perimeter?step*wall/perimeter:0,taperShare:sides?taper/sides:0,sides,taper,wall,perimeter};
}

export function difference(a,b) {
  let union=0,changed=0;
  for(let i=0;i<a.length;i++) {
    union+=a[i]|b[i];
    changed+=a[i]^b[i];
  }
  return {union,changed,ratio:union?changed/union:0};
}
