// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original),Object.keys(emitted));
async function run(module,form,flag,right,mode,at,fault) {
 const trace=[];let state=0;
 const event=(name,v)=>{trace.push([name,v]);if(trace.length===at)throw fault;};
 const child={get q(){assert.equal(this,child);event('q',state);return right;}};
 const o={
  get start(){event('get start',state);return function(){assert.equal(this,o);event('call start',state);
   if(mode===0)return 7;
   const thenable={get then(){event('get then',state);return function(resolve,reject){assert.equal(this,thenable);event('then',state);state=9;if(mode===2)reject(fault);else resolve(7);};}};return thenable;
  };},
  get left(){event('left',state);return child;},
  get yes(){event('get yes',state);return function(v){assert.equal(this,o);event('call yes',v);return ['yes',v];};},
  get m(){event('get m',state);return function(v){assert.equal(this,o);event('call m',v);return ['no',v];};}
 };
 const normalize=v=>Object.is(v,fault)?'fault':v instanceof Error?v.name:Array.isArray(v)?v.map(normalize):v;
 try{return {trace,value:normalize(await module[form](o,flag))};}
 catch(e){if(e instanceof assert.AssertionError)throw e;return {trace,outer:normalize(e)};}
}
let cases=0;
for(const form of Object.keys(original))for(const flag of [undefined,null,false,0,'',1,Symbol('flag'),{}])
for(const right of [undefined,null,false,0,'',1,Symbol('rhs'),{}])for(const mode of [0,1,2])
for(let at=0;at<20;++at)for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
 assert.deepEqual(await run(emitted,form,flag,right,mode,at,fault),await run(original,form,flag,right,mode,at,fault),`${form}/${mode}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
