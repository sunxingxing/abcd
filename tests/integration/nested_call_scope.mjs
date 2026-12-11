// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(emitted),Object.keys(original));
function run(module,form,aKind,bKind,swap,force,at,fault) {
  const trace=[],pending={},result={},a={},b={};
  const x=form==='class'||form==='closure'?new module.C():{};
  const normalize=v=>v===x?'x':v===a?'a':v===b?'b':v===result?'result':v;
  const event=(...v)=>{trace.push(v.map(normalize));if(trace.length===at)throw fault;};
  const tag=e=>e===pending?'pending':Object.is(e,fault)?'injected':e instanceof TypeError?'TypeError':assert.fail('unexpected exception');
  const choose=(kind,value)=>[undefined,null,value,false,0][kind];
  const o={caught(e){assert.equal(this,o);const kind=tag(e);event('caught',kind);return 'caught';}};
  Object.defineProperty(o,'m',{configurable:true,get(){assert.equal(this,o);event('callee');return function(...args){assert.equal(this,o);event('outer',...args);return result;};}});
  Object.assign(x,{info(){assert.equal(this,x);event('info');if(swap)Object.defineProperty(o,'m',{value(){assert.fail('callee replay');}});return 'info';},after(){assert.equal(this,x);event('after');return 'after';}});
  Object.defineProperty(x,'a',{get(){event('a');return choose(aKind,a);}});
  Object.defineProperty(a,'b',{get(){event('b');return choose(bKind,b);}});
  Object.defineProperty(b,'c',{get(){event('c');return function(){assert.equal(this,b);event('inner');if(force)throw pending;return 'inner';};}});
  try {
    let value;
    if(form==='class')value=x.direct(o);
    else if(form==='closure')value=x.closure(o)();
    else value=module[form](o,x);
    return {trace,result:normalize(value)};
  } catch(e) {if(e instanceof assert.AssertionError)throw e;return {trace,throw:tag(e)};}
}
let cases=0;
for(const form of ['direct','class','closure','later','earlier'])for(let a=0;a<3;++a)for(let b=0;b<5;++b)for(const swap of [false,true])for(const force of [false,true])for(let at=0;at<12;++at)for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
  assert.deepEqual(run(emitted,form,a,b,swap,force,at,fault),run(original,form,a,b,swap,force,at,fault),`${form}/${a}/${b}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
