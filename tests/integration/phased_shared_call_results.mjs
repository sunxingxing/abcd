// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=async path=>import('data:text/javascript;base64,'+readFileSync(path).toString('base64'));
const original=await load(process.argv[2]);
const candidate=process.argv[3]?await load(process.argv[3]):original;
const apply=Reflect.apply;
function model(target,first,make,read){
 let saved;
 try{const fn=target.m;const a=first();const value=make();saved=value;apply(fn,target,[a,value]);}
 catch(error){return read(error,saved);}
 return saved;
}
function observe(fn){
 const results=[];
 for(let selected=0;selected<6;++selected)for(let mutate=0;mutate<3;++mutate)
 for(let fail=0;fail<5;++fail)for(const undef of [false,true])for(const handlerThrows of [false,true]){
  const token={},firstValue={},fault={},handlerFault={},values=[undefined,null,false,0,NaN,token];
  const encode=v=>v===undefined?'undefined':v===token?'token':v===firstValue?'first':v===fault?'fault':v===handlerFault?'handlerFault':Number.isNaN(v)?'NaN':v;
  const trace=[];let step=0,version=0;
  const touch=(...event)=>{trace.push(event.map(encode));if(++step===fail)throw undef?undefined:fault;};
  const target={get m(){touch('get');const captured=version;return function(a,b){touch('call',captured,this===target,a,b);};}};
  const first=()=>{touch('first');if(mutate===1)++version;return firstValue;};
  const make=()=>{touch('make');if(mutate===2)++version;return values[selected];};
  const read=(error,saved)=>{trace.push(['read',encode(error),encode(saved)]);if(handlerThrows)throw handlerFault;return saved;};
  let result;try{result=['return',encode(fn(target,first,make,read))];}catch(error){result=['throw',encode(error)];}
  results.push([trace,result]);
 }
 return results;
}
const expected=observe(model);
assert.deepEqual(observe(original.attempt),expected);
assert.deepEqual(observe(candidate.attempt),expected);
const delayed=(target,first,make,read)=>{let saved;try{const fn=target.m,a=first(),value=make();apply(fn,target,[a,value]);saved=value;}catch(error){return read(error,saved);}return saved;};
const lateCallee=(target,first,make,read)=>{let saved;try{const a=first();saved=make();target.m(a,saved);}catch(error){return read(error,saved);}return saved;};
const repeated=(target,first,make,read)=>{let saved;try{target.m(first(),saved=make());}catch(error){return read(error,saved);}return make();};
for(const mutant of [delayed,lateCallee,repeated])assert.notDeepEqual(observe(mutant),expected);
console.log(JSON.stringify({cases:expected.length,mutants:3,decompiled:!!process.argv[3]}));
