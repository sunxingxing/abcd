// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import fs from 'node:fs';import assert from 'node:assert/strict';let serial=0;
const load=s=>import('data:text/javascript;base64,'+Buffer.from(s+`\n// ${++serial}`).toString('base64'));
async function observe(source){const mod=await load(source),all=[];
 for(const name of Object.keys(mod))for(let kind=0;kind<4;++kind)for(const v of [null,undefined,0,false,'',7])for(const c of [false,true])for(let point=0;point<14;++point)for(let mode=0;mode<3;++mode){
  const trace=[],fault={},ids=new WeakMap();let event=0,next=0;
  const encode=x=>x===fault?'fault':x instanceof TypeError?'TypeError':x&&ids.has(x)?['id',ids.get(x)]:x;
  const effect=normal=>{if(++event===point){if(mode===1)throw fault;if(mode===2)throw undefined;}return normal();};
  const o=new Proxy(function(...args){trace.push(['value',encode(this),args.map(encode)]);return effect(()=>17);},{get(t,k){trace.push(['get',String(k)]);return effect(()=>{if(k==='m'&&kind<3)return [null,undefined,0][kind];const fn=function(...args){if(new.target)ids.set(this,'constructed');trace.push([new.target?'new':'call',String(k),encode(this),args.map(encode)]);return effect(()=>new.target?undefined:23);};ids.set(fn,next++);return fn;});}});ids.set(o,'receiver');
  let result;try{result=['return',encode(mod[name](name==='value'&&kind<3?[null,undefined,0][kind]:o,v,c))];}catch(e){result=['throw',encode(e)];}
  all.push([name,kind,v,c,point,mode,trace,result]);
 }return all;}
const [a,b]=process.argv.slice(2),original=fs.readFileSync(a,'utf8'),expected=await observe(original);
const actual=await observe(fs.readFileSync(b,'utf8'));assert.equal(actual.length,expected.length);for(let i=0;i<expected.length;++i)assert.deepEqual(actual[i],expected[i],`case ${i}`);
let mutants=0;for(const mutant of [original.replaceAll('o.m?.(', '(0,o.m)?.('),original.replaceAll('o.m?.(', 'o.m('),original.replaceAll('v??o.make()', 'o.make()')]){if(mutant===original)continue;++mutants;assert.notDeepEqual(await observe(mutant),expected);}
console.log(JSON.stringify({cases:expected.length,mutants}));
