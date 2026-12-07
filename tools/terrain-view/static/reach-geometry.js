'use strict';

// Both sets consist of non-overlapping convex pieces clipped from source triangles.
function commonWetArea(first, second) {
  function signedArea(points) {
    if (points.length < 3) return 0;
    const [x, z] = points[0];
    let twice = 0;
    for (let i = 2; i < points.length; i++) {
      const [ax, az] = points[i - 1], [bx, bz] = points[i];
      twice += (ax - x) * (bz - z) - (az - z) * (bx - x);
    }
    return twice / 2;
  }
  function pieces(components) {
    return components.flatMap(c => c.polygons).map(points => {
      const xs = points.map(p => p[0]), zs = points.map(p => p[1]);
      return {points, x0: Math.min(...xs), x1: Math.max(...xs), z0: Math.min(...zs), z1: Math.max(...zs)};
    });
  }
  const a = pieces(first), b = pieces(second);
  let total = 0;
  for (const left of a) for (const right of b) {
    if (left.x1 <= right.x0 || right.x1 <= left.x0 || left.z1 <= right.z0 || right.z1 <= left.z0) continue;
    const clip = right.points, orientation = Math.sign(signedArea(clip));
    if (!orientation) continue;
    let region = left.points;
    for (let i = 0; i < clip.length && region.length; i++) {
      const [x,z] = clip[i], next = clip[(i+1) % clip.length], dx = next[0]-x, dz = next[1]-z;
      const side = p => orientation * (dx*(p[1]-z) - dz*(p[0]-x));
      const cut = [];
      let p = region[region.length-1], d = side(p);
      for (const q of region) {
        const e = side(q);
        if ((d < 0) !== (e < 0)) {
          const t = d/(d-e);
          cut.push([p[0]+t*(q[0]-p[0]),p[1]+t*(q[1]-p[1])]);
        }
        if (e >= 0) cut.push(q);
        p = q; d = e;
      }
      region = cut;
    }
    total += Math.abs(signedArea(region));
  }
  return total;
}

if (typeof module !== 'undefined') module.exports = {commonWetArea};
