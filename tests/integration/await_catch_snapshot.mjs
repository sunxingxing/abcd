// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original, emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original),Object.keys(emitted));
async function run(module,form,mode,count,at,fault) {
  const trace=[]; let calls=0, state=0;
  const event=(name,value)=>{trace.push([name,value]);if(trace.length===at)throw fault;};
  const receiver={get q(){event('q',state);return state;}};
  const o={get m(){event('get m',state);return function(v){assert.equal(this,o);event('call m',v);return v;};}};
  const make=function(){
    assert.equal(this,undefined); const n=++calls;event('make',n);
    if(mode===0)return n;
    const thenable={get then(){event('get then',n);return function(resolve,reject){
      assert.equal(this,thenable);
      event('then',n);state=n;event('mutate',n);
      if(mode===2)reject(fault);else resolve(n);
    };}}; return thenable;
  };
  const normalize=x=>Object.is(x,fault)?'fault':x instanceof Error?x.name:x;
  try {const value=await module[form].call(receiver,o,make,count);return {trace,value:Array.isArray(value)?value.map(normalize):normalize(value)};}
  catch(e){if(e instanceof assert.AssertionError)throw e;return {trace,outer:normalize(e)};}
}
let cases=0;
for(const form of Object.keys(original))for(const mode of [0,1,2])for(const count of [0,1,2,200,201])
for(const at of [0,1,2,3,4,5,6,7,8,9,10,15])for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
  assert.deepEqual(await run(emitted,form,mode,count,at,fault),await run(original,form,mode,count,at,fault),`${form}/${mode}/${count}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
