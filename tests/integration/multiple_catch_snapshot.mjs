// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original),Object.keys(emitted));
async function run(module,flag,q,mode,at,fault) {
 const trace=[];let call=0,state=0;
 const event=(name,v)=>{trace.push([name,v]);if(trace.length===at)throw fault;};
 const o={get start(){event('get start',state);return function(){assert.equal(this,o);const n=++call;event('start',n);
  if(mode===0)return n*7;
  const t={get then(){event('get then',n);return function(resolve,reject){assert.equal(this,t);event('then',n);state=n;if(mode===n)reject(fault);else resolve(n*7);};}};return t;
 };},get left(){event('get left',state);return {get q(){event('get q',state);return q;}};},
 get yes(){event('get yes',state);return function(v){assert.equal(this,o);event('yes',v);return v;};},
 get m(){event('get m',state);return function(v){assert.equal(this,o);event('m',v);return v;};}};
 const normalize=v=>Object.is(v,fault)?'fault':v instanceof Error?v.name:Array.isArray(v)?v.map(normalize):v;
 try{return {trace,value:normalize(await module.multiple(o,flag))};}
 catch(e){if(e instanceof assert.AssertionError)throw e;return {trace,outer:normalize(e)};}
}
let cases=0;
for(const flag of [undefined,null,false,0,'',true,Symbol('flag'),{}])
for(const q of [false,true,0,{}])for(const mode of [0,1,2,3])
for(let at=0;at<24;++at)for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
 assert.deepEqual(await run(emitted,flag,q,mode,at,fault),await run(original,flag,q,mode,at,fault),`${mode}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
