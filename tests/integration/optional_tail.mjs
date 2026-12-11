// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import fs from 'node:fs';import assert from 'node:assert/strict';let serial=0;
const load=s=>import('data:text/javascript;base64,'+Buffer.from(s+`\n// ${++serial}`).toString('base64'));
async function observe(source){
 const {invoke}=await load(source),all=[];
 for(let root=0;root<3;++root)for(let value=0;value<7;++value)for(let kind=0;kind<4;++kind)for(let point=0;point<10;++point)for(const undef of [false,true]){
  const trace=[],fault={},token={},callbacks=[];let step=0;
  const encode=x=>x===fault?'fault':x===token?'token':x===object?'receiver':x instanceof TypeError?'TypeError':x instanceof ReferenceError?'ReferenceError':typeof x==='function'?'callback':x;
  const touch=x=>{trace.push(x);if(++step===point)throw undef?undefined:fault;};
  const object={get m(){touch(['get']);if(kind===0)return null;if(kind===1)return undefined;if(kind===2)return 0;
   const method=function(...args){touch(['call',this===object,args.map(encode)]);for(const arg of args)if(typeof arg==='function'){callbacks.push(arg);touch(['callback',encode(arg())]);}return token;};
   Object.defineProperty(method,'call',{get(){touch(['forbidden-call']);throw fault;}});return method;},
   tick(x){touch(['tick',this===object,encode(x)]);return token;},n(){touch(['n',this===object]);return token;},done(){touch(['done',this===object]);}};
  let outcome;try{outcome=['return',encode(invoke([object,null,undefined][root],[undefined,null,false,0,'',1,token][value]))];}catch(e){outcome=['throw',encode(e)];}
  const later=callbacks.map(fn=>{try{return ['return',encode(fn())];}catch(e){return ['throw',encode(e)];}});
  all.push([trace,outcome,later]);
 }return all;
}
const [a,b]=process.argv.slice(2),source=fs.readFileSync(a,'utf8'),expected=await observe(source);
assert.deepEqual(await observe(fs.readFileSync(b,'utf8')),expected);
const mutants=[source.replace('o?.m?.','(0,o?.m)?.').replace('o.m?.','(0,o.m)?.'),source.replace('m?.','m')];
for(const mutant of mutants){assert.notEqual(mutant,source);assert.notDeepEqual(await observe(mutant),expected);}
console.log(JSON.stringify({cases:expected.length,mutants:mutants.length}));
