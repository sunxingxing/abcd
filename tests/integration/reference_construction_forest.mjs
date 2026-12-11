// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
let serial=0;
const load=s=>import('data:text/javascript;base64,'+Buffer.from(s+`\n// ${++serial}`).toString('base64'));
async function observe(source){
 const mod=await load(source),all=[];
 for(const name of ['direct','normal','siblings','wrapped']) for(let fi=0;fi<4;++fi)
 for(let gi=0;gi<3;++gi) for(let stage=0;stage<9;++stage) for(let ei=0;ei<4;++ei){
  const trace=[],token={},fault=[undefined,0,token,Symbol('fault')][ei];let flag=[false,true,null,{}][fi],reads=0;
  const encode=v=>v===fault?'fault':v instanceof TypeError?'TypeError':typeof v==='symbol'?v.description:v;
  const touch=(label,at)=>{trace.push(label);if(stage===at)throw fault;};
  const shape=v=>{
   if(v===null||typeof v!=='object')return encode(v);
   return [Array.isArray(v)?'array':'object',Object.keys(v).map(k=>{const d=Object.getOwnPropertyDescriptor(v,k);return[k,shape(v[k]),d.writable,d.enumerable,d.configurable];})];
  };
  const o={};
  Object.defineProperty(o,'flag',{get(){touch('flag',3);if(++reads>2)throw new Error('repeated flag');return flag;}});
  Object.defineProperty(o,'m',{configurable:true,get(){touch('get-m',2);return function(v){touch('call-m',6);trace.push(['receiver',this===o,shape(v)]);return v;};}});
  Object.defineProperty(o,'get',{get(){touch('get-get',1);return function(){trace.push(['get-receiver',this===o]);return [o,null,undefined][gi];};}});
  function C(arg){touch(new.target?'construct':'apply',4);trace.push(['argument',shape(arg),new.target===C,this===undefined]);if(stage===7)flag=!flag;if(stage===8)Object.defineProperty(o,'m',{value(){throw new Error('callee reloaded');}});touch('constructor-return',5);return {arg};}
  let result;try{result=['return',shape(mod[name](o,C))];}catch(e){result=['throw',encode(e)];}
  all.push([name,fi,gi,stage,ei,trace,result]);
 }
 return all;
}
const [a,b]=process.argv.slice(2),original=readFileSync(a,'utf8'),expected=await observe(original);
assert.deepEqual(await observe(readFileSync(b,'utf8')),expected);
const mutants=[original.replaceAll('o.m(', '(0,o.m)('),original.replaceAll("o.flag?'1':'0'","o.flag?(o.flag?'1':'0'):'0'"),original.replaceAll('new C(', 'C(')];
for(const m of mutants){assert.notEqual(m,original);assert.notDeepEqual(await observe(m),expected);}
console.log(JSON.stringify({cases:expected.length,mutants:mutants.length}));
