// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import fs from 'node:fs';
import assert from 'node:assert/strict';
let serial=0;
const load=s=>import('data:text/javascript;base64,'+Buffer.from(s+`\n// ${++serial}`).toString('base64'));
async function observe(source) {
 const {make}=await load(source),all=[];
 for(const length of [0,1,2,4])for(let point=0;point<24;++point)for(let mode=0;mode<3;++mode)for(let close=0;close<4;++close) {
  const trace=[],saved=[],fault={},closeFault={},ids=new Map();let events=0,position=0;
  const encode=x=>x===fault?'fault':x===closeFault?'close fault':x instanceof TypeError?'TypeError':x instanceof ReferenceError?'ReferenceError':ids.has(x)?ids.get(x):x;
  const event=(name,value)=>{trace.push(name);if(++events===point&&mode)throw mode===1?fault:undefined;return value;};
  const consume=(read,name)=>{event(['callback',name]);saved.push(read);event(['read',encode(read())]);return 7;};
  const initial=read=>consume(read,'initial');ids.set(initial,'initial');
  const callbacks=Array.from({length},(_,i)=>{const f=read=>consume(read,i);ids.set(f,i);return f;});
  const iterator={next(){event(['next',position]);const index=position++;return {get done(){return event(['done',index],index>=length);},get value(){return event(['value',index],callbacks[index]);}};},get return(){trace.push(['return-get']);if(close===1)throw closeFault;return function(){trace.push(['return-call',this===iterator]);if(close===2)throw closeFault;return close===3?0:{};};}};
  const iterable={[Symbol.iterator](){return event(['iterator'],iterator);}};
  let result;try {result=['return',encode(new (make(initial))().run(iterable))];}catch(e){result=['throw',encode(e)];}
  for(const read of saved)try{trace.push(['after',encode(read())]);}catch(e){trace.push(['after-throw',encode(e)]);}
  all.push([length,point,mode,close,trace,result]);
 }return all;
}
const [input,output]=process.argv.slice(2),source=fs.readFileSync(input,'utf8'),expected=await observe(source);
const actual=await observe(fs.readFileSync(output,'utf8'));assert.equal(actual.length,expected.length);
for(let i=0;i<expected.length;++i)assert.deepEqual(actual[i],expected[i],`case ${i}`);
let mutants=0;
for(const altered of [source.replaceAll('f(read);','f(()=>undefined);').replaceAll('v(read);','v(()=>undefined);'),source.replace('()=>x','()=>undefined')]) {
 if(altered===source)continue;++mutants;assert.notDeepEqual(await observe(altered),expected);
}
assert.equal(mutants,2);
console.log(JSON.stringify({cases:expected.length,mutants}));
