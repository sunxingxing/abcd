// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = p => import('data:text/javascript;base64,' + Buffer.from(readFileSync(p)).toString('base64'));
const [original, emitted] = await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original), Object.keys(emitted));
function run(module, form, flag, inner, at, fault, value) {
  const trace = [], saved = [];
  const normalize = x => Object.is(x, fault) ? ['fault'] : x instanceof Error ? ['error', x.name] : x;
  const observe = f => { try { return ['value', normalize(f())]; } catch(e) { return ['throw', normalize(e)]; } };
  const event = name => { trace.push(name); if (trace.length === at) throw fault; };
  const o = {
    get flag() { event('flag'); return flag; },
    get inner() { event('inner'); return inner; },
    get before() { event('get before'); return function(f) { assert.equal(this,o); saved.push(f); trace.push(observe(f)); event('before'); }; },
    get start() { event('get start'); return function() { assert.equal(this,o); event('start'); return value; }; },
    get after() { event('get after'); return function(f) { assert.equal(this,o); trace.push(observe(f)); event('after'); }; }
  };
  // Separate activations must preserve independent captured cells, including
  // closures retained before initialization that subsequently throws.
  for (let i=0;i<2;++i) {
    try { const f=module[form](o); trace.push(f === null ? ['null'] : observe(f)); }
    catch(e) { if(e instanceof assert.AssertionError)throw e; trace.push(['outer',normalize(e)]); }
    value = {iteration:i};
  }
  return {trace, saved:saved.map(observe)};
}
let cases=0;
for(const form of Object.keys(original)) for(const flag of [false,true,0,1,null,undefined,{},Symbol('flag')])
for(const inner of [false,true]) for(let at=0;at<20;++at)
for(const fault of [undefined,null,0,Symbol('fault'),{}]) for(const value of [undefined,null,0,Symbol('value'),{}]) {
  assert.deepEqual(run(emitted,form,flag,inner,at,fault,value),run(original,form,flag,inner,at,fault,value),`${form}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
