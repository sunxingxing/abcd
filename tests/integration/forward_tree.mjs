// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
const rows=execFileSync(process.argv[2],[],{encoding:'utf8'}).trim().split('\n').map(JSON.parse);
const tokens=[{},{}],failure={};
function observe(fn){
 const results=[];
 for(const flag of [false,0,true,1,null,undefined,'',{},NaN])for(let point=0;point<4;++point)for(const undef of [false,true]) {
  const trace=[];let count=0,seeds=0;
  const touch=event=>{trace.push(event);if(++count===point)throw undef?undefined:failure;};
  const seed=()=>{touch('seed');return tokens[seeds++];},report=value=>{touch(['report',tokens.indexOf(value)]);};
  let result;try{result=['return',tokens.indexOf(fn(seed,report,flag))];}catch(error){result=['throw',error===failure?'failure':error===undefined?'undefined':String(error)];}
  results.push([trace,result]);
 }
 return results;
}
function observeLoop(fn){
 const results=[];
 for(const limit of [0,1,2,5])for(let point=0;point<16;++point)for(const undef of [false,true]) {
  const trace=[];let count=0,seeds=0,checks=0;
  const touch=event=>{trace.push(event);if(++count===point)throw undef?undefined:failure;};
  const seed=()=>{touch('seed');return tokens[(seeds++)%tokens.length];};
  const report=value=>{touch(['report',tokens.indexOf(value)]);};
  const condition=()=>{touch('condition');return checks++<limit;};
  let result;try{result=['return',tokens.indexOf(fn(seed,report,condition))];}catch(error){result=['throw',error===failure?'failure':error===undefined?'undefined':String(error)];}
  results.push([trace,result]);
 }
 return results;
}
let cases=0;
const mutants={transfer:0,branch:0};
for(const row of rows){
 const observeCase=row.loop?observeLoop:observe;
 const expected=observeCase((seed,report,flag)=>{let saved=seed();if(row.loop){while(flag()){if(row.phi)saved=seed();else report(saved);report(saved);}return saved;}if(flag!==false&&flag!==0){if(row.phi)saved=seed();else report(saved);}report(saved);return saved;});cases+=expected.length;
 const generated=Function('return ('+row.source+');')();assert.deepEqual(observeCase(generated),expected);
 // Structured guards may remove every forward label. Mutate the
 // loop exit to an early return, never disable its termination test.
 const transfer=row.loop || /\bbreak\s+[$\w]+\s*;/.test(row.source);
 const mutant=row.loop ? row.source.replace(/\bbreak\s*;/,'return;')
   : transfer ? row.source.replace(/\bbreak\s+[$\w]+\s*;/,';')
   : row.source.replace(/\bif \([^\n]+\) \{/,'if (false) {');
 assert.notEqual(mutant,row.source);
 assert.notDeepEqual(observeCase(Function('return ('+mutant+');')()),expected);
 ++mutants[transfer?'transfer':'branch'];
}
assert(mutants.transfer>0 && mutants.branch>0);
console.log(JSON.stringify({graphs:rows.length,cases,mutants}));
