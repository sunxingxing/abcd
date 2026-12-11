// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import fs from 'node:fs';import assert from 'node:assert/strict';let serial=0;
const load=s=>import('data:text/javascript;base64,'+Buffer.from(s+`\n// ${++serial}`).toString('base64'));
async function observe(source){const mod=await load(source),all=[];
 for(const name of Object.keys(mod))for(let rootKind=0;rootKind<3;++rootKind)for(let point=0;point<22;++point)for(let mode=0;mode<8;++mode){
  const trace=[],ids=new WeakMap(),fault={};let next=0,event=0;
  const encode=x=>x===fault?'fault':x instanceof TypeError?'TypeError':x&&ids.has(x)?['proxy',ids.get(x)]:x instanceof Map?['map',[...x.entries()]]:x&&typeof x==='object'?Object.fromEntries(Object.entries(x).map(([k,v])=>[k,encode(v)])):x;
  const result=normal=>{if(++event!==point)return normal();switch(mode){case 0:return null;case 1:return undefined;case 2:return 0;case 3:return false;case 4:return '';case 5:throw undefined;case 6:throw fault;default:return normal();}};
  function make(){const id=next++;const proxy=new Proxy(function(){},{get(t,k){trace.push(['get',id,String(k)]);return result(make);},apply(t,self,args){trace.push(['call',id,encode(self),args.map(encode)]);return result(make);}});ids.set(proxy,id);return proxy;}
  const root=[make(),null,undefined][rootKind];let value;try{value=['return',encode(mod[name](root))];}catch(e){value=['throw',encode(e)];}all.push([name,rootKind,point,mode,trace,value]);
 }return all;}
const [a,b]=process.argv.slice(2);const original=fs.readFileSync(a,'utf8');const expected=await observe(original);assert.deepEqual(await observe(fs.readFileSync(b,'utf8')),expected);const mutants=[original.replaceAll('o.get?.()', '(0,o.get)?.()'),original.replaceAll('?.m(','.m('),original.replaceAll('o.get?.()', '(o.get,o.get)?.()')];
for(const mutant of mutants){assert.notEqual(mutant,original);assert.notDeepEqual(await observe(mutant),expected);}
console.log(JSON.stringify({cases:expected.length,mutants:mutants.length}));
