// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(emitted),Object.keys(original));
function run(module,change,at,fault) {
  const trace=[];let leaked;
  const snapshot=c=>['first','second'].map(k=>{const d=Object.getOwnPropertyDescriptor(c,k);return d?[k,d.value,d.writable,d.enumerable,d.configurable]:[k];});
  const event=(...e)=>{trace.push(e);if(trace.length===at)throw fault;};
  class Base {}
  for(const name of ['first','second'])Object.defineProperty(Base,name,{set(v){event('setter',name,v,this===leaked);},configurable:true});
  module.install(Base,function(label,c){
    assert.equal(this,undefined);if(leaked)assert.equal(c,leaked);leaked=c;
    event(label,snapshot(c));
    if(label==='block-a') {
      if(change==='delete')delete c.first;
      if(change==='freeze')Object.freeze(c);
      if(change==='readonly')Object.defineProperty(c,'first',{writable:false});
    }
    return label;
  });
  try {const result=module.make();assert.equal(result,leaked);assert.equal(Object.getPrototypeOf(result),Base);return {trace,result:snapshot(result)};}
  catch(e){if(e instanceof assert.AssertionError)throw e;assert.ok(Object.is(e,fault)||e instanceof TypeError);return {trace,throw:Object.is(e,fault)?'injected':'TypeError',leaked:leaked&&snapshot(leaked)};}
}
let cases=0;
for(const change of ['none','delete','freeze','readonly'])for(let at=0;at<9;++at)for(const fault of [undefined,null,false,0,'fault',Symbol('fault'),{}]) {
  assert.deepEqual(run(emitted,change,at,fault),run(original,change,at,fault),`${change}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
