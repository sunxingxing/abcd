// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, writeFileSync, copyFileSync, rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
const [structure, semantic, fixtures] = process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-decision-guards-'));
try {
  const runner=join(dir,'run.mjs');
  writeFileSync(runner,`
const mode=process.argv[3];globalThis.trace=[];
const m=await import(process.argv[2]);let api;let accesses=0,calls=0;
const limits={get left(){trace.push('left');if(mode==='left')throw new URIError();return 1;},
 get right(){trace.push('right');if(mode==='right')throw new SyntaxError();return 2;}};
api=m.make(limits);
const target={get state(){
 ++accesses;trace.push('state'+accesses);
 if(mode==='getter'+accesses)throw new RangeError();
 if(mode==='rebind'&&accesses===2)api.replace({right:10});
 return {valueOf(){++calls;trace.push('valueOf'+calls);
  if(mode==='valueOf'+calls)throw new TypeError();
  return mode==='firsthit'?1:mode==='secondhit'&&calls===2?2:10;
 }};
}};
const push=trace.push;
trace.push=function(...v){push.apply(this,v);if((mode==='body'&&v[0]==='miss')||(mode==='finally'&&v[0]==='finally'))throw new EvalError();return this.length;};
let result,error;
try{result=api.run(target);}catch(e){error=e.constructor.name;}
console.log(JSON.stringify({result,error,accesses,calls,trace}));
`);
  const run=(file,mode)=>spawnSync(process.execPath,[runner,file,mode],{encoding:'utf8',timeout:10000});
  const modes=['miss','firsthit','secondhit','rebind','getter1','getter2','valueOf1','valueOf2','left','right','body','finally'];
  const oracle=join(dir,'oracle.mjs');copyFileSync(join(fixtures,'guards.js'),oracle);
  const expectedFor=mode=>{
    if(mode==='finally') {
      // Inlined cleanup throws first to the user catch, then to the
      // catch-all. The final cleanup propagates. Check both ABCs below.
      return JSON.stringify({error:'EvalError',accesses:2,calls:2,trace:[
        'state1','valueOf1','left','state2','valueOf2','right','miss',
        'finally','EvalError','finally','finally']})+'\n';
    }
    const expected=run(oracle,mode);assert.equal(expected.status,0,expected.stderr);
    return expected.stdout;
  };
  const mismatches=[];
  for (const suffix of ['', '-O1']) for(const [contract,flags] of [['default',[]],['source',['--language-source']]]) {
    const label=contract+suffix;
    const output=join(dir,label),abc=join(fixtures,'guards'+suffix+'.abc');
    const exported=spawnSync(structure,[abc,output,'--workers','8','--value-source',...flags],{encoding:'utf8',timeout:30000});
    assert.equal(exported.status,0,exported.stderr);
    const records=JSON.parse(readFileSync(join(output,'manifest.json'))).records.filter(r=>r.source_status!==2);
    assert.equal(records.length,1);assert.equal(records[0].source_status,0,JSON.stringify(records[0]));
    const metadata=JSON.parse(readFileSync(join(output,records[0].metadata)));
    const method=metadata.methods.find(m=>m.runtime_name==='run');assert.ok(method);
    const disassembly=spawnSync(semantic,[abc,String(method.entity),'--instructions'],{encoding:'utf8'});
    assert.equal(disassembly.status,0,disassembly.stderr);
    const instructions=disassembly.stdout.trim().split('\n').map(l=>JSON.parse(l));
    // Pinned ISA encodings: LDLEXVAR, named HoleGuard, JEQZ/JNEZ.
    assert.ok(instructions.some(i=>i.opcode===0x3c));
    const guards=instructions.filter(i=>i.opcode===0x09fe);
    assert.ok(guards.length>=2&&guards.every(i=>i.exception_edge?.handler_pc!==undefined));
    // Pinned CALLTHIS1 sites in the two independent compiler outputs.
    const routes = suffix ? [[131,194],[187,194],[252,259]] : [[170,247],[238,247],[325,337]];
    const calls = new Map(instructions.filter(i=>i.opcode===0x2e).map(i=>[i.pc,i.exception_edge]));
    for (const [pc,handler] of routes) assert.equal(calls.get(pc)?.handler_pc,handler);
    assert.equal(calls.get(suffix ? 287 : 377)?.propagates_to_caller,true);
    const file=join(output,records[0].source),text=readFileSync(file,'utf8');
    assert.equal((text.match(/\.state\.valueOf\(\)/g)||[]).length,2);
    for(const mode of modes){const expected=expectedFor(mode),actual=run(file,mode);assert.equal(actual.status,0,actual.stderr);if(actual.stdout!==expected)mismatches.push({case:label+'/'+mode,expected,actual:actual.stdout});}
    const expression=/\b[A-Za-z_]\w*\.state\.valueOf\(\)/g;
    const mutations=[
      text.replace(expression,s=>`(${s}, ${s})`),
      text.replace(' || ',' && '),
      text.replace(/\b[A-Za-z_]\w*\.right/g,'2'),
    ];
    // An unmutated mismatch cannot count as detecting a mutation.
    const mutationModes=modes.filter(mode=>!mismatches.some(m=>m.case===label+'/'+mode));
    assert.ok(mutationModes.length>0);
    for(const [i,mutant] of mutations.entries()){
      assert.notEqual(mutant,text);const file=join(dir,`${label}-mutant-${i}.mjs`);writeFileSync(file,mutant);
      assert.ok(mutationModes.some(mode=>{const expected=expectedFor(mode),actual=run(file,mode);return actual.status!==0||actual.stdout!==expected;}),'undetected mutation '+i);
    }
  }
  console.log('decision_guards_cli_test: 44 source-oracle and 4 ABC-handler checks; 12 detected mutants');
  assert.deepEqual(mismatches,[], 'source/ABC-handler oracle mismatches');
}finally{rmSync(dir,{recursive:true,force:true});}
