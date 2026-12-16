// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
const [structure,fixtures]=process.argv.slice(2);
const run=(tool,args)=>{const p=spawnSync(tool,args,{encoding:'utf8',timeout:120000});assert.ifError(p.error);assert.equal(p.status,0,p.stderr);return p.stdout;};
const dir=mkdtempSync(join(tmpdir(),'abcd-class-refusals-'));
try{
 // Exercise recovered descendant classes and the implicit derived constructor.
 for(const level of ['', 'O1']) for(const [label,flags] of [['default',[]],['source',['--language-source']]]){
  for(const [name,body,expected] of [
   ['deferred','const C=m.factory();console.log(new C().read());','1'],
   ['nested','const C=m.factory();console.log(typeof new (new C().factory())());','object'],
   ['heritage','const C=m.factory(class {constructor(value){this.value=value;}});console.log(new C(19).value);','19'],
  ]){
   const out=join(dir,name+'-'+label+level);
   run(structure,[join(fixtures,level,name+'.abc'),out,'--workers','8','--value-source',...flags]);
   const row=JSON.parse(readFileSync(join(out,'manifest.json'))).records.find(r=>r.source_status!==2);
   assert.equal(row.source_status,0,JSON.stringify(row));
   const probe=run(process.execPath,['--input-type=module','-e',`const m=await import(${JSON.stringify(join(out,row.source))});${body}`]);
   assert.equal(probe.trim(),expected);
  }
 }
 console.log('descendant_class_refusals_cli_test: deferred, nested and heritage execute in both source modes');
}finally{rmSync(dir,{recursive:true,force:true});}
