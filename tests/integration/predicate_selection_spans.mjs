// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(emitted),Object.keys(original));
function run(module,form,aKind,bKind,swap,at,fault) {
  const trace=[],result={},value={},a={};
  const event=(...args)=>{trace.push(args);if(trace.length===at)throw fault;};
  const tag=e=>Object.is(e,fault)?'injected':e instanceof TypeError?'TypeError':assert.fail('unexpected exception');
  const normalize=v=>v===value?'value':v===result?'result':typeof v==='symbol'?'symbol':v;
  const o={caught(e){assert.equal(this,o);event('caught',tag(e));return 'caught';}};
  const call=function(...args){assert.equal(this,o);event('call',...args.map(normalize));return result;};
  Object.defineProperty(o,'m',{configurable:true,get(){event('callee');return call;}});
  Object.defineProperty(value,Symbol.toPrimitive,{get(){event('primitive getter');return function(hint){assert.equal(this,value);event('primitive',hint);return 'converted';};}});
  Object.defineProperty(a,'b',{get(){event('b');return [undefined,null,false,0,'',1,'text',value,Symbol('value')][bKind];}});
  const x={next(){assert.equal(this,x);event('next');return value;},last(){assert.equal(this,x);event('last');return value;}};
  Object.defineProperty(x,'a',{get(){event('a');if(swap)Object.defineProperty(o,'m',{value:function(...args){assert.equal(this,o);event('replacement',...args.map(normalize));return 'replacement';}});return [undefined,null,a][aKind];}});
  try{return {trace,result:normalize(module[form](o,x))};}
  catch(e){if(e instanceof assert.AssertionError)throw e;return {trace,throw:tag(e)};}
}
let cases=0;
for(const form of Object.keys(original))for(let a=0;a<3;++a)for(let b=0;b<9;++b)for(const swap of [false,true])for(let at=0;at<16;++at)for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
  assert.deepEqual(run(emitted,form,a,b,swap,at,fault),run(original,form,a,b,swap,at,fault),`${form}/${a}/${b}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
