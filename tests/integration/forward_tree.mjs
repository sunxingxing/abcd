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
let cases=0;
for(const row of rows){
 const expected=observe((seed,report,flag)=>{let saved=seed();if(flag!==false&&flag!==0){if(row.phi)saved=seed();else report(saved);}report(saved);return saved;});cases+=expected.length;
 const generated=Function('return ('+row.source+');')();assert.deepEqual(observe(generated),expected);
 const mutant=row.source.replace(/break\s+[$\w]+\s*;/,';');assert.notEqual(mutant,row.source);
 assert.notDeepEqual(observe(Function('return ('+mutant+');')()),expected);
}
console.log(JSON.stringify({graphs:rows.length,cases,mutants:rows.length}));
