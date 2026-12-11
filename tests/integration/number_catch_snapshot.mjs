// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original),Object.keys(emitted));
async function run(module,form,flag,count,mode,at,fault) {
 const trace=[];let state=0;
 const event=(name,v)=>{trace.push([name,v]);if(trace.length===at)throw fault;};
 const o={get start(){event('get start',state);return function(){assert.equal(this,o);event('start',state);
  if(mode===0)return 7;
  const thenable={get then(){event('get then',state);return function(resolve,reject){assert.equal(this,thenable);event('then',state);state=9;if(mode===2)reject(fault);else resolve(7);};}};return thenable;
 };},get m(){event('get m',state);return function(v){assert.equal(this,o);event('m',v);return v;};}};
 const limit=mode===3?{[Symbol.toPrimitive](hint){event('limit',hint);return count;}}:count;
 const normalize=v=>Object.is(v,fault)?'fault':v instanceof Error?v.name:Array.isArray(v)?v.map(normalize):v;
 try{return {trace,value:normalize(await module[form](o,flag,limit))};}
 catch(e){if(e instanceof assert.AssertionError)throw e;return {trace,outer:normalize(e)};}
}
let cases=0;
for(const form of Object.keys(original))for(const flag of [undefined,null,0,Symbol('flag')])
for(const count of [-1,0,1,2,200,201])for(const mode of [0,1,2,3])
for(let at=0;at<20;++at)for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
 assert.deepEqual(await run(emitted,form,flag,count,mode,at,fault),await run(original,form,flag,count,mode,at,fault),`${form}/${count}/${mode}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
