// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import fs from 'node:fs';import assert from 'node:assert/strict';
let serial=0;
const load=s=>import('data:text/javascript;base64,'+Buffer.from(s+`\n// ${++serial}`).toString('base64'));
async function observe(source){const all=[];
 for(const length of [0,1,2,4])for(let point=0;point<18;++point)for(let mode=0;mode<3;++mode)for(const setters of [false,true]){
  const trace=[],fault={},ids=new Map();let count=0,next=0,exposed;
  const encode=x=>x===fault?'fault':x instanceof ReferenceError?'ReferenceError':x instanceof TypeError?'TypeError':x instanceof Set?['Set',...x]:x&&typeof x==='object'?(ids.has(x)?ids.get(x):(ids.set(x,++next),next)):x;
  const effect=tag=>{trace.push(tag);if(++count===point&&mode)throw mode===1?fault:undefined;};
  class Base{}
  if(setters)for(const key of ['before','after','left','right'])Object.defineProperty(Base,key,{set(v){exposed=this;effect(['setter',key,encode(v),Object.keys(this)]);},configurable:true});
  globalThis.Base=Base;
  globalThis.mark=(tag,value)=>{effect(['mark',tag,encode(value),exposed?Object.keys(exposed):null]);return value;};
  globalThis.limit=()=>{effect(['limit']);return length;};
  let result;try{const {C}=await load(source);result=['return',Object.entries(Object.getOwnPropertyDescriptors(C)).filter(([k])=>!['length','name','prototype'].includes(k)).map(([k,d])=>[k,encode(d.value),d.writable,d.enumerable,d.configurable])];}catch(e){result=['throw',encode(e)];}
  all.push([length,point,mode,setters,trace,result]);
 }delete globalThis.Base;delete globalThis.mark;delete globalThis.limit;return all;}
const [input,output]=process.argv.slice(2),source=fs.readFileSync(input,'utf8'),expected=await observe(source),actual=await observe(fs.readFileSync(output,'utf8'));
assert.equal(actual.length,expected.length);for(let i=0;i<expected.length;++i)assert.deepEqual(actual[i],expected[i],`case ${i}`);
const effect=source.includes('mark("before",1)')?source.replace('mark("before",1)','1'):source.replace('mark("after",3)','3');
const identity=source.includes('i++')?source.replace('i++','i+=2'):source.includes('C.c=x')?source.replace('C.c=x','C.c=C.b'):source.replace('right=v','right={}');
for(const mutant of [effect,identity]){assert.notEqual(mutant,source);assert.notDeepEqual(await observe(mutant),expected);}
console.log(JSON.stringify({cases:expected.length,mutants:2}));
