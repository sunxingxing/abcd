// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + Buffer.from(readFileSync(path)).toString('base64'));
const [original,recovered] = await Promise.all(process.argv.slice(2).map(load));
function runFactory(factory, method, input, fail, mutate) {
  const values=[{initial:true},{made:true},{changed:true},{tail:true}],fault={fault:true};
  const made=input==='object'?values[1]:input;
  let api,step=0;const events=[];
  const encode=x=>x===fault?'fault':values.includes(x)?['identity',values.indexOf(x)]:
    x===undefined?['undefined']:Array.isArray(x)?x.map(encode):x;
  function event(...args){events.push(args.map(encode));if(++step===fail)throw fault;}
  const o={get m(){
    event('get',api.read());if(mutate)api.set(values[2]);
    return function(...args){event('call',this===o,args,api.read());return args;};
  },get tail(){event('tail',api.read());if(mutate)api.set(values[2]);return values[3];}};
  const make=()=>{event('make',api.read());if(mutate)api.set(values[2]);return made;};
  api=factory(o,make);api.set(values[0]);
  let result,error;
  try{result=encode(api[method](mutate));}catch(e){error=e===fault?'fault':e.constructor.name;}
  return {events,result,error,final:encode(api.read())};
}
function runDeferred(fn,input,fail) {
  const value=input==='object'?{made:true}:input,fault={};
  let step=0;const events=[];
  function event(...args){events.push(args);if(++step===fail)throw fault;}
  const encode=x=>x===fault?'fault':x===value?'value':Array.isArray(x)?x.map(encode):x;
  const make=read=>{
    event('make');let state;
    try{state=['read',read()];}catch(e){state=['tdz',e.constructor.name];}
    event(...state);return value;
  };
  const call=function(result,read){'use strict';event('call',this===undefined,result===value,read()===value);return result;};
  let result,error;try{result=encode(fn(call,make));}catch(e){error=e===fault?'fault':e.constructor.name;}
  return {events,result,error};
}
let cases=0;
for(const method of ['run','guarded','selected'])for(const input of [undefined,null,false,0,'text','object'])for(const mutate of [false,true])for(let fail=0;fail<=7;++fail){
 assert.deepEqual(runFactory(recovered.factory,method,input,fail,mutate),runFactory(original.factory,method,input,fail,mutate),method);++cases;
}
for(const name of ['deferred','deferredGuarded'])for(const input of [undefined,null,false,0,'text','object'])for(let fail=0;fail<=5;++fail){
 assert.deepEqual(runDeferred(recovered[name],input,fail),runDeferred(original[name],input,fail),name);++cases;
}
function runOptional(factory, seed, mutate, fail) {
  const fault={}, values=[{id:0},{id:1}];let api,step=0;const events=[];
  const encode=x=>x===fault?'fault':values.includes(x)?values.indexOf(x):x===undefined?'undefined':x;
  function event(...args){events.push(args.map(encode));if(++step===fail)throw fault;}
  for(const value of values)Object.defineProperty(value,'invalidate',{get(){
    event('get',value,api.get()); if(mutate)api.set(null);
    return function(){event('invalidate',this===value,api.get());};
  }});
  const log={info(){event('info',api.get());if(mutate)api.set(values[1]);},error(error){event('error',error,api.get());}};
  api=factory(log);api.set(seed===2?values[0]:seed===1?null:undefined);
  let error;try{api.run();}catch(e){error=e===fault?'fault':e.constructor.name;}
  return {events,error,current:encode(api.get())};
}
for(const seed of [0,1,2])for(const mutate of [false,true])for(let fail=0;fail<=7;++fail){
 assert.deepEqual(runOptional(recovered.optionalFactory,seed,mutate,fail),runOptional(original.optionalFactory,seed,mutate,fail));++cases;
}
const late=(o,make)=>{let saved;return{read:()=>saved,set:v=>{saved=v;},run(){const value=make();const result=o.m(value,o.tail);saved=value;return result;}};};
const reload=(o,make)=>{let saved;return{read:()=>saved,set:v=>{saved=v;},run(){const m=o.m;saved=make();const tail=o.tail;return Reflect.apply(m,o,[saved,tail]);}};};
const eager=(call,make)=>{var value;const read=()=>value;const result=make(read);value=result;return call(result,read);};
for(const mutant of [late,reload])assert.notDeepEqual(runFactory(mutant,'run','object',0,true),runFactory(original.factory,'run','object',0,true));
assert.notDeepEqual(runDeferred(eager,'object',0),runDeferred(original.deferred,'object',0));
console.log(JSON.stringify({cases,mutants:3}));
