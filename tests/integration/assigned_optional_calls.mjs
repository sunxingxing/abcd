// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=path=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(path,'utf8')).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(emitted),Object.keys(original));
function observe(fn,name,childKind,methodKind,point,failure) {
  const trace=[],token={},result={value:'result'},owner={}; let reads=0,args=0;
  const event=(...e)=>{trace.push(e);if(trace.length===point)throw failure;};
  const argument=()=>{event('argument',++args);return name==='computed' && args===1 ? 'm' : token;};
  const method=function(...values) {
    assert.equal(this,owner); event('call',values.length);
    for (const value of values) {
      const item=Array.isArray(value) ? value[0] : value;
      if ('callback' in item) {event('callback');assert.equal(item.callback(),token);}
      else assert.equal(item.value,token);
    }
    return methodKind==='callable-null' ? null : methodKind==='callable-undefined' ? undefined : result;
  };
  Object.defineProperty(owner,'m',{configurable:true,get() {
    event('method',++reads);
    // A second member evaluation must be observable, including after argument
    // construction. The native optional call must keep the first Reference.
    Object.defineProperty(owner,'m',{get(){assert.fail('replayed member');}});
    return typeof methodKind==='string' && methodKind.startsWith('callable') ? method : methodKind;
  }});
  const o=name==='plain' ? owner : {get child(){event('child');return childKind==='owner' ? owner : childKind;}};
  try {
    const value=fn(o,argument);
    return {trace,result:value===result ? 'identity' : value};
  } catch(error) {
    if(error instanceof assert.AssertionError)throw error;
    if(Object.is(error,failure))return {trace,error:'injected'};
    assert.equal(error.name,'TypeError');return {trace,error:'TypeError'};
  }
}
let cases=0;
for(const name of Object.keys(original))
  for(const child of ['owner',null,undefined,false,0,''])
    for(const method of ['callable','callable-null','callable-undefined',null,undefined,false,0,'']) {
      const baseline=observe(original[name],name,child,method,0,{});
      for(let point=0;point<=baseline.trace.length;++point)
        for(const failure of [undefined,null,false,0,Symbol('failure'),{}]) {
          assert.deepEqual(observe(emitted[name],name,child,method,point,failure),
            observe(original[name],name,child,method,point,failure),`${name}/${String(child)}/${String(method)}/${point}`);
          ++cases;
        }
    }
console.log(JSON.stringify({functions:Object.keys(original).length,cases}));
