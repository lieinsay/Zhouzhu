const assert = require('node:assert/strict');
const test = require('node:test');
const {commonWetArea} = require('./static/reach-geometry.js');

test('两种三角剖分只计同址湿面，反向绕序、部分重叠和点接触均有效', () => {
  const square = [{polygons:[[[0,0],[2,0],[2,2]], [[0,0],[2,2],[0,2]]]}];
  const rect = (x, z) => [{polygons:[[[x,z],[x,z+2],[x+2,z+2],[x+2,z]]]}];
  assert.equal(commonWetArea(square, rect(0,0)),4);
  assert.equal(commonWetArea(rect(1,1), square),1);
  assert.equal(commonWetArea(square, rect(2,2)),0);
  assert.equal(commonWetArea(square, []),0);
});
