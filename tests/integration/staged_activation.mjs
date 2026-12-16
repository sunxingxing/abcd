// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {createHash} from 'node:crypto';
const [engine,fixture]=process.argv.slice(2);
const temp=mkdtempSync(join(tmpdir(),'abcd-staged-activation-'));
const run=(command,args)=>{const p=spawnSync(command,args,{encoding:'utf8'});assert.equal(p.status,0,p.stderr);return p.stdout;};
try {
 const metadata=JSON.parse(readFileSync(join(fixture,'manifest.json')));
 for(const [file,hash] of Object.entries(metadata.hashes))assert.equal(createHash('sha256').update(readFileSync(join(fixture,file))).digest('hex'),hash);
 const runner=join(temp,'run.mjs');writeFileSync(runner,`
 const m=await import(process.argv[2]);const mode=process.argv[3];const log=[];const identities=new Set();
 const read=(i,j)=>{log.push(['read',i,j]);if((mode==='throw'||mode==='handler')&&i===1)throw new RangeError();return i%2;};
 const choose=i=>{log.push(['choose',i]);return i%2;};
 const consume=o=>{log.push(['value',o.value,o.index,identities.has(o),Object.keys(o)]);identities.add(o);if(mode==='consume'&&o.index===1)throw new URIError();};
 const failed=e=>{log.push(['caught',e.constructor.name]);if(mode==='handler')throw new TypeError();};
 for(const n of [0,1,3])for(const name of ['conditional','surrounding','nested']){
 if(!m[name])continue;
 log.push([name,n]);try{if(name==='conditional')m[name](n,choose,read,consume);else m[name](n,read,consume);}catch(e){log.push(['throw',e.constructor.name]);}}
 if(m.caught)for(const n of [0,1,3]){
 log.push(['caught',n]);try{m.caught(n,read,consume,failed);}catch(e){log.push(['throw',e.constructor.name]);}}
 console.log(JSON.stringify(log));`);
 for(const name of ['loops','caught']) for(const suffix of ['', '-O1']){
  const output=join(temp,name+suffix);run(engine,[join(fixture,`${name}${suffix}.abc`),output,'--workers','8','--debug-artifacts']);
  const records=JSON.parse(readFileSync(join(output,'manifest.json'))).records;
  const record=records.find(r=>r.source_status===0);assert.ok(record,JSON.stringify(records));
  const emitted=join(output,record.source);run(process.execPath,['--check',emitted]);
  const original=join(temp,`${name}-original.mjs`);writeFileSync(original,readFileSync(join(fixture,`${name}.js`)));
  const modes=name==='caught'?['normal','throw','consume','handler']:['normal','throw'];
  for(const mode of modes)assert.equal(run(process.execPath,[runner,emitted,mode]),run(process.execPath,[runner,original,mode]));
 }
} finally {rmSync(temp,{recursive:true,force:true});}
