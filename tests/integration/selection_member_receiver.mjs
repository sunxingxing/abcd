// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original),Object.keys(emitted));
function run(module,form,aKind,bKind,swap,at,fault) {
  const trace=[],a={},b={},result={};
  const event=(...args)=>{trace.push(args);if(trace.length===at)throw fault;};
  const tag=e=>Object.is(e,fault)?'injected':e instanceof TypeError?'TypeError':assert.fail('unexpected exception');
  const returned=()=>[undefined,null,b][bKind];
  Object.defineProperty(a,'f',{get(){assert.equal(this,a);event('get f');return function(){assert.equal(this,a);event('call f');return returned();};}});
  Object.defineProperty(a,'g',{get(){assert.equal(this,a);event('get a.g');return function(){assert.equal(this,a);event('call a.g');return 'a.g result';};}});
  Object.defineProperty(a,'b',{get(){assert.equal(this,a);event('get b');return returned();}});
  Object.defineProperty(b,'g',{get(){assert.equal(this,b);event('get g');return function(...args){assert.equal(this,b);event('call g',...args);return 'g result';};}});
  Object.defineProperty(result,'h',{get(){assert.equal(this,result);event('get h');return function(){assert.equal(this,result);event('call h');return 'h result';};}});
  const o={};
  Object.defineProperty(o,'m',{configurable:true,get(){assert.equal(this,o);event('get m');return function(...args){assert.equal(this,o);event('call m',...args);return result;};}});
  const x={fallback(){assert.equal(this,x);event('fallback');return returned();},pick(){assert.equal(this,x);event('pick');return aKind===2;},key(){assert.equal(this,x);event('key');return 'f';},arg(){assert.equal(this,x);event('arg');return 'arg';},last(){assert.equal(this,x);event('last');return 'last';}};
  Object.defineProperty(x,'a',{get(){assert.equal(this,x);event('get a');if(swap)Object.defineProperty(o,'m',{value:function(...args){assert.equal(this,o);event('replacement m',...args);return result;}});return [undefined,null,a,false,0,"",NaN][aKind];}});
  try {const value=module[form](o,x);return {trace,result:value===result?'result':value};}
  catch(e){if(e instanceof assert.AssertionError)throw e;return {trace,throw:tag(e)};}
}
let cases=0;
for(const form of Object.keys(original))for(let a=0;a<7;++a)for(let b=0;b<3;++b)for(const swap of [false,true])for(let at=0;at<18;++at)for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
  assert.deepEqual(run(emitted,form,a,b,swap,at,fault),run(original,form,a,b,swap,at,fault),`${form}/${a}/${b}/${swap}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
