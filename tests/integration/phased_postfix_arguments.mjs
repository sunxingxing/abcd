// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = p => import('data:text/javascript;base64,' + Buffer.from(readFileSync(p)).toString('base64'));
const [original, emitted] = await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original), Object.keys(emitted));
async function run(module, form, kind, mode, at, fault) {
  const trace = [];
  const event = (name, value) => { trace.push([name, value]); if (trace.length === at) throw fault; };
  const initial = ['number-object','bigint-object','throw-object'].includes(kind) ? {
    valueOf() { event('valueOf',kind); if(kind==='throw-object')throw fault; return kind==='bigint-object'?2n:2; }
  } : kind;
  const a = new Proxy({}, {get(target,key) { event('index',key); return 'element:'+String(key); }});
  const o = {
    get m() { event('get m'); return function(...args) { assert.equal(this,o); event('call',args); }; },
    get start() { event('get start'); return function() { assert.equal(this,o); event('start');
      return mode===0 ? undefined : {then(resolve,reject) { event('then'); mode===2?reject(fault):resolve(); }};
    }; }
  };
  const normalize = v => Object.is(v,fault)?['fault']:v===initial && typeof initial==='object' && initial!==null?['initial']:
    v instanceof Error?['error',v.name]:Array.isArray(v)?v.map(normalize):v;
  try {
    const value=await (form==='direct'?module[form](o,initial):module[form](o,a,initial));
    return {trace:normalize(trace),value:normalize(value)};
  } catch(e) {
    if(e instanceof assert.AssertionError)throw e;
    return {trace:normalize(trace),outer:normalize(e)};
  }
}
let cases=0;
for(const form of Object.keys(original)) for(const kind of [0,1,-1,2n,'3','bad',null,undefined,true,Symbol('input'),'number-object','bigint-object','throw-object'])
for(const mode of [0,1,2]) for(let at=0;at<17;++at) for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
  assert.deepEqual(await run(emitted,form,kind,mode,at,fault),await run(original,form,kind,mode,at,fault),`${form}/${String(kind)}/${mode}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
