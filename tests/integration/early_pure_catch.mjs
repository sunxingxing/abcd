// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=p=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(p)).toString('base64'));
const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original),Object.keys(emitted));
function run(module,form,flag,kind,coercion,at,fault) {
  const trace=[];
  const event=(...args)=>{trace.push(args);if(trace.length===at)throw fault;};
  const primitive=(number,text)=>[number,text,Symbol.for('selected value')][coercion];
  const v={ [Symbol.toPrimitive](hint){assert.equal(this,v);event('coerce v',hint);return primitive(7,'v');} };
  const arg=(name,number)=>{
    const fn=function(){assert.equal(this,undefined);event('call '+name);return primitive(number,name);};
    fn[Symbol.toPrimitive]=function(hint){assert.equal(this,fn);event('coerce '+name,hint);return primitive(number,name);};
    return fn;
  };
  const x=arg('x',2),y=arg('y',3),o={};
  Object.defineProperty(o,'q',{get(){assert.equal(this,o);event('get q');return [undefined,null,0,v][kind];}});
  Object.defineProperty(o,'m',{get(){assert.equal(this,o);event('get m');return function(value){assert.equal(this,o);event('call m',value);return value;};}});
  const normalize=value=>value===v?'saved object':Object.is(value,fault)?'injected':value instanceof Error?value.name:value;
  try {
    const value=module[form](o,flag,x,y);
    return {trace,value:Array.isArray(value)?value.map(normalize):normalize(value)};
  } catch(e) {if(e instanceof assert.AssertionError)throw e;return {trace,outerThrow:normalize(e)};}
}
let cases=0;
for(const form of Object.keys(original))for(const flag of [undefined,null,false,0,1,'',Symbol('flag'),{}])
for(let kind=0;kind<4;++kind)for(let coercion=0;coercion<3;++coercion)for(let at=0;at<16;++at)
for(const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
  assert.deepEqual(run(emitted,form,flag,kind,coercion,at,fault),run(original,form,flag,kind,coercion,at,fault),`${form}/${kind}/${coercion}/${at}`);++cases;
}
console.log(JSON.stringify({cases}));
