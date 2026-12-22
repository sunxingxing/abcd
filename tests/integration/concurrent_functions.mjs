// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, writeFileSync, rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
const [structure,probe,fixture,compiler]=process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-concurrent-functions-'));
const run=(exe,args,status=0)=>{const r=spawnSync(exe,args,{encoding:'utf8',timeout:180000,maxBuffer:64*1024*1024});assert.ifError(r.error);assert.equal(r.status,status,r.stdout+'\n'+r.stderr);return r.stdout;};
const inspect=input=>JSON.parse(run(probe,[input]));

function classRequests(record) {
  return record.functions.map(fn => ({
    owner: fn.name === 'f' ? 'outer' : 'nested',
    requests: [...new Set(fn.requests)].sort(),
    kind: fn.kind,
    present: fn.annotation_present,
  })).sort((a, b) => a.owner.localeCompare(b.owner));
}

function replaceRequest(path, element, replacement, output) {
  const data = readFileSync(path);
  // AnnotationDataAccessor holds (u16 class, u16 count, (u32 name, u32 value)[]).
  const offset = element.annotation + 4 + (element.ordinal * 8) + 4;
  assert.equal(data.readUInt32LE(offset), element.index);
  data.writeUInt32LE(replacement, offset);
  writeCheckedAbc(data, output);
}

function removeRequestAnnotation(path, output) {
  const data = readFileSync(path);
  const type = Buffer.from('L_ESConcurrentModuleRequestsAnnotation;');
  const at = data.indexOf(type);
  assert.ok(at >= 0);
  // Rename only the annotation type, preserving the string length.
  data[at + 3] = 'X'.charCodeAt(0);
  writeCheckedAbc(data, output);
}

function writeCheckedAbc(data, output) {
  let a = 1, b = 0;
  for (const byte of data.subarray(12)) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  data.writeUInt32LE(b * 65536 + a, 8);
  writeFileSync(output, data);
}

function capturedParameterCases() {
  const compile = (file, abc, extension, level) => [
    `--extension=${extension}`, '--module', '--merge-abc', '--target-api-version=24',
    `--opt-level=${level}`, `--output=${abc}`, file,
  ];
  const harness = join(dir, 'concurrent-parameter-harness.mjs');
  writeFileSync(harness, `
    const {make} = await import(process.argv[2]);
    const a = make(11), b = make(21);
    const output = [a.length, a(1), b(1), a(1, undefined), a(1, null), b(1, 17)];
    console.log(JSON.stringify(output));
  `);
  const original = join(dir, 'concurrent-parameter-original.mjs');
  const source = 'export function make(seed) { ' +
    'function work(first, value = seed) { "use concurrent"; return first + value; } return work; }';
  writeFileSync(original, source);
  const expected = run(process.execPath, [harness, original]);
  assert.deepEqual(JSON.parse(expected), [1, 12, 22, 12, 1, 18]);
  const method = file => {
    const row = JSON.parse(run(probe, [file, '--metadata-only'])).find(record => record.functions.length === 1);
    const {kind, annotation_present, requests, notifications} = row.functions[0];
    assert.equal(kind, 7);
    assert.equal(annotation_present, true);
    assert.ok(notifications > 0);
    return {kind, annotation_present, requests};
  };
  for (const extension of ['js', 'ts']) for (const level of [0, 1, 2]) {
    const base = join(dir, `concurrent-parameter-${extension}-O${level}`);
    const input = base + '.' + extension;
    const bytecode = base + '.abc';
    writeFileSync(input, source);
    run(compiler, compile(input, bytecode, extension, level));
    run(structure, [bytecode, base, '--workers', '8', '--debug-artifacts']);
    const record = JSON.parse(readFileSync(join(base, 'manifest.json'))).records.find(row => row.source_status !== 2);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    const emitted = base + '-emitted.mjs';
    const generated = readFileSync(join(base, record.source));
    writeFileSync(emitted, generated);
    assert.equal(run(process.execPath, [harness, emitted]), expected);
    const sdkSource = base + '-emitted.' + extension;
    const recompiled = base + '-emitted.abc';
    writeFileSync(sdkSource, generated);
    run(compiler, compile(sdkSource, recompiled, extension, level));
    assert.deepEqual(method(recompiled), method(bytecode));

    // The same outer binding is invalid in the concurrent body.
    writeFileSync(input, source.replace('value = seed', 'value = 0').replace('first + value', 'first + value + seed'));
    const rejected = spawnSync(compiler, compile(input, base + '-rejected.abc', extension, level), {encoding: 'utf8'});
    assert.ifError(rejected.error);
    assert.notEqual(rejected.status, 0);
    assert.match(rejected.stderr + rejected.stdout, /Concurrent function should only use import variable or local variable/);
  }
}

function erasedRequestCases() {
  const cases = [
    {name: 'han', alias: 'bound', imported: 'import { \u540e\u7aef\u9519\u8bef as bound } from "./request.js";',
     body: 'return value; bound;'},
    {name: 'named', alias: 'bound', imported: 'import { dependency as bound } from "./request.js";',
     body: 'return value; bound;'},
    {name: 'default', alias: 'bound', imported: 'import bound from "./request.js";',
     body: 'if (false) { void bound; } return value;'},
    {name: 'awaitDefault', alias: 'bound', imported: 'import bound from "./request.js";',
     body: 'return await value; bound;', async: true},
    {name: 'alternate', alias: 'available',
     imported: 'import { dependency as arg0, dependency as available } from "./request.js";',
     body: 'return value; arg0;'},
    {name: 'shadowed', imported: 'import { dependency as arg0 } from "./request.js";',
     body: 'return value; arg0;'},
    {name: 'lazyDefault', alias: 'bound', lazy: true, async: true,
     imported: 'import lazy bound from "./request.js";', body: 'return await value; bound;'},
    {name: 'lazyNamed', alias: 'bound', lazy: true,
     imported: 'import lazy { dependency as bound } from "./request.js";', body: 'return value; bound;'},
    {name: 'lazyShadowed', lazy: true, imported: 'import lazy { dependency as arg0 } from "./request.js";',
     body: 'return value; arg0;'},
  ];
  writeFileSync(join(dir, 'request.js'), 'export const dependency = 6; export { dependency as \u540e\u7aef\u9519\u8bef }; export default dependency;');
  writeFileSync(join(dir, 'request-only.js'), '');
  writeFileSync(join(dir, 'request-namespace.js'), '');
  const harness = join(dir, 'request-harness.mjs');
  writeFileSync(harness, 'const {f}=await import(process.argv[2]); console.log(await f(11));');
  const metadata = abc => inspect(abc).find(row => row.functions.length);
  const print = (abc, out) => {
    run(structure, [abc, out, '--workers', '8', '--debug-artifacts']);
    return JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(row => row.source_status !== 2);
  };
  const requestFailure = (row, method, request) => {
    assert.equal(row.source_status, 3, JSON.stringify(row));
    const failure = row.source_concurrent;
    assert.equal(failure?.kind, 9, JSON.stringify(row));
    assert.equal(failure.method, method);
    assert.equal(failure.request, request);
  };
  {
    const base = join(dir, 'absent-request-annotation');
    const compile = (file, abc) => run(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=24', '--record-name=missing', '--output=' + abc, file]);
    writeFileSync(base + '.js', 'import {a} from "./one.js"; import {b} from "./two.js";' +
      'export function f(x) { "use concurrent"; return a(x); }');
    compile(base + '.js', base + '.abc');
    removeRequestAnnotation(base + '.abc', base + '-all.abc');
    const before = metadata(base + '-all.abc');
    assert.equal(before.functions[0].annotation_present, false);
    assert.equal(before.requests.length, 2);
    const row = print(base + '-all.abc', base);
    assert.equal(row.source_status, 0, JSON.stringify(row));
    copyFileSync(join(base, row.source), base + '-roundtrip.js');
    compile(base + '-roundtrip.js', base + '-roundtrip.abc');
    const after = metadata(base + '-roundtrip.abc');
    assert.deepEqual(after.requests, before.requests);
    assert.deepEqual([...new Set(after.functions[0].requests)].sort(), [...before.requests].sort());
  }
  // The binder crosses the concurrent scope only for body references.
  // Recompile to catch an initializer accidentally moved into the body.
  writeFileSync(join(dir, 'param.mjs'), 'export const settings = {limit: 7};');
  writeFileSync(join(dir, 'body.mjs'), 'export const read = x => x;');
  for (const [name, params, result] of [
    ['single', 'x = settings.limit', 'read(x)'],
    ['prefix', 'offset = 1, x = settings.limit', 'read(offset + x)'],
    ['shared', 'x = settings.limit', 'read(x + settings.limit)'],
  ]) for (const api of [18, 24]) {
    const out = join(dir, name + '-scope-' + api);
    const compile = (file, abc) => run(compiler, ['--module', '--merge-abc', '--debug-info',
      '--extension=js', '--target-api-version=' + api, '--record-name=' + name, '--output=' + abc, file]);
    const input = out + '.mjs';
    writeFileSync(input, `import {settings} from "./param.mjs"; import {read} from "./body.mjs";
      export function f(${params}) { "use concurrent"; return ${result}; }`);
    compile(input, out + '.abc');
    const before = metadata(out + '.abc').functions[0];
    assert.deepEqual([...before.requests].sort(), name === 'shared' ? ['./body.mjs', './param.mjs'] : ['./body.mjs']);
    const row = print(out + '.abc', out);
    assert.equal(row.source_status, 0, JSON.stringify(row));
    const emitted = out + '-emitted.mjs';
    copyFileSync(join(out, row.source), emitted);
    compile(emitted, out + '-emitted.abc');
    const after = metadata(out + '-emitted.abc').functions[0];
    assert.deepEqual(after.requests, before.requests);
    assert.equal(after.kind, before.kind);
    const execute = file => run(process.execPath, ['--input-type=module', '-e',
      'const {f}=await import(process.argv[1]); console.log(f.length, f(), f(2), f(2,3));', file]);
    assert.equal(execute(emitted), execute(input));
  }
  for (const variant of cases) for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const out = join(dir, `erased-${variant.name}-${api}-${level}`);
    const extension = variant.lazy ? 'ts' : 'js';
    const compile = (input, abc) => run(compiler, [`--extension=${extension}`, '--module', '--merge-abc',
      `--target-api-version=${api}`, `--opt-level=${level}`, `--record-name=${variant.name}`,
      `--output=${abc}`, input]);
    const input = out + `-input.${extension}`;
    writeFileSync(input, variant.imported +
      'import "./request-only.js"; import * as ns from "./request-namespace.js";\n' +
      `export ${variant.async ? 'async ' : ''}function f(value) { "use concurrent"; ${variant.body} }\n`);
    const abc = out + '.abc';
    compile(input, abc);
    const before = metadata(abc);
    const method = before.functions[0];
    assert.deepEqual(method.requests, ['./request.js']);
    assert.equal(before.request_phases[method.request_elements[0].index], variant.lazy ? 1 : 0);
    assert.equal(method.completion_verified, true);
    const row = print(abc, out);
    if (!variant.alias) {
      requestFailure(row, method.method, method.request_elements[0].index);
      continue;
    }
    assert.equal(row.source_status, 0, JSON.stringify(row));
    const source = readFileSync(join(out, row.source), 'utf8');
    const witness = `if (false) { void ${variant.alias}; }\n`;
    assert.ok(source.includes(witness), source);
    const emitted = out + `-emitted.${extension}`;
    const compiled = out + '-emitted.abc';
    writeFileSync(emitted, source);
    compile(emitted, compiled);
    const after = metadata(compiled);
    for (const key of ['requests', 'request_phases', 'imports', 'namespace_imports', 'exports'])
      assert.deepEqual(after[key], before[key], key);
    const facts = fn => ({kind: fn.kind, present: fn.annotation_present, requests: fn.requests,
      async: fn.async_protocol, completion: fn.completion_verified});
    assert.deepEqual(facts(after.functions[0]), facts(method));
    if (variant.lazy) {
      // Node has no lazy import syntax. The compilation oracle above
      // checks the loading phase; this derivative checks the function body.
      const adapt = file => {
        const checked = file + '.mjs';
        writeFileSync(checked, readFileSync(file, 'utf8').replace(/^import lazy /gm, 'import '));
        return checked;
      };
      assert.equal(run(process.execPath, [harness, adapt(emitted)]), run(process.execPath, [harness, adapt(input)]));
    } else {
      assert.equal(run(process.execPath, [harness, emitted]), run(process.execPath, [harness, input]));
    }
    if (variant.name !== 'named' || api !== 24 || level !== 2) continue;
    // Absence includes the side-effect-only request. Without a binding
    // there is no sound annotation witness for this request.
    removeRequestAnnotation(abc, out + '-absent.abc');
    const absent = print(out + '-absent.abc', out + '-absent');
    assert.equal(absent.source_status, 3, JSON.stringify(absent));
    assert.equal(absent.source_concurrent?.kind, 9);
    writeFileSync(emitted, source.replace(witness, ''));
    compile(emitted, compiled);
    assert.deepEqual(metadata(compiled).functions[0].requests, []);
    for (const unusable of ['./request-only.js', './request-namespace.js']) {
      const request = before.requests.indexOf(unusable);
      assert.ok(request >= 0);
      const mutated = out + '-changed.abc';
      replaceRequest(abc, method.request_elements[0], request, mutated);
      requestFailure(print(mutated, out + '-changed-' + request), method.method, request);
    }
  }
}

function classCases() {
  const cases = {
    construction: [' extends Base',
      'constructor(log) { super(log); ctor(log); } get value() { return getter(); }',
      'return new Local(log).value;', ['./base.js', './ctor.js', './class-keys.js']],
    nested: [' extends Base',
      'method(log) { class Child { get value() { return getter(); } } return new Child().value + methodValue(log); }',
      'return new Local(log).method(log);', ['./base.js', './class-keys.js', './method.js']],
    override: [' extends Base',
      'method(log) { function nestedConcurrent() { "use concurrent"; return inner(); } return nestedConcurrent() + methodValue(log); }',
      'return new Local(log).method(log);', ['./base.js', './method.js']],
    computed: ['', 'get [chooseKey()]() { return getter(); }',
      'return new Local().chosen;', ['./class-keys.js']],
    staticBlock: [' extends Base', 'static { staticRead(); } method(log) { return methodValue(log); }',
      'return new Local(log).method(log);', ['./base.js', './method.js', './static.js']],
    empty: ['', 'method(log) { log.push("ordinary"); return 17; }',
      'return new Local().method(log);', []],
  };
  const dependencies = {
    'base.js': 'export class Base { constructor(log) { log.push("construct base"); } }',
    'ctor.js': 'export function ctor(log) { log.push("construct local"); }',
    'method.js': 'export function methodValue(log) { log.push("method"); return 7; }',
    'static.js': 'export function staticRead() { globalThis.classTrace.push("static"); }',
    'class-keys.js': 'export function getter() { globalThis.classTrace.push("getter"); return 11; }' +
      'export function chooseKey() { globalThis.classTrace.push("key"); return "chosen"; }',
    'inner.js': 'export function inner() { globalThis.classTrace.push("nested concurrent"); return 5; }',
  };
  for (const [file, content] of Object.entries(dependencies)) writeFileSync(join(dir, file), content);
  const imports = `import { Base } from './base.js';
import { ctor } from './ctor.js';
import { methodValue } from './method.js';
import { staticRead } from './static.js';
import { getter, chooseKey } from './class-keys.js';
import { inner } from './inner.js';`;
  const harness = join(dir, 'class-harness.mjs');
  writeFileSync(harness, `const {f} = await import(process.argv[2]);
    const log = globalThis.classTrace = []; console.log(JSON.stringify([f(log), log]));`);
  const compile = (input, abc, api, level, name) => run(compiler,
    ['--extension=js', '--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`,
      `--record-name=${name}`, `--output=${abc}`, input]);
  const print = (abc, out) => {
    run(structure, [abc, out, '--value-source', '--language-source', '--debug-artifacts']);
    return JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(row => row.source_status !== 2);
  };
  let verified = 0;
  for (const [name, [heritage, body, tail, expected]] of Object.entries(cases)) {
    const input = join(dir, name + '-original.js');
    writeFileSync(input, `${imports}
export function f(log) {
  "use concurrent";
  class Local${heritage} { ${body} }
  ${tail}
}
`);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const out = join(dir, name + '-' + api + '-' + level);
      const abc = out + '.abc';
      compile(input, abc, api, level, name);
      const record = print(abc, out);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      const before = inspect(abc).find(row => row.functions.length);
      const emitted = out + '.js';
      writeFileSync(emitted, readFileSync(join(out, record.source)));
      compile(emitted, out + '-recompiled.abc', api, level, name);
      const after = inspect(out + '-recompiled.abc').find(row => row.functions.length);
      const expectedRequests = [{owner: 'outer', requests: [...expected].sort(), kind: 7, present: true}];
      if (name === 'override') expectedRequests.unshift({owner: 'nested', requests: ['./inner.js'], kind: 7, present: true});
      assert.deepEqual(classRequests(before), expectedRequests);
      assert.deepEqual(classRequests(after), expectedRequests);
      assert.equal(run(process.execPath, [harness, emitted]), run(process.execPath, [harness, input]));
      ++verified;
      if (name !== 'construction' || api !== 18 || level !== 2) continue;
      // The constructor is the only code referencing ctor.js. Keep the valid
      // import and typed class body, but replace its existing request entry.
      const method = before.functions.find(fn => fn.name === 'f');
      const missing = before.requests.indexOf('./ctor.js');
      const replacement = before.requests.indexOf('./inner.js');
      const elements = method.request_elements.filter(element => element.index === missing);
      assert.equal(elements.length, 1);
      assert(replacement >= 0);
      replaceRequest(abc, elements[0], replacement, out + '-changed.abc');
      const changed = print(out + '-changed.abc', out + '-changed');
      assert.equal(changed.source_status, 3);
      const failure = changed.source_concurrent ?? changed.source_failure?.concurrent;
      assert.equal(failure.kind, 9);
      assert.equal(failure.method, method.method);
      assert.equal(failure.request, missing);
    }
  }
  console.log(verified + ' concurrent local-class request and behavior round trips');
}

try {
 const out=join(dir,'output');run(structure,[join(fixture,'functions.abc'),out,'--value-source','--language-source','--debug-artifacts']);
 const manifest=JSON.parse(readFileSync(join(out,'manifest.json')));
 const record=manifest.records.find(r=>r.source_status===0);assert.ok(record);
 const source=readFileSync(join(out,record.source),'utf8');assert.equal((source.match(/"use concurrent";/g)||[]).length,6);
 const before=inspect(join(fixture,'functions.abc')).find(r=>r.record==='Lconcurrent_functions;');
 assert.equal(before.functions.length,6);assert.ok(before.functions.some(f=>f.handlers>0));
 for(const f of before.functions) {assert.equal(f.kind,7);assert.equal(f.sendable,false);assert.equal(f.annotation_present,true);assert.ok(f.notifications>=1);}
 const compiledSource=join(dir,'recompiled.js');writeFileSync(compiledSource,source);
 for (const level of [0, 1]) {
   const recompiled=join(dir,'recompiled.abc');run(compiler,['--module','--merge-abc','--opt-level='+level,'--record-name=concurrent_functions','--source-file=functions.js',`--output=${recompiled}`,compiledSource]);
   const after=inspect(recompiled).find(r=>r.record===before.record);assert.ok(after);
   for(const key of ['requests','request_phases','imports','namespace_imports','exports','indirect_exports','star_exports'])assert.deepEqual(after[key],before[key],key);
   const erased=join(dir,'erased.js'),erasedAbc=join(dir,'erased.abc');writeFileSync(erased,source.replaceAll('"use concurrent";',''));
   run(compiler,['--module','--merge-abc','--opt-level='+level,'--record-name=concurrent_functions',`--output=${erasedAbc}`,erased]);
   assert.equal(inspect(erasedAbc).find(r=>r.record===before.record).functions.length,0,'directive erasure mutation must change method kinds');
   const canonical=f=>({name:f.name,kind:f.kind,sendable:f.sendable,annotation_present:f.annotation_present,requests:f.requests});
   assert.deepEqual(after.functions.map(canonical).sort((a,b)=>a.name.localeCompare(b.name)),before.functions.map(canonical).sort((a,b)=>a.name.localeCompare(b.name)));
   // Independently import each recompiled method's original phase graph and
   // re-derive notification identity/order/completion. Do not require unrelated
   // root set-name stores to become decompilable on a second generation.
   assert.ok(before.functions.every(f=>f.completion_verified));
   assert.ok(after.functions.every(f=>f.completion_verified));
 }
 writeFileSync(join(dir,'package.json'),'{"type":"module"}');copyFileSync(join(fixture,'dependency.js'),join(dir,'dependency.js'));copyFileSync(join(fixture,'extra.js'),join(dir,'extra.js')); 
 const original=join(dir,'original.mjs'),recovered=join(dir,'recovered.mjs');copyFileSync(join(fixture,'functions.js'),original);writeFileSync(recovered,source);
 const harness=`const m=await import(process.argv[2]);const trace=[];const result=[];result.push(m.explicit(3));result.push(m.implicit(trace));try{m.failed(trace)}catch(e){trace.push(e.constructor.name)};result.push(m.handled(false,trace));result.push(m.handled(true,trace));result.push(m.imported(8));result.push(m.forwarded(2));result.push(m.imported(13));console.log(JSON.stringify({result,trace}));`;
 const h=join(dir,'harness.mjs');writeFileSync(h,harness);
 const expected=run(process.execPath,[h,original]);assert.equal(run(process.execPath,[h,recovered]),expected);
 // This detects a wrong result/erased completion; directive erasure is checked
 // by recompilation metadata above because ordinary Node calls cannot see it.
 const mutated=join(dir,'mutated.mjs');writeFileSync(mutated,source.replace('return arg0 + 1','return arg0 + 2'));assert.notEqual(run(process.execPath,[h,mutated]),expected);
 run(process.execPath,['--check',recovered]);
 const unicode=join(dir,'unicode');run(structure,[join(fixture,'unicode.abc'),unicode,'--value-source','--language-source','--debug-artifacts']);
 const unicodeRecord=JSON.parse(readFileSync(join(unicode,'manifest.json'))).records.find(r=>r.source_status!==2);
 assert.equal(unicodeRecord.source_status, 0, JSON.stringify(unicodeRecord.source_failure));
 const unicodeSource = readFileSync(join(unicode, unicodeRecord.source), 'utf8');
 assert.match(unicodeSource, /"use concurrent";/);
 const unicodeInput = inspect(join(fixture, 'unicode.abc')).find(r => r.functions.length);
 const unicodeJs = join(dir, 'unicode.js'), unicodeAbc = join(dir, 'unicode.abc');
 writeFileSync(unicodeJs, unicodeSource);
 run(compiler, ['--module', '--merge-abc', '--record-name=unicode', '--output=' + unicodeAbc, unicodeJs]);
 const unicodeResult = inspect(unicodeAbc).find(r => r.functions.length);
 for (const key of ['requests', 'request_phases', 'imports', 'exports'])
   assert.deepEqual(unicodeResult[key], unicodeInput[key], key);
 assert.deepEqual(classRequests(unicodeResult), classRequests(unicodeInput));
 assert.ok(unicodeResult.functions.every(f => f.completion_verified));
 classCases();
 erasedRequestCases();
 capturedParameterCases();
 console.log('6 concurrent functions: emitted directive; kind/sendable/ordered requests/module table round trip; completion proof on recompilation; normal/phased Node values/types/traces; result mutation detected. Taskpool/cross-thread not executed.');
} finally {rmSync(dir,{recursive:true,force:true});}
