// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {pathToFileURL} from 'node:url';
const [structure,compiler,input,probe,unit,metadataProbe] = process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-sendable-source-'));
function run(exe,args) { const r=spawnSync(exe,args,{encoding:'utf8',timeout:120000,maxBuffer:16*1024*1024});assert.ifError(r.error);assert.equal(r.status,0,r.stderr);return r.stdout; }
try {
  const out=join(dir,'out');run(structure,[input,out,'--value-source','--language-source']);
  const manifest=JSON.parse(readFileSync(join(out,'manifest.json')));
  const record=manifest.records.find(r=>r.source_status!==2);
  assert.equal(record.source_complete,true,JSON.stringify(record));
  assert.equal(record.source_language,'arkts');assert.match(record.source,/\.ets$/);
  const text=readFileSync(join(out,record.source),'utf8');
  assert.match(text,/value\s*:\s*number\s*;/);assert.match(text,/constructor\([^)]*\)\s*\{\s*"use sendable";/);
  const abc=join(dir,'recompiled.abc');
  const emitted=join(dir,'emitted.ets');writeFileSync(emitted,text);
  // Erase storage-only TS descriptions, not constructor [[Set]] statements.
  // Node proves ordinary-call semantics only, never shared heap/type checks.
  const js=text.replace(/^\s*value\s*:\s*number\s*;\s*$/gm,'');
  const module=join(dir,'closed.mjs');writeFileSync(module,js);
  const {Closed}=await import(pathToFileURL(module));
  assert.equal(Closed.length,1);assert.equal(Closed.name,'Closed');assert.equal(new Closed().read(),undefined);assert.equal(new Closed(undefined).read(),undefined);const a=new Closed(7),b=new Closed(9);
  assert.equal(a.read(),7);assert.equal(b.read(),9);a.value=12;assert.equal(a.read(),12);
  const trace=[];Object.defineProperty(Object.prototype,'value',{configurable:true,set(v){trace.push(v);}});
  try {new Closed(4);assert.deepEqual(trace,[0,4]);}finally{delete Object.prototype.value;}
  const original=JSON.parse(run(probe,[input]));
  for (const level of [0, 1]) {
    run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,'--record-name=sendable_closed',`--output=${abc}`,emitted]);
    assert.deepEqual(JSON.parse(run(probe,[abc])),original);
  }
  const named = join(dir, 'named.ts');
  writeFileSync(named, `export class Owner {
    constructor() { "use sendable"; }
    static identity() { return Owner; }
    static delayed(value) {
      const read = () => value;
      return async () => { await read(); return Owner; };
    }
    static log(sink, value) {
      try {
        return sink.record(Owner.name, "value=" + value);
      } catch (error) {
        return error;
      }
    }
  }`);
  for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
    const label = `named-${api}-${opt}`;
    const binary = join(dir, label + '.abc');
    const options = ['--module', '--merge-abc', '--extension=ts',
      `--target-api-version=${api}`, `--opt-level=${opt}`, `--record-name=${label}`];
    run(compiler, [...options, `--output=${binary}`, named]);
    const body = run(unit, [binary, '--print-named-class']);
    assert.match(body, /class Owner\b/);
    const path = join(dir, label + '.mjs');
    writeFileSync(path, `export let binding = ${body};\nexport function replace() { binding = class Other {}; }`);
    const {binding, replace} = await import(pathToFileURL(path));
    const identity = binding.identity;
    const read = binding.delayed(3);
    replace();
    assert.equal(identity.call(class Other {}), binding);
    assert.equal(await read(), binding);
    run(compiler, [...options, `--output=${join(dir, label + '-again.abc')}`, path]);
    const output = join(dir, label + '-out');
    run(structure, [binary, output, '--value-source']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json')))
      .records.find(r => r.source_status !== 2);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    const recovered = readFileSync(join(output, record.source), 'utf8');
    assert.match(recovered, /class Owner\b/);
    const module = join(dir, label + '-recovered.mjs');
    writeFileSync(module, recovered);
    const {Owner} = await import(pathToFileURL(module));
    assert.equal(Owner.identity.call({}), Owner);
    assert.equal(await Owner.delayed(3)(), Owner);
    const order = [];
    const abrupt = {};
    const value = {[Symbol.toPrimitive]() { order.push('value'); return 7; }};
    const sink = {get record() {
      order.push('get');
      return function(...args) {
        assert.equal(this, sink);
        order.push('call');
        return args;
      };
    }};
    assert.deepEqual(Owner.log(sink, value), ['Owner', 'value=7']);
    assert.deepEqual(order, ['get', 'value', 'call']);
    order.length = 0;
    assert.equal(Owner.log({get record() { order.push('get'); throw abrupt; }}, value), abrupt);
    assert.deepEqual(order, ['get']);
    const recompiled = join(dir, label + '-recovered.abc');
    run(compiler, [...options, `--output=${recompiled}`, module]);
    assert.deepEqual(JSON.parse(run(probe, [recompiled])), JSON.parse(run(probe, [binary])));
  }
  const staticReceiverCases = {
    flags: ['Flags.left | Flags.right', false, true],
    shared: ['Flags.left | Flags.right', false, true],
    getters: ['Flags.left - Flags.right', true, true],
    otherClass: ['Other.left | Flags.right', true, true],
    nested: ['(Flags.left + globalThis.observe("middle", this)) | Flags.right', true, true],
    ordinary: ['Flags.left - Flags.right', true, false],
  };
  let staticReceiverComparisons = 0;
  let receiverModuleInstance = 0;
  async function observeStaticReceivers(text, fault) {
    const events = [];
    const error = new Error(fault);
    const observe = (event, owner) => {
      events.push([event, owner.name]);
      if (event === fault) throw error;
    };
    globalThis.observe = (side, owner) => {
      observe(side, owner);
      return { [Symbol.toPrimitive]() {
        observe(`${side}:coerce`, owner);
        return {left: 4, middle: 2, right: 9}[side];
      } };
    };
    try {
      const plain = text.replace(/:\s*number\b/g, '');
      // Give each module evaluation its own identity so failed fields cannot
      // seed a later import or reuse an earlier initialized class.
      const url = `data:text/javascript,${encodeURIComponent(plain)}#${receiverModuleInstance++}`;
      const {Flags} = await import(url);
      const field = Object.getOwnPropertyDescriptor(Flags, 'mask');
      return {events, name: Flags.name, field};
    } catch (exception) {
      assert.equal(exception, error);
      return {events, thrown: true};
    } finally {
      delete globalThis.observe;
    }
  }
  const classShape = path => JSON.parse(run(probe, [path])).map(({sendable_environments, ...shape}) => shape);
  for (const [name, [expression, getters, sendable]] of Object.entries(staticReceiverCases)) {
    const left = 'static get left(): number { return globalThis.observe("left", this); }';
    const source = `
${name === 'shared' ? '"use shared";' : ''}
${name === 'otherClass' ? `class Other { ${left} }` : ''}
export class Flags {
  ${sendable ? 'constructor() { "use sendable"; }' : ''}
  ${getters ? `${left} static get right(): number { return globalThis.observe("right", this); }` :
      'static left: number = 1; static right: number = 1 << 1;'}
  static mask: number = ${expression};
}`;
    for (const api of [12, 18, 24]) for (const opt of [0, 1, 2]) {
      const label = `static-receiver-${name}-${api}-O${opt}`;
      const input = join(dir, `${label}.ts`);
      const binary = join(dir, `${label}.abc`);
      const output = join(dir, `${label}-out`);
      const options = ['--module', '--merge-abc', '--extension=ts',
        `--target-api-version=${api}`, ...(api === 12 ? ['--target-api-sub-version=beta3'] : []),
        `--opt-level=${opt}`, `--record-name=${label}`];
      writeFileSync(input, source);
      run(compiler, [...options, `--output=${binary}`, input]);
      run(structure, [binary, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const row = JSON.parse(readFileSync(join(output, 'manifest.json')))
        .records.find(record => record.source_status !== 2);
      assert.equal(row.source_complete, true, `${label} ${JSON.stringify(row.source_failure ?? row.source_printing)}`);
      const recovered = readFileSync(join(output, row.source), 'utf8');
      const faults = getters ? [undefined, 'left', 'middle', 'right', 'left:coerce', 'right:coerce'] : [undefined];
      for (const fault of faults) {
        const expected = await observeStaticReceivers(source, fault);
        assert.deepEqual(await observeStaticReceivers(recovered, fault), expected, `${label}/${fault}`);
        ++staticReceiverComparisons;
      }
      if (sendable) {
        const emitted = join(dir, `${label}-again.ets`);
        const recompiled = join(dir, `${label}-again.abc`);
        writeFileSync(emitted, recovered);
        run(compiler, [...options, `--output=${recompiled}`, emitted]);
        assert.deepEqual(classShape(recompiled), classShape(binary), label);
      }
    }
  }
  console.log(`${staticReceiverComparisons} static receiver behavior comparisons`);
  // Call the same captured read on both sides of the class declaration. The
  // cloned Sendable module and the ordinary closure both see live storage.
  const declarations = {
    ordinary: `export function factory() { return () => Table; }
globalThis.publish(factory);`,
    cloned: `export class Lookup {
  constructor(publish) {
    "use sendable";
    publish(() => () => { try { return Table; } catch (error) { return error; } });
  }
}
new Lookup(globalThis.publish);`,
  };
  async function observeModuleSlot(file) {
    let before, read;
    globalThis.publish = factory => {
      read = factory();
      try { before = read(); } catch (error) { before = error; }
    };
    try {
      await import(pathToFileURL(file));
      const after = read();
      assert.equal(before.name, 'ReferenceError');
      assert.equal(after.name, 'Table');
      assert.equal(after, read());
      return [before.name, before.message, after.name];
    } finally {
      delete globalThis.publish;
    }
  }
  for (const [family, declaration] of Object.entries(declarations)) {
    const source = `${declaration}\nclass Table { constructor() { "use sendable"; } }`;
    const input = join(dir, `${family}-slot.mjs`);
    writeFileSync(input, source);
    const expected = await observeModuleSlot(input);
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const label = `${family}-slot-${api}-O${opt}`;
      const options = ['--module', '--merge-abc', '--extension=ts', '--dump-assembly',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--record-name=${label}`];
      const binary = join(dir, `${label}.abc`);
      const expectSlot = assembly => {
        assert.match(assembly, /callruntime\.ldsendablevar\b/);
        assert.match(assembly, /throw\.undefinedifholewithname (?:"Table"|Table)\s*$/m);
      };
      expectSlot(run(compiler, [...options, `--output=${binary}`, input]));
      const output = join(dir, `${label}-out`);
      run(structure, [binary, output, '--value-source']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json')))
        .records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      const recovered = readFileSync(join(output, record.source), 'utf8');
      assert.match(recovered, /^class Table\s*\{/m);
      const emitted = join(dir, `${label}-recovered.mjs`);
      writeFileSync(emitted, recovered);
      assert.deepEqual(await observeModuleSlot(emitted), expected);
      expectSlot(run(compiler, [...options, `--output=${join(dir, `${label}-again.abc`)}`, emitted]));
    }
  }
  function roundtripMutation(label,changed) {
    assert.notEqual(changed,text,label+' mutation located');
    const file=join(dir,label+'.ets'),abc=join(dir,label+'.abc');writeFileSync(file,changed);
    for (const level of [0, 1]) {
      run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,'--record-name=sendable_closed',`--output=${abc}`,file]);
      assert.notDeepEqual(JSON.parse(run(probe,[abc])),original,label+' mutation must be detected');
    }
  }
  roundtripMutation('missing-directive',text.replace('"use sendable"','"ordinary"'));
  roundtripMutation('wrong-mask',text.replace('value: number','value: string'));
  roundtripMutation('missing-set',text.replace(/\s*this\.value = 0;/,''));
  roundtripMutation('extra-initializer',text.replace('value: number;','value: number = 1;'));
  // Source-oracle differential compares ordinary calls. The field declarations
  // are storage-only ArkTS input, so erase them entirely before Node execution.
  const oracle=join(dir,'oracle.mjs');
  writeFileSync(oracle,`export class Closed { constructor(value) { this.value=0; this.value=value; } read(){return this.value;} }`);
  const Oracle=(await import(pathToFileURL(oracle))).Closed;
  function observe(C,throwAt=0) {
    const trace=[];let count=0;const values=new WeakMap();
    Object.defineProperty(Object.prototype,'value',{configurable:true,
      set(v){trace.push(['set',v]);if(++count===throwAt)throw new RangeError();values.set(this,v);},
      get(){trace.push(['get']);return values.get(this);}});
    try {const a=new C(7);trace.push(['read',a.read()],['length',C.length]);a.value=12;trace.push(['read',a.read()]);}
    catch(e){trace.push(['throw',e.constructor.name]);}
    finally {delete Object.prototype.value;}
    return trace;
  }
  for(const n of [0,1,2,3])assert.deepEqual(observe(Closed,n),observe(Oracle,n));
  const mutated=join(dir,'mutated.mjs');writeFileSync(mutated,js.replace(/\s*this\.value = 0;/,''));
  const Mutant=(await import(pathToFileURL(mutated))).Closed;
  assert.notDeepEqual(observe(Mutant),observe(Oracle),'missing [[Set]] mutation');
  // Production discovery + finished proof on geometric field counts, including
  // the 200/201 boundary. The C++ test finds exact byte/work admission floors.
  for(const n of [200,201,400,800]) {
    const ts=join(dir,'scale'+n+'.ts'),abc=join(dir,'scale'+n+'.abc');
    writeFileSync(ts,`export class Fields { ${Array.from({length:n},(_,i)=>`f${i}: number;`).join('\n')} constructor(){ "use sendable"; } }`);
    for (const level of [0, 1]) {
      run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,`--record-name=scale${n}`,`--output=${abc}`,ts]);
      assert.match(run(unit,[abc]),new RegExp(`fields=${n} instance=${n}`));
      const out=join(dir,'scale-out'+n+'-'+level);run(structure,[abc,out,'--value-source','--language-source']);
      const r=JSON.parse(readFileSync(join(out,'manifest.json'))).records.find(r=>r.source_status!==2);
      assert.equal(r.source_complete,true);const code=readFileSync(join(out,r.source),'utf8');
      assert.equal((code.match(/f[0-9]+: number;/g)||[]).length,n);
      const ets=join(dir,'scale-emitted'+n+'.ets'),again=join(dir,'scale-again'+n+'.abc');writeFileSync(ets,code);
      run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,`--record-name=scale${n}`,`--output=${again}`,ets]);
      assert.deepEqual(JSON.parse(run(probe,[again])),JSON.parse(run(probe,[abc])));
    }

  }
  // All primitive/union spellings, plus quoted and contextual-keyword storage
  // names. This checks TS grammar and exact frontend mask reconstruction.
  const types=[[1,'number'],[2,'string'],[4,'boolean'],[16,'bigint'],[64,'null'],[128,'undefined']];
  const fields=[];for(let mask=1;mask<256;++mask)if(!(mask&40))fields.push(`f${mask}: ${types.filter(([b])=>b&mask).map(([,s])=>s).join(' | ')};`);
  fields.push('"odd-key": string;','static: boolean;','private: bigint;');
  for (const level of [0, 1]) {
    const ts=join(dir,'types.ts'),typesAbc=join(dir,'types.abc'),typesOut=join(dir,'types-out-'+level);
    writeFileSync(ts,`export class Types { ${fields.join('\n')} constructor(){ "use sendable"; } }`);
    run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,'--record-name=types',`--output=${typesAbc}`,ts]);
    run(structure,[typesAbc,typesOut,'--value-source','--language-source']);
    const tr=JSON.parse(readFileSync(join(typesOut,'manifest.json'))).records.find(r=>r.source_status!==2);
    assert.equal(tr.source_complete,true,JSON.stringify(tr));
    const ets=join(dir,'types-emitted.ets'),typesAgain=join(dir,'types-again.abc');writeFileSync(ets,readFileSync(join(typesOut,tr.source)));
    run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,'--record-name=types',`--output=${typesAgain}`,ets]);
    assert.deepEqual(JSON.parse(run(probe,[typesAgain])),JSON.parse(run(probe,[typesAbc])));
  }

  const derivedTs=join(dir,'derived.ts'), derivedEmitted=join(dir,'derived-emitted.ets');
  writeFileSync(derivedTs,`
export class Parent {
  base: number;
  constructor(base: number) {
    "use sendable";
    if (base < 0) throw new RangeError("base");
    this.base = base;
  }
}
export class Child extends Parent {
  extra: number;
  constructor(base: number) {
    "use sendable";
    super(base);
    this.extra = this.base + 1;
  }
}
`);
  for (const api of [12,18]) for (const opt of [0,1,2]) {
    const label=`derived-${api}-O${opt}`;
    const binary=join(dir,label+'.abc'), output=join(dir,label+'-out');
    const again=join(dir,label+'-roundtrip.abc');
    const options=['--module','--merge-abc','--extension=ts',
      `--target-api-version=${api}`,`--opt-level=${opt}`,`--record-name=${label}`];
    run(compiler,[...options,`--output=${binary}`,derivedTs]);
    run(structure,[binary,output,'--value-source']);
    const entry=JSON.parse(readFileSync(join(output,'manifest.json'))).records.find(r=>r.source_status!==2);
    assert.equal(entry.source_complete,true,JSON.stringify(entry));
    assert.equal(entry.source_language,'arkts');
    const derived=readFileSync(join(output,entry.source),'utf8');
    writeFileSync(derivedEmitted,derived);
    run(compiler,[...options,`--output=${again}`,derivedEmitted]);
    const before=JSON.parse(run(probe,[binary]));
    assert.deepEqual(before[0].classes.map(c=>c.heritage),[false,true]);
    assert.deepEqual(JSON.parse(run(probe,[again])),before);
    const behavior=join(dir,label+'.mjs');
    writeFileSync(behavior,derived.replace(/^\s*(base|extra): number;\s*$/gm,''));
    const {Parent,Child}=await import(pathToFileURL(behavior));
    const value=new Child(5);
    assert(value instanceof Parent);
    assert.deepEqual([value.base,value.extra],[5,6]);
    assert.throws(()=>new Child(-1),{name:'RangeError',message:'base'});
  }

  const staticFile=join(dir,'static.ts'), staticEmitted=join(dir,'static-emitted.ets');
  writeFileSync(staticFile,`
export class Static {
  static label: string = "seed";
  value: number;
  static count: number;
  static "odd-key": boolean | null = true;
  constructor() { "use sendable"; this.value = 7; }
}
`);
  for (const api of [12,18]) for (const opt of [0,1,2]) {
    const label=`static-${api}-O${opt}`;
    const binary=join(dir,label+'.abc'), output=join(dir,label+'-out');
    const again=join(dir,label+'-roundtrip.abc');
    const options=['--module','--merge-abc','--extension=ts',
      `--target-api-version=${api}`,`--opt-level=${opt}`,`--record-name=${label}`];
    run(compiler,[...options,`--output=${binary}`,staticFile]);
    run(structure,[binary,output,'--value-source']);
    const entry=JSON.parse(readFileSync(join(output,'manifest.json'))).records.find(r=>r.source_status!==2);
    assert.equal(entry.source_complete,true,JSON.stringify(entry));
    const code=readFileSync(join(output,entry.source),'utf8');
    assert.match(code,/static label: string = "seed";/);
    assert.match(code,/static count: number;/);
    assert.match(code,/static "odd-key": boolean \| null = true;/);
    assert.equal((code.match(/\bstatic\s+(?:label|count|"odd-key"):/g)||[]).length,3);
    writeFileSync(staticEmitted,code);
    run(compiler,[...options,`--output=${again}`,staticEmitted]);
    const before=JSON.parse(run(probe,[binary]));
    assert.deepEqual(JSON.parse(run(probe,[again])),before);
    assert.deepEqual(before[0].classes[0].fields,[
      {name:'value',mask:1,placement:0}, {name:'label',mask:2,placement:1},
      {name:'count',mask:1,placement:1}, {name:'odd-key',mask:68,placement:1}]);
    if (metadataProbe && api===18 && opt===2) {
      const {methods}=JSON.parse(readFileSync(join(output,entry.metadata)));
      const creator=methods.find(m=>m.class_sites?.some(s=>s.form==='sendable'));
      const site=creator.class_sites.find(s=>s.form==='sendable');
      const location=JSON.parse(run(metadataProbe,[binary,String(creator.entity),String(site.pc)]));
      const bytes=readFileSync(binary);
      // Swap the first two static keys in the descriptor only. The own
      // definitions in the initializer still execute in their original order.
      const first=location.field_types+5+10*location.instance_count, second=first+10;
      assert.equal(bytes.readUInt32LE(first),location.fields[1].key);
      assert.equal(bytes.readUInt32LE(second),location.fields[2].key);
      bytes.writeUInt32LE(location.fields[2].key,first);
      bytes.writeUInt32LE(location.fields[1].key,second);
      const ADLER_MOD=65521; let a=1,b=0;
      for (let i=12;i<bytes.length;++i) { a=(a+bytes[i])%ADLER_MOD; b=(b+a)%ADLER_MOD; }
      bytes.writeUInt32LE(((b<<16)|a)>>>0,8);
      const changed=join(dir,label+'-wrong-field-order.abc'), refused=join(dir,label+'-refused');
      writeFileSync(changed,bytes);
      run(structure,[changed,refused,'--value-source']);
      const record=JSON.parse(readFileSync(join(refused,'manifest.json'))).records.find(r=>r.source_status!==2);
      assert.equal(record.source_complete,false);
      assert.equal(record.source,undefined);
    }
  }
  // Valid wire-level ModuleExportName strings can lack a spelling in the
  // pinned TS parser. Keep a typed gate; never dereference a concurrent-only
  // witness in a Sendable-only module or publish invalid ArkTS.
  for(const [label,code,from,to] of [
    ['quoted-export','class Closed { value:number; constructor(){ "use sendable"; } } export {Closed as renamed};','renamed','ren-med'],
    ['quoted-import','import {foo as local} from "./dep"; export const copy=local; export class Closed {value:number;constructor(){ "use sendable"; }}','foo','f-o']]) {
    for (const level of [0, 1]) {
      const ts=join(dir,label+'.ts'),abc=join(dir,label+'.abc'),out=join(dir,label+'-out-'+level);writeFileSync(ts,code);
      run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,`--output=${abc}`,ts]);
      const bytes=readFileSync(abc),pattern=Buffer.from(from+'\0'),at=bytes.indexOf(pattern);
      assert(at>=0);assert.equal(bytes.indexOf(pattern,at+1),-1);Buffer.from(to+'\0').copy(bytes,at);
      const ADLER_MOD=65521;let a=1,b=0;for(let i=12;i<bytes.length;++i){a=(a+bytes[i])%ADLER_MOD;b=(b+a)%ADLER_MOD;}bytes.writeUInt32LE(((b<<16)|a)>>>0,8);writeFileSync(abc,bytes);
      run(structure,[abc,out,'--value-source','--language-source']);
      const refusal=JSON.parse(readFileSync(join(out,'manifest.json'))).records.find(r=>r.source_sendable);
      assert.equal(refusal.source_complete,false);assert.equal(refusal.source_sendable.kind,11,label+' binding spelling');
      assert.equal(refusal.source_sendable.pc,undefined,'module metadata has no instruction PC');
    }
  }
  const generic=join(dir,'generic.ts'),genericAbc=join(dir,'generic.abc'),genericOut=join(dir,'generic-out');
  const genericFields=Array.from({length:256},(_,mask)=>mask).filter(mask=>(mask&40)===32)
    .map(mask=>`f${mask}: ${['T',...types.filter(([bit])=>bit&mask).map(([,name])=>name)].join(' | ')};`);
  writeFileSync(generic,`import {marker as ArkStorage0} from "./dep";
    export const marker = ArkStorage0;
    export class ArkStorage1<T> {
      ${genericFields.join('\n')}
      constructor() { "use sendable"; }
    }`);
  for (const api of [12,18]) for (const level of [0,1,2]) {
    const options=['--module','--merge-abc','--extension=ts',`--target-api-version=${api}`,`--opt-level=${level}`];
    const output=`${genericOut}-${api}-${level}`;
    run(compiler,[...options,`--output=${genericAbc}`,generic]);
    run(structure,[genericAbc,output,'--value-source','--language-source']);
    const record=JSON.parse(readFileSync(join(output,'manifest.json'))).records.find(r=>r.source_status!==2);
    assert.equal(record.source_complete,true,JSON.stringify(record));
    const text=readFileSync(join(output,record.source),'utf8');
    assert.match(text,/declare namespace ArkStorage2 \{/);
    assert.match(text,/f160: ArkStorage2\.Generic \| undefined;/);
    const outputTs=join(dir,'generic-emitted.ets'),outputAbc=join(dir,'generic-output.abc');
    writeFileSync(outputTs,text);
    run(compiler,[...options,`--output=${outputAbc}`,outputTs]);
    assert.deepEqual(JSON.parse(run(probe,[outputAbc])),JSON.parse(run(probe,[genericAbc])));
  }
  const cloned=join(dir,'cloned-storage.ts');
  writeFileSync(cloned,`
    class Captured { constructor() { "use sendable"; } }
    export class Publisher {
      constructor(publish) { "use sendable"; publish(() => Captured); }
    }`);
  for (const api of [12,18]) for (const level of [0,1,2]) {
    const output=join(dir,`cloned-storage-${api}-${level}`);
    const binary=output+'.abc';
    run(compiler,['--module','--merge-abc','--extension=ts',`--target-api-version=${api}`,`--opt-level=${level}`,`--output=${binary}`,cloned]);
    run(structure,[binary,output,'--value-source','--language-source']);
    const record=JSON.parse(readFileSync(join(output,'manifest.json'))).records.find(r=>r.source_status!==2);
    assert(record, 'expected the module record');
    // An ordinary closure in a Sendable constructor inherits the same
    // module slot domain even though it inherits a cloned SourceTextModule.
    assert.equal(record.source_failure?.internal_value,undefined,JSON.stringify(record));
    assert(record.source_complete || record.source_failure?.evaluation,JSON.stringify(record));
  }
  const sendableFunctions = [
    ['named', 'export function worker(value) { "use sendable"; return value + 1; }', module => module.worker, 'worker', 1],
    ['async', 'export async function worker(value) { "use sendable"; return value + 1; }', module => module.worker, 'worker', 1],
    ['nested', `export function factory() {
      return function worker(...values) { "use sendable"; return values[0] + 1; };
    }`, module => module.factory(), 'worker', 0],
    ['anonymous', `export function factory() {
      return function() { "use sendable"; return 7; };
    }`, module => module.factory(), '', 0],
  ];
  for (const [form, source, select, name, length] of sendableFunctions) for (const level of [0, 1, 2]) {
    const label = `sendable-function-${form}-${level}`;
    const input = join(dir, `${label}.ts`);
    const binary = join(dir, `${label}.abc`);
    const output = join(dir, label);
    const options = ['--module', '--merge-abc', '--extension=ts', '--target-api-version=24',
      `--record-name=${label}`, `--opt-level=${level}`];
    writeFileSync(input, source);
    run(compiler, [...options, `--output=${binary}`, input]);
    const recover = (abc, directory) => {
      run(structure, [abc, directory, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(directory, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_language, 'arkts');
      assert.match(record.source, /\.ets$/);
      const recovered = readFileSync(join(directory, record.source), 'utf8');
      assert.match(recovered, /"use sendable";/);
      return {recovered, path: join(directory, record.source)};
    };
    const {recovered, path} = recover(binary, output);
    const recompiled = join(dir, `${label}-roundtrip.abc`);
    run(compiler, [...options, `--output=${recompiled}`, path]);
    // Recovering the recompiled function must still observe its Sendable flag.
    recover(recompiled, `${output}-roundtrip`);
    const js = join(dir, `${label}.mjs`);
    writeFileSync(js, recovered);
    const fn = select(await import(pathToFileURL(js)));
    assert.equal(fn.name, name);
    assert.equal(fn.length, length);
    assert.equal(await fn(6), 7);
  }
  for (const level of [0, 1, 2]) {
    const base = join(dir, 'gauge-' + level);
    const target = base + '.abc';
    writeFileSync(base + '.ts', `export class Gauge {
      reading: number = 0;
      constructor(start: number) { "use sendable"; this.reading = start; }
      read() { return this.reading; }
    }`);
    run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,
      '--record-name=gauge','--output='+target,base+'.ts']);
    const targetOut=base+'-out';
    run(structure,[target,targetOut,'--value-source','--language-source']);
    const r=JSON.parse(readFileSync(join(targetOut,'manifest.json'))).records.find(row=>row.source_language==='arkts');
    assert.equal(r.source_complete,true);assert.match(r.source,/\.ets$/);
    const meta=JSON.parse(readFileSync(join(targetOut,r.metadata)));
    const ets=base+'-round.ets',abc=base+'-round.abc';writeFileSync(ets,readFileSync(join(targetOut,r.source)));
    run(compiler,['--module','--merge-abc','--extension=ts','--opt-level='+level,'--record-name='+meta.descriptor.slice(1,-1),`--output=${abc}`,ets]);
    const before=JSON.parse(run(probe,[target,String(r.entity)])),after=JSON.parse(run(probe,[abc]));
    assert.deepEqual(after,before,'authored Gauge round-trip');
    const c=before[0].classes[0];assert.equal(before[0].shared,false);assert.equal(before[0].sendable_environments,0);assert.equal(c.kind,1);assert.equal(c.length,1);
    assert.equal(c.heritage,false);assert.equal(c.constructor_sendable_flag,false);
    assert.deepEqual(c.fields,[{name:'reading',mask:1,placement:0}]);assert.equal(c.instance_count,1);
    assert.equal(c.sendable_environments,0);assert.deepEqual(c.sets,['reading','reading']);
    assert.deepEqual(c.members,[{name:'read',kind:0,length:0,placement:0}]);
    assert.deepEqual(before[0].exports,[{slot:0,local:'Gauge',export:'Gauge'}]);
    if(metadataProbe) {
      const creator=meta.methods.find(m=>m.class_sites?.some(s=>s.form==='sendable'));
      const site=creator.class_sites.find(s=>s.form==='sendable');
      const location=JSON.parse(run(metadataProbe,[target,String(creator.entity),String(site.pc)]));
      const bytes=readFileSync(target),mask=location.field_types+10;
      // Pinned literal wire format: count:u32, STRING:u8+entity:u32,
      // INTEGER:u8+mask:u32. Mutate only the mask in a temporary ABC copy.
      assert.equal(bytes.readUInt32LE(mask),1);bytes.writeUInt32LE(256,mask);
      const ADLER_MOD=65521;let a=1,b=0;for(let i=12;i<bytes.length;++i){a=(a+bytes[i])%ADLER_MOD;b=(b+a)%ADLER_MOD;}
      bytes.writeUInt32LE(((b<<16)|a)>>>0,8);
      const broken=base+'-bad.abc',brokenOut=base+'-bad-out';writeFileSync(broken,bytes);
      run(structure,[broken,brokenOut,'--value-source','--language-source']);
      const previous=JSON.parse(readFileSync(join(targetOut,'manifest.json'))),changed=JSON.parse(readFileSync(join(brokenOut,'manifest.json')));
      const refusal=changed.records.find(row=>row.entity===r.entity);
      assert.equal(refusal.source_complete,false);assert.equal(refusal.source_sendable.kind,6);
      assert.equal(refusal.source_sendable.field,0);assert.equal(refusal.source_sendable.mask,256);
      assert.equal(refusal.source_sendable.pc,site.pc);assert.equal(refusal.source_sendable.working_pc,site.pc);
      assert(refusal.source_causes.some(c=>c.domain==='abcd::abc::SendableFieldError'&&c.value===2));
      for(const old of previous.records)if(old.source_complete && old.entity!==r.entity) {
        const now=changed.records.find(r=>r.entity===old.entity);assert.equal(now.source_complete,true);
        assert.equal(now.source,old.source);assert.deepEqual(readFileSync(join(brokenOut,now.source)),readFileSync(join(targetOut,old.source)));
      }
    }

  }
  console.log('production closed Sendable + exact kind/field/member/module/Set round-trip; Node ordinary-call differential + mutations; 200/201/400/800; GENERIC typed refusal');
}finally{rmSync(dir,{recursive:true,force:true});}
