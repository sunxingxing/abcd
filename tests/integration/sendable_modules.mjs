// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {sourceBody} from './source_header.mjs';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join,dirname} from 'node:path';
import {tmpdir} from 'node:os';
import {pathToFileURL} from 'node:url';
const [structure,compiler,input,sharedInput,probe,unit,semantic]=process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-sendable-modules-'));
const run=(exe,args,status=0)=>{const r=spawnSync(exe,args,{encoding:'utf8',timeout:120000,maxBuffer:32*1024*1024});assert.ifError(r.error);assert.equal(r.status,status,r.stderr);return r.stdout;};
const compile=(path,name,level)=>{const abc=join(dir,name.replaceAll('/','_')+'.abc');run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,'--record-name='+name,'--output='+abc,path]);return abc;};
function exported(abc,label){const out=join(dir,label);run(structure,[abc,out,'--workers','8','--debug-artifacts','--value-source','--language-source']);const m=JSON.parse(readFileSync(join(out,'manifest.json')));const r=m.records.find(r=>r.source_status!==2);assert.equal(r.source_complete,true,JSON.stringify(r));assert.equal(r.source_language,'arkts');assert.match(r.source,/\.ets$/);return {r,text:readFileSync(join(out,r.source),'utf8')};}
const proof=(abc,record)=>JSON.parse(run(probe,record?[abc,String(record)]:[abc]));
const erase=s=>s.replace(/^\s*(?:lock_|books_)\s*:\s*library\.[A-Za-z.]+\s*;\s*$/gm,'');
async function checkCompletedClassSlots() {
  const input = join(dir, 'completed-class-slots.ts');
  const original = `
    class A {
      static value: number = 17;
      constructor() { "use sendable"; }
    }
    class B {
      static value: number = 23;
      constructor() { "use sendable"; }
    }
    export class C {
      constructor() { "use sendable"; }
      static first() { return A; }
      static second() { return B; }
      static values() { return [A.value, B.value]; }
    }
  `;
  writeFileSync(input, original);
  const events = assembly => {
    const entry = /^\.function [^\n]+\.func_main_0\([^\n]*\) \{\n([\s\S]*?)^\}/m.exec(assembly);
    assert.ok(entry);
    return entry[1].split('\n').flatMap(line => {
      const event = /^\s*(callruntime\.definesendableclass|callthis0|callruntime\.stsendablevar)\b/.exec(line);
      return event ? [event[1]] : [];
    });
  };
  const wanted = [
    'callruntime.definesendableclass', 'callthis0', 'callruntime.stsendablevar',
    'callruntime.definesendableclass', 'callthis0', 'callruntime.stsendablevar',
    'callruntime.definesendableclass',
  ];
  const load = (text, tag) =>
    import(`data:text/javascript,${encodeURIComponent(text.replaceAll('value: number', 'value'))}#${tag}`);
  for (const opt of [0, 1, 2]) {
    const label = `completed-slots-O${opt}`;
    const abc = join(dir, label + '.abc');
    const output = join(dir, label);
    const options = ['--module', '--merge-abc', '--extension=ts', `--opt-level=${opt}`, '--dump-assembly'];
    assert.deepEqual(events(run(compiler, [...options, `--output=${abc}`, input])), wanted);
    run(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    assert.match(record.source, /\.ets$/);
    const emitted = join(output, record.source);
    const recompiled = join(dir, label + '-emitted.abc');
    assert.deepEqual(events(run(compiler, [...options, `--output=${recompiled}`, emitted])), wanted);
    const {C: expected} = await load(original, label + '-source');
    const {C: actual} = await load(readFileSync(emitted, 'utf8'), label + '-recovered');
    for (const load of ['first', 'second']) {
      assert.equal(actual[load]().name, expected[load]().name);
      assert.equal(actual[load]().value, expected[load]().value);
      assert.equal(actual[load](), actual[load]());
    }
    assert.notEqual(actual.first(), actual.second());
    assert.deepEqual(actual.values(), expected.values());
  }
}
async function observeCheckedArgument(Bridge, take, fault) {
  const events = [];
  const token = {};
  function observe(site, value) {
    events.push(site);
    if (fault === site) throw token;
    return value;
  }
  const receiver = {
    get push() {
      return observe('lookup', function (...args) {
        assert.equal(this, receiver);
        observe('invoke');
        if (fault === 'reject') return Promise.reject(token);
        return args;
      });
    },
    fail(error) {
      assert.equal(error, token);
      return observe('catch', 'caught');
    },
  };
  const input = {
    get value() { return observe('value', 7); },
    get tail() { return observe('tail', 9); },
    get take() { return observe('condition', take); },
    get other() { return observe('other', 'other'); },
  };
  try {
    const result = await new Bridge().run(receiver, input);
    return {events, result: structuredClone(result)};
  } catch (error) {
    assert.equal(error, token);
    return {events, result: 'rejected'};
  }
}
async function checkedSendableArguments() {
  const eraseTypes = text => text.replace(/^\s*value\s*:\s*number\s*;\s*$/gm, '')
    .replace(/\bvalue: number\b/g, 'value');
  let comparisons = 0;
  for (const [name, qualifier, expression] of [
    ['constructor', '', 'return owner.push(new Packet(input.value));'],
    ['await', 'async ', 'return await owner.push("first", new Packet(input.value), input.tail);'],
    ['selection', '', 'return owner.push(input.take ? new Packet(input.value) : input.other);'],
  ]) {
    const source = `
class Packet {
  value: number;
  constructor(value: number) { "use sendable"; this.value = value; }
}
export class Bridge {
  constructor() { "use sendable"; }
  ${qualifier}run(owner, input) {
    try { ${expression} } catch (error) { return owner.fail(error); }
  }
}
`;
    const sourcePath = join(dir, `pair-${name}.ts`);
    writeFileSync(sourcePath, source);
    const {Bridge: expected} = await import(`data:text/javascript,${encodeURIComponent(eraseTypes(source))}`);
    for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
      const label = `pair-${name}-${api}-O${opt}`;
      const pack = (path, abc) => run(compiler, ['--module', '--merge-abc', '--extension=ts',
        '--dump-assembly', `--target-api-version=${api}`,
        ...(api === 12 ? ['--target-api-sub-version=beta3'] : []), `--opt-level=${opt}`,
        `--output=${abc}`, path]);
      const abc = join(dir, label + '.abc');
      const original = pack(sourcePath, abc);
      assert.match(original, /\bldsendablevar\b/);
      assert.match(original, /\bthrow\.undefinedifholewithname\b/);
      const recovered = exported(abc, label);
      const output = join(dir, label + '.ets');
      writeFileSync(output, recovered.text);
      const recompiled = pack(output, join(dir, label + '-again.abc'));
      assert.match(recompiled, /\bldsendablevar\b/);
      assert.match(recompiled, /\bthrow\.undefinedifholewithname\b/);
      const {Bridge: actual} = await import(`data:text/javascript,${encodeURIComponent(eraseTypes(recovered.text))}`);
      for (const take of [false, true]) {
        const {events} = await observeCheckedArgument(expected, take);
        const faults = [null, ...events, ...(name === 'await' ? ['reject'] : [])];
        for (const fault of faults) {
          assert.deepEqual(await observeCheckedArgument(actual, take, fault),
            await observeCheckedArgument(expected, take, fault), `${label}/${take}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}
try {
  const base=exported(input,'plain'),shared=exported(sharedInput,'shared');
  assert.match(sourceBody(shared.text), /^"use shared";/);assert(!base.text.includes('"use shared"'));
  const [method]=JSON.parse(readFileSync(join(dir,'shared',shared.r.method_positions),'utf8')).positions;
  assert.ok(Number.isInteger(method?.method));
  const cli=JSON.parse(run(semantic,[sharedInput,String(method.method),'--record-source','--language-source']));
  assert.equal(cli.source_language,'arkts');assert.equal(cli.source_failure,undefined);
  // O1 can remove directive loads and redundant module guards. Compare
  // the complete probe output at the same optimization level for mutants too.
  const contracts = {cache: [proof(input)], shared: [proof(sharedInput)]};
  for(const [abc,result,name] of [[input,base,'cache'],[sharedInput,shared,'shared']]){
    assert.match(result.text,/lock_: library\.Lock;/);assert.match(result.text,/books_: library\.Store;/);
    const optimized = compile(join(dirname(abc), name + '.ts'), name, 1);
    contracts[name].push(proof(optimized));
    const optimizedSource = exported(optimized, name + '-optimized');
    for (const [level, recovered] of [result, optimizedSource].entries()) {
      const file = join(dir, name + '.ets');
      writeFileSync(file, recovered.text);
      assert.deepEqual(proof(compile(file, name, level)), contracts[name][level]);
    }
    const details=proof(abc)[0];assert.equal(details.shared,name==='shared');assert.equal(details.common_js,false);assert.equal(details.tla,false);assert.equal(details.sendable_environments,0);
    const c=details.classes[0];assert.deepEqual(c.fields.map(f=>f.mask),[32,32]);assert.deepEqual(c.constructor_body.reads.map(r=>[r.domain,r.slot,r.guard]),[[1,0,true],[1,0,true]]);
    assert.equal(c.member_bodies.length,3);for(const m of c.member_bodies){assert.equal(m.async_enter,1);assert.equal(m.callbacks.length,1);assert.equal(m.reject,1);}
  }
  // Ordinary-call source oracle only. Locks/shared heap and field enforcement
  // are Ark runtime gaps, not simulated by this small deterministic dependency.
  writeFileSync(join(dir,'dependency.mjs'),`export const trace=[]; export let mode='';export function reset(m){trace.length=0;mode=m;}
    class Lock {constructor(){trace.push('newLock');if(mode==='lock')throw new TypeError();}async run(f){trace.push('run');await 0;trace.push('callback');return f();}}
    class Store {constructor(){trace.push('newStore');this.values=new Map();}put(k,v){trace.push(['put',k,v]);if(mode==='put')throw new RangeError();this.values.set(k,v);}get(k){trace.push(['get',k]);if(mode==='get')throw new SyntaxError();return this.values.get(k);}keys(){trace.push('keys');return [...this.values.keys()];}}
    let library={get Lock(){trace.push('LockGetter');if(mode==='getter')throw new ReferenceError();return Lock;},Store};
    export {library as default};export function replace(){library={get Lock(){trace.push('replacedLockGetter');return Lock;},Store};}`);
  const source=readFileSync(join(dirname(input),'cache.ts'),'utf8');
  writeFileSync(join(dir,'oracle.mjs'),erase(source));writeFileSync(join(dir,'result.mjs'),erase(base.text));
  run(process.execPath,['--check',join(dir,'result.mjs')]);
  const {Cache:Oracle}=await import(pathToFileURL(join(dir,'oracle.mjs'))),{Cache:Actual}=await import(pathToFileURL(join(dir,'result.mjs')));
  const dep=await import(pathToFileURL(join(dir,'dependency.mjs')));
  async function observe(C,mode){dep.reset(mode);const t=dep.trace;try{const c=new C();t.push(['length',C.length]);const p=c.put('a',4);t.push('after-put');t.push(['put-result',await p]);t.push(['get-result',await c.get('a')]);t.push(['keys-result',await c.keys()]);}catch(e){t.push(['throw',e.constructor.name]);}return structuredClone(t);}
  for(const mode of ['', 'getter','lock','put','get'])assert.deepEqual(await observe(Actual,mode),await observe(Oracle,mode));
  dep.replace();assert.deepEqual(await observe(Actual,''),await observe(Oracle,''));
  // Shared module initialization and exported identity remain observable even
  // when Node treats the Ark directive as an ordinary directive string.
  writeFileSync(join(dir,'shared-oracle.mjs'),erase(readFileSync(join(dirname(sharedInput),'shared.ts'),'utf8')));
  writeFileSync(join(dir,'shared-result.mjs'),erase(shared.text));
  const sharedTrace=async file=>{dep.reset('');const m=await import(pathToFileURL(join(dir,file)));const initial=structuredClone(dep.trace);assert(m.cache instanceof m.Cache);await m.cache.put('shared',9);assert.equal(await m.cache.get('shared'),9);assert.equal((await import(pathToFileURL(join(dir,file)))).cache,m.cache);return [initial,structuredClone(dep.trace)];};
  assert.deepEqual(await sharedTrace('shared-result.mjs'),await sharedTrace('shared-oracle.mjs'));
  for(const [label,text] of [['not-shared',shared.text.replace('\"use shared\";','')],['wrong-export',shared.text.replace(' as cache',' as other')]]){
    for (const level of [0, 1]) {
      const file=join(dir,label+'.ets');writeFileSync(file,text);assert.notDeepEqual(proof(compile(file,'shared',level)),contracts.shared[level],label);
    }
  }
  const mutated=erase(base.text).replace(/this\.books_ = new library\.Store\(\);/,'');writeFileSync(join(dir,'mutant.mjs'),mutated);
  const {Cache:Mutant}=await import(pathToFileURL(join(dir,'mutant.mjs')));assert.notDeepEqual(await observe(Mutant,''),await observe(Oracle,''));
  // Actual source mutations must change the independent ABC contract.
  for(const [label,text] of [['directive',base.text.replace('"use sendable"','"ordinary"')],['mask',base.text.replace('lock_: library.Lock','lock_: number')],['store',base.text.replace(/this\.books_ = new library\.Store\(\);/,'')]]){
    for (const level of [0, 1]) {
      const file=join(dir,label+'.ets');writeFileSync(file,text);assert.notDeepEqual(proof(compile(file,'cache',level)),contracts.cache[level],label);
    }
  }
  // A direct imported constructor is the depth-zero form of the same proof.
  const direct=join(dir,'direct.ts');writeFileSync(direct,`import Lock from './dependency.mjs';export class Direct { value:Lock; constructor(){"use sendable";this.value=new Lock();} }`);
  for (const level of [0, 1]) {
    const directAbc=compile(direct,'direct',level),directResult=exported(directAbc,'direct-out-'+level);
    assert.match(directResult.text,/value: Lock;/);const directEts=join(dir,'direct.ets');writeFileSync(directEts,directResult.text);
    assert.deepEqual(proof(compile(directEts,'direct-again',level)),proof(directAbc));
  }
  const nested=join(dir,'nested.ts');
  writeFileSync(nested,`
import { transform } from './operation.mjs';
export class Bridge {
  constructor() { "use sendable"; }
  read(value: number) {
    const evaluate = () => {
      const inner = () => transform(value);
      return inner();
    };
    return evaluate();
  }
  async safe(value: number) {
    const evaluate = async () => {
      try { return await transform(value); }
      catch (error) { return error.name; }
    };
    return await evaluate();
  }
  throughClass(value: number) {
    class Evaluator {
      read(input: number) { return transform(input); }
    }
    return new Evaluator().read(value);
  }
  throughObject(value: number) {
    const evaluator = { read(input: number) { return transform(input); } };
    return evaluator.read(value);
  }
}
export function ordinary(value: number) {
  const evaluate = () => transform(value);
  return evaluate();
}
`);
  writeFileSync(join(dir,'operation.mjs'),`
export let transform = value => value * 3;
export function replace() {
  transform = value => {
    if (value < 0) throw new RangeError('negative');
    return value * 5;
  };
}
`);
  for (const api of [12,18]) for (const opt of [0,1,2]) {
    const label=`nested-${api}-O${opt}`;
    const emitted=join(dir,label+'.ets');
    const pack=(path,output)=> {
      const abc=join(dir,output+'.abc');
      const assembly=run(compiler,['--module','--merge-abc','--extension=ts','--dump-assembly',
        `--target-api-version=${api}`,`--opt-level=${opt}`,`--record-name=${label}`,`--output=${abc}`,path]);
      const domains=[(assembly.match(/^\s+callruntime\.ldsendableexternalmodulevar\b/gm)||[]).length,
        (assembly.match(/^\s+ldexternalmodulevar\b/gm)||[]).length];
      return {abc,domains};
    };
    const original=pack(nested,label);
    assert.deepEqual(original.domains,[4,1]);
    const recovered=exported(original.abc,label+'-out');
    writeFileSync(emitted,recovered.text);
    const recompiled=pack(emitted,label+'-again');
    assert.deepEqual(recompiled.domains,original.domains);
    const js=join(dir,label+'.mjs');
    writeFileSync(js,recovered.text);
    const {Bridge,ordinary}=await import(pathToFileURL(js));
    const {replace}=await import(pathToFileURL(join(dir,'operation.mjs')));
    const bridge=new Bridge();
    assert.equal(bridge.read(2),ordinary(2));
    replace();
    assert.equal(bridge.read(2),10);
    assert.equal(bridge.throughClass(2),10);
    assert.equal(bridge.throughObject(2),10);
    assert.equal(ordinary(2),10);
    assert.equal(await bridge.safe(-1),'RangeError');
    assert.equal(await bridge.safe(3),15);
  }
  // With no nominal witness the output retains the actual generic storage mask.
  const unknown=join(dir,'unknown.ts');writeFileSync(unknown,'export class Unknown<T>{ value:T;constructor(){"use sendable";}}');
  for (const level of [0, 1]) {
    const unknownAbc=compile(unknown,'unknown',level),storage=exported(unknownAbc,'unknown-out-'+level);
    assert.match(storage.text,/value: ArkStorage0\.Generic;/);
    const unknownEts=join(dir,'unknown-emitted.ets');writeFileSync(unknownEts,storage.text);
    assert.deepEqual(proof(compile(unknownEts,'unknown-again',level)),proof(unknownAbc));
  }
  for (const level of [0, 1]) {
    for(const n of [200,201,400,800]){
      const file=join(dir,'scale'+n+'.ts');writeFileSync(file,`import library from './dependency.mjs';export class Fields {${Array.from({length:n},(_,i)=>`f${i}: library.Lock;`).join('\n')}constructor(){"use sendable";${Array.from({length:n},(_,i)=>`this.f${i}=new library.Lock();`).join('\n')}}}`);
      const abc=compile(file,'scale'+n,level);assert.match(run(unit,[abc]),new RegExp('types='+n+'\\b'));
      const result=exported(abc,'scale-out'+n+'-'+level);const ets=join(dir,'scale-out'+n+'.ets');writeFileSync(ets,result.text);assert.deepEqual(proof(compile(ets,'scale-again'+n,level)),proof(abc));
    }
  }
  console.log(`${await checkedSendableArguments()} guarded Sendable argument comparisons`);
  await checkCompletedClassSlots();
  console.log('sendable domain/guard, async member captures, GENERIC spelling, shared table and actual round trips; Node ordinary-call differential; 200/201/400/800 and mutations passed');
}finally{rmSync(dir,{recursive:true,force:true});}
