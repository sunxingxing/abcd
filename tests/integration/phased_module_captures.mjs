// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const [source, emitted] = process.argv.slice(2);
let serial = 0;
async function observe(text) {
  const module = await import('data:text/javascript;base64,' + Buffer.from(text + `\n// ${serial++}`).toString('base64'));
  const values = [module.run(3), module.run(-2)];
  module.replace(value => value * 7);
  values.push(module.run(4));
  module.replace(() => { throw new TypeError('replacement'); });
  values.push(module.run(0));
  module.replace(null);
  values.push(module.run(1));
  return values;
}
const original = readFileSync(source, 'utf8');
const expected = await observe(original);
assert.deepEqual(expected, [14, 'RangeError', 28, 'TypeError', 'TypeError']);
if (emitted) assert.deepEqual(await observe(readFileSync(emitted, 'utf8')), expected);
for (const mutant of [original.replace('late = value', 'late = () => 0'), original.replace('value + 11', 'value + 12')]) {
  assert.notDeepEqual(await observe(mutant), expected);
}
console.log(JSON.stringify({cases: expected.length, mutants: 2, decompiled: !!emitted}));
