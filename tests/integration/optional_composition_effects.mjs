// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
const outputs=execFileSync(process.argv[2],{encoding:'utf8'}).trim().split('\n').map(JSON.parse);
let cases=0;
for(const {source,computed,mode,count} of outputs.filter(x=>x.source)){
 if (mode === 'discarded-guard-stores') {
  const generated = (0, eval)(source);
  const observe = fn => {
   const trace = [];
   const input = {get m() {
    trace.push('member');
    return function () { trace.push(this === input ? 'receiver' : 'lost this'); };
   }};
   return [[fn(null), fn(undefined), fn(input)], trace];
  };
  assert.deepEqual(observe(generated), observe(input => { input?.m(); }));
  cases += 3;
  continue;
 }
 if(mode==='forward-guard'||mode==='forward-guard-tail'){
  const generated=(0,eval)(source);
  const returnValue=mode==='forward-guard-tail'?21:undefined;
  const observe=fn=>{
   const results=[];
   for(const kind of ['null','undefined','callable','noncallable'])for(let failure=0;failure<=count+3;++failure){
    const trace=[],fault={};let step=0;
    const touch=label=>{trace.push(label);if(++step===failure)throw fault;};
    const input={
     tick(i){touch(['tick',i,this===input]);},
     get value(){touch('argument');return 42;},
     get m(){
      touch('getter');
      if(kind==='null')return null;
      if(kind==='undefined')return undefined;
      if(kind==='noncallable')return 0;
      return function(argument){touch(['call',this===input,argument]);};
     },
    };
    let outcome;
    try{outcome=['return',fn(input)];}catch(error){outcome=['throw',error===fault?'fault':error.name];}
    results.push([trace,outcome]);
   }
   return results;
  };
  const effects=input=>{for(let i=0;i<count;++i)input.tick(i);return input.value;};
  const oracle=input=>{input.m?.(effects(input));return returnValue;};
  const expected=observe(oracle);assert.deepEqual(observe(generated),expected);cases+=expected.length;
  assert.notDeepEqual(observe(input=>{for(let i=0;i<count;++i)input.tick(i);input.m?.(input.value);return returnValue;}),expected);
  continue;
 }
 if(mode==='loop-chain'||mode==='guarded-loop-chain') {
  const generated=(0,eval)(source),oracle=mode==='guarded-loop-chain' ? input=>input.get?.()?.next?.m : input=>input?.next?.next?.m;
  const observe=fn=>{
   const all=[];
   for(let failure=0;failure<5;++failure)for(let kind=0;kind<4;++kind){
    const trace=[],fault={};let event=0;
    const node=depth=>({get get(){trace.push(['get',depth]);const self=this;return function(){trace.push(['call',this===self]);return node(depth+1);};},get next(){trace.push(['next',depth]);if(++event===failure){if(kind===0)return null;if(kind===1)return undefined;if(kind===2)throw fault;}return node(depth+1);},get m(){trace.push(['m',depth]);return 42;}});
    let value;try{value=fn(node(0));}catch(e){value=e===fault?'fault':String(e);}all.push([trace,value]);
   }return all;
  };
  const expected=observe(oracle);assert.deepEqual(observe(generated),expected);cases+=expected.length;
  assert.notDeepEqual(observe(input=>(input.next,oracle(input))),expected);
  continue;
 }
 const generated=(0,eval)(source);
 const oracle=input=>{if(input===null||input===undefined)return undefined;for(let i=0;i<3;++i)input.tick(i);return computed?input[input.key]():input.m();};
 const observe=fn=>{
  const results=[];
  for(let root=0;root<3;++root)for(let failure=0;failure<7;++failure)for(let faultKind=0;faultKind<4;++faultKind){
   const trace=[],token={},fault=[undefined,0,token,Symbol('fault')][faultKind];let step=0;
   const touch=label=>{trace.push(label);if(++step===failure)throw fault;};
   const input={tick(i){touch(['tick',i,this===input]);},get key(){touch('key');return 'm';},get m(){touch('get-m');return function(){touch(['call-m',this===input]);return 42;};}};
   let value;try{value=['return',fn([input,null,undefined][root])];}catch(e){value=['throw',e===fault?'fault':String(e)];}
   results.push([trace,value]);
  }
  return results;
 };
 const expected=observe(oracle);assert.deepEqual(observe(generated),expected);cases+=expected.length;
 const early=input=>{if(input===null||input===undefined)return undefined;const method=input.m;for(let i=0;i<3;++i)input.tick(i);return method.call(input);};
 assert.notDeepEqual(observe(early),expected);
}
console.log(JSON.stringify({cases,mutants:12}));
