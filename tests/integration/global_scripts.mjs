// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
const [original,emitted,kind]=process.argv.slice(2);
const evaluate=(file,oracle=false)=>{
 const context=vm.createContext({});let error,completion;
 // The SDK entry has an explicit RETURNUNDEFINED. The evaluation-only
 // oracle therefore ends with that completion; the emitted script must supply
 // it itself. The original source is never an engine input.
 try{completion=new vm.Script(readFileSync(file,'utf8')+(oracle?'\nvoid 0;':''),{filename:'input.js'}).runInContext(context);}
 catch(e){error={name:e.name,message:e.message};}
 const observation=context.scriptObservation===undefined?null:JSON.parse(JSON.stringify(context.scriptObservation));
 return {observation,error,context,completion};
};
const old=evaluate(original,true),now=evaluate(emitted);let cases=1;
if(kind==='sloppy'){
 assert.equal(old.context.missingGlobalForScript,4);
 assert.equal(now.error?.name,'ReferenceError'); // USER-APPROVED Ark checked-write difference.
 assert.equal(now.context.missingGlobalForScript,undefined);
}else{
 assert.deepEqual(now.observation,old.observation);assert.deepEqual(now.error,old.error);assert.equal(now.completion,old.completion);
 if(kind==='lexicals')assert.deepEqual(now.observation,[6,3,3,7,3]);
 if(kind==='bindings'){
  assert.deepEqual(now.observation,[6,2,3,3,7,3]);
  for(const method of ['twice','bump']){assert.equal(now.context[method].name,old.context[method].name);assert.equal(now.context[method].length,old.context[method].length);++cases;}
  for(const n of [-2,0,7,15]){assert.equal(now.context.bump(n),old.context.bump(n));++cases;}
 }
 if(kind==='errors'||kind==='lexical_errors')for(const expression of ['constWrite(7)','missingWrite(8)','missingRead()']){
  const run=context=>{try{vm.runInContext(expression,context);return null;}catch(e){return [e.name,e.message];}};
  assert.deepEqual(run(now.context),run(old.context));++cases;
 }
 if(kind==='arguments'){
  // A setter may replace the binding. Only an explicit subsequent read sees
  // that replacement. The argument itself must retain the original RHS.
  function invoke(context, name, input, fail) {
   const trace=[], failure={}, replacement={get item(){step('item');return 'replacement';}};
   const step=key=>{trace.push(key); if(key===fail)throw failure;};
   Object.defineProperty(context,'checkpoint',{
    configurable:true,
    set(value){step('write'); assert.equal(value,input);},
    get(){step('read'); return replacement;}
   });
   const target={get take(){
    step('callee');
    return function(first,last){
     step('call'); assert.equal(this,target);
     return [first,last];
    };
   }};
   const source={
    get first(){step('first'); return 1;},
    get next(){step('rhs'); return input;},
    get last(){step('last'); return 2;}
   };
   try {
    const result=context[name](target,source);
    if(name==='direct')assert.equal(result[0],input);
    return {result,trace};
   } catch(error) {
    assert.equal(error,failure);
    return {trace};
   }
  }
  for(const name of ['direct','select']){
   for(const input of [null,undefined,{item:'original'}]){
    for(const fail of [null,'callee','rhs','write','item','last','call']){
     const expected=invoke(old.context,name,input,fail);
     assert.deepEqual(invoke(now.context,name,input,fail),expected);
     ++cases;
    }
   }
  }
 }
 if(kind==='closures'||kind==='lexical_closures'){assert.deepEqual(now.observation,[9,9,true]);++cases;}
 if(kind==='deprecated_records'){
  // Deprecated global-record forms: q is const, p and K stay writable bindings.
  assert.deepEqual(now.observation,[1,2,'function']);
  for(const expression of ['q = 5','p = 9; p','K = 1; K','typeof q']){
   const run=context=>{try{return vm.runInContext(expression,context);}catch(e){return [e.name];}};
   assert.deepEqual(run(now.context),run(old.context));++cases;
  }
 }
}
console.log(JSON.stringify({cases,exclusions:kind==='sloppy'?['ark-sloppy-unresolved-write']:[]}));
