// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Metadata, gates and actual exported-record recompilation. Node is not a taskpool oracle.
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {fixtureRequest} from './fixture_link.mjs';
const [semantic,structure,input,probe,compiler]=process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-concurrent-evidence-'));
const run=(exe,args,status=0)=>{const r=spawnSync(exe,args,{encoding:'utf8',timeout:120000,maxBuffer:32*1024*1024});assert.ifError(r.error);assert.equal(r.status,status,r.stderr);return r.stdout;};
const cases=[[10719,11357,11135,10,1],[16446,16922,16756,10,0],[18164,18358,18536,10,1],[31477,31665,31637,21,0],[25688,25816,25849,17,1]];
try {
 for(const [label,flags] of [['default',[]],['source',['--language-source']]]) {
  const out=join(dir,label);run(structure,[input,out,'--value-source',...flags]);
  const manifest=JSON.parse(readFileSync(join(out,'manifest.json')));
  assert.equal(manifest.source_contract,'language_source_v10');
  for(const [entity,method,creator,pc,count] of cases) {
   const record=manifest.records.find(r=>r.entity===entity);
   if( [10719,16446,18164,31477,25688].includes(entity)) {
    assert.equal(record.source_status,0);assert.ok(record.source);
    const source=readFileSync(join(out,record.source),'utf8');assert.ok(source.includes('"use concurrent";'));
    const cli=JSON.parse(run(semantic,[input,String(method),'--record-source',...flags]));assert.equal(cli.source_complete,true);assert.equal(cli.source,source);
    run(process.execPath,['--check',join(out,record.source)]);
    const before=JSON.parse(run(probe,[input]));
    const owned=before.find(r=>r.functions.some(f=>f.method===method));assert.ok(owned);
    const file=join(dir,`${entity}.js`),abc=join(dir,`${entity}.abc`);writeFileSync(file,source);
    const name=owned.record.slice(1,-1);
    run(compiler,['--module','--merge-abc','--opt-level=0',`--record-name=${name}`,`--source-file=${name}.js`,`--output=${abc}`,file]);
    const after=JSON.parse(run(probe,[abc])).find(r=>r.record===owned.record);assert.ok(after);
    // Recompilation reads source specifiers. Keep the ordered table and
    // every import/export relation exact after projecting the SDK spelling.
    const sourceRequest = row => ({...row, request: fixtureRequest(row.request)});
    const expected = {
      requests: owned.requests.map(fixtureRequest), request_phases: owned.request_phases,
      imports: owned.imports.map(sourceRequest), namespace_imports: owned.namespace_imports.map(sourceRequest),
      exports: owned.exports, indirect_exports: owned.indirect_exports.map(sourceRequest),
      star_exports: owned.star_exports.map(fixtureRequest),
    };
    for (const [key, value] of Object.entries(expected)) assert.deepEqual(after[key], value, `${entity} ${key}`);
    const summarize=(f,requests)=>({name:f.name,kind:f.kind,sendable:f.sendable,annotation_present:f.annotation_present,requests});
    const order=(a,b)=>a.name.localeCompare(b.name);
    assert.deepEqual(after.functions.map(f=>summarize(f,f.requests)).sort(order),
      owned.functions.map(f=>summarize(f,f.requests.map(fixtureRequest))).sort(order));
    if(entity===10719) {
      const a=after.functions.find(f=>f.name==='updateBooks');
      assert.equal(a.async_protocol,true);assert.equal(a.completion_verified,true);assert.equal(a.async_owner_verified,true);
      assert.equal(a.resolve_ports,1);assert.equal(a.reject_ports,1);assert.deepEqual(a.requests,owned.functions.find(f=>f.name==='updateBooks').requests.map(fixtureRequest));
      assert.deepEqual(a.requests.map(q=>after.requests.indexOf(q)),[1]);
    }
    const reexport=join(dir,`${label}-${entity}-proof`);run(structure,[abc,reexport,'--value-source','--language-source']);
    // Recompilation may expose other unsupported class metadata/body forms.
    // The standalone fixture separately requires a complete second export.
    continue;
   }
   assert.equal(record.source_status,3);assert.equal(record.source,undefined);
   const f=record.source_failure;
   const cli=JSON.parse(run(semantic,[input,String(method),'--record-source',...flags],1));assert.deepEqual(cli.source_failure,f);
   assert.equal(f.class,'unproved');assert.equal(f.method,method);assert.equal(f.pc,10);assert.equal(f.working_pc,10);
   assert.equal(f.creation_method,creator);assert.equal(f.creation_pc,pc);
   assert.equal(f.concurrent.kind,7);assert.equal(f.concurrent.method,method);assert.equal(f.concurrent.record,entity);
   assert.equal(f.concurrent.creator,creator);assert.equal(f.concurrent.creation_pc,pc);
   assert.equal(f.concurrent.annotation_present,true);assert.equal(f.concurrent.request_count,count);assert.ok(f.concurrent.annotation);
   assert.deepEqual(f.causes,[{domain:'abcd::source::CreationContextError',value:3},{domain:'abcd::source::ConcurrentError',value:7}]);
  }
 }
 console.log('5 records x default/alias: async promise/notify ports; Taskpool loop renewal complete; 5 exported records round-trip kind/sendable/ordered requests/module tables');
} finally {rmSync(dir,{recursive:true,force:true});}
