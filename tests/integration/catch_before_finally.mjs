// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=path=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(path,'utf8')).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(emitted),Object.keys(original));
function observe(module,name,input,swap,force,point,fault) {
  const trace=[],result={},replacement={},pending={};
  const value=v=>v===result?'result':v===replacement?'replacement':v;
  const event=(...e)=>{trace.push(e.map(value));if(trace.length===point)throw fault;};
  const service={get run(){event('get-run');return function(x){assert.equal(this,service);event('call',x);if(force)throw pending;return result;};}};
  const o={get fallback(){event('fallback');if(swap)module.install({run(){assert.fail('callee reference was replaced');}});return input;},
    caught(r,e){assert.equal(this,o);assert.ok(e===pending||Object.is(e,fault));event('catch',r,e===pending?'pending':'injected');},
    final(r){assert.equal(this,o);event('finally',r);return replacement;}};
  module.install(service);
  try {const r=module[name](o,input);return {trace,result:value(r)};}
  catch(e){if(e instanceof assert.AssertionError)throw e;assert.ok(e===pending||Object.is(e,fault));return {trace,throw:e===pending?'pending':'injected'};}
}
let cases=0;
for(const name of ['direct','escaping'])for(const input of [undefined,null,false,0,'',7])for(const swap of [false,true])for(const force of [false,true]) {
  const baseline=observe(original,name,input,swap,force,0,{});
  // Include injection inside catch and finally, reached only after earlier errors.
  for(let point=0;point<=baseline.trace.length+3;++point)for(const fault of [undefined,null,0,false,Symbol('fault'),{}]) {
    assert.deepEqual(observe(emitted,name,input,swap,force,point,fault),observe(original,name,input,swap,force,point,fault),`${name}/${String(input)}/${swap}/${point}`);++cases;
  }
}
console.log(JSON.stringify({cases}));
