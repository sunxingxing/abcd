// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,copyFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
const [structure,semantic,fixtures]=process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-retained-call-'));
try {
 const oracle=join(dir,'oracle.mjs');copyFileSync(join(fixtures,'retained.js'),oracle);
 const runner=join(dir,'runner.mjs');
 writeFileSync(runner,`
 const m=await import(process.argv[2]), rows=[];
 for(const name of process.argv[3].split(','))
 for(const mode of ['truthy','falsy','null','undefined','boxed','callee','earlier','child','later','call','h','rewrite','receiver']) {
  const trace=[];let generation=0;
  const boxed={valueOf(){trace.push('valueOf');throw new Error('ToBoolean cannot call valueOf')}};
  const effect=(name,value)=>{trace.push(name);if(mode===name)throw new RangeError();return value;};
  const o={get call(){effect('callee');const saved=generation;return function(a,b,c){trace.push(['call',this===o,this.mark,saved,a,b===boxed?'boxed':b,c]);if(mode==='call')throw new SyntaxError();return b===boxed?'boxed':b;};},
    get earlier(){return effect('earlier',11)},get later(){return effect('later',23)},mark:0};
  function g(){effect('child');if(mode==='rewrite'){generation++;Object.defineProperty(o,'call',{value(){trace.push('replacement');return -1;}});}
    if(mode==='receiver')o.mark=29;
    return mode==='falsy'?0:mode==='null'?null:mode==='undefined'?undefined:mode==='boxed'?boxed:37;}
  function h(x){return effect('h',x)};
  let result;try{result=m[name](o,g,41,h);}catch(e){result={error:e.constructor.name};}
  rows.push({name,mode,result,trace});
 }
 console.log(JSON.stringify(rows));
 `);
 const run=(file,names='direct,copied,and,nested')=>{const p=spawnSync(process.execPath,[runner,file,names],{encoding:'utf8',timeout:10000});assert.equal(p.status,0,p.stderr);return JSON.parse(p.stdout);};
 const expected=run(oracle);assert.ok(expected.every(r=>!r.trace.includes('valueOf')));
 const twiceOracle=join(dir,'twice-oracle.mjs');copyFileSync(join(fixtures,'twice.js'),twiceOracle);
 const twiceExpected=run(twiceOracle,'twice');
 let comparisons=0,mutants=0;
 for (const suffix of ['', '-O1']) for(const [contract,flags] of [['default',[]],['source',['--language-source']]]) {
  const label=contract+suffix;
  const out=join(dir,label),abc=join(fixtures,'retained'+suffix+'.abc');
  const p=spawnSync(structure,[abc,out,'--workers','8','--value-source',...flags],{encoding:'utf8',timeout:30000});assert.equal(p.status,0,p.stderr);
  const records=JSON.parse(readFileSync(join(out,'manifest.json'))).records.filter(r=>r.source_status!==2);
  assert.equal(records.length,1);assert.equal(records[0].source_status,0,JSON.stringify(records[0]));
  const file=join(out,records[0].source),text=readFileSync(file,'utf8');
  const metadata=JSON.parse(readFileSync(join(out,records[0].metadata)));
  for(const name of ['direct','copied','and','nested']) {
   const method=metadata.methods.find(m=>m.runtime_name===name);assert.ok(method);
   const dis=spawnSync(semantic,[abc,String(method.entity),'--instructions'],{encoding:'utf8'});assert.equal(dis.status,0,dis.stderr);
   const ops=dis.stdout.trim().split('\n').map(JSON.parse);
   const child=ops.find(i=>i.opcode===0x29),truth=ops.find(i=>i.opcode===0x13fb||i.opcode===0x14fb);
   const branch=ops.find(i=>i.opcode===0x4f||i.opcode===0x51);
   const call=ops.findLast(i=>i.opcode===0x30||i.opcode===0xe0);
   assert.ok(child&&truth&&branch&&call);assert.ok(child.pc<truth.pc&&truth.pc<branch.pc&&branch.pc<call.pc);
   assert.ok(ops.some(i=>i.opcode===0x42&&i.pc<child.pc));
  }
  assert.deepEqual(run(file),expected,label);comparisons+=expected.length;
  const changed=[
   text.replaceAll('arg1()','(arg1(), arg1())'),
   text.replaceAll('arg1()','0'),
   text.replaceAll(' || ',' && '),
   text.replaceAll('arg0.call(','(0, arg0.call)('),
   text.replaceAll('arg0.earlier','(arg0.later, arg0.earlier)'),
   text.replaceAll('arg0.call(','(arg0.call, arg0.call)('),
  ];
  for(const [i,mutant] of changed.entries()) {
   assert.notEqual(mutant,text);const path=join(dir,label+'-mutant'+i+'.mjs');writeFileSync(path,mutant);
   assert.notDeepEqual(run(path),expected,'undetected mutant '+i);++mutants;
  }
  // Two sibling selections of one call: the joint reference route proves the
  // whole interval from the callee read through both selections to the call.
  const twiceOut=join(dir,label+'-twice');const b=spawnSync(structure,[join(fixtures,'twice'+suffix+'.abc'),twiceOut,'--workers','8','--value-source',...flags],{encoding:'utf8',timeout:30000});assert.equal(b.status,0,b.stderr);
  const r=JSON.parse(readFileSync(join(twiceOut,'manifest.json'))).records.find(r=>r.source_status!==2);assert.equal(r.source_status,0,JSON.stringify(r));
  const twiceFile=join(twiceOut,r.source),twiceText=readFileSync(twiceFile,'utf8');
  assert.deepEqual(run(twiceFile,'twice'),twiceExpected,label+' twice');comparisons+=twiceExpected.length;
  for(const [i,mutant] of [twiceText.replace('arg1() || arg2, arg1() || arg2','arg1() || arg2, arg2 || arg1()'),
      twiceText.replace('arg0.call(','(0, arg0.call)('),twiceText.replace(', arg0.later)',', (arg0.later, arg0.later))')].entries()) {
   assert.notEqual(mutant,twiceText);const path=join(dir,label+'-twice-mutant'+i+'.mjs');writeFileSync(path,mutant);
   assert.notDeepEqual(run(path,'twice'),twiceExpected,'undetected twice mutant '+i);++mutants;
  }
 }
 console.log('retained_call_selection_cli_test:',comparisons,'differentials,',mutants,'detected mutants');
}finally{rmSync(dir,{recursive:true,force:true});}
