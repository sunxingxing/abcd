// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, writeFileSync, rmSync} from 'node:fs';
import {join, dirname} from 'node:path';
import {tmpdir} from 'node:os';
import {pathToFileURL} from 'node:url';
const [structure, semantic, originalAbc] = process.argv.slice(2);
const dir=mkdtempSync(join(tmpdir(),'abcd-cell-parameter-defaults-'));
const run=(exe,args,status=0)=>{const p=spawnSync(exe,args,{encoding:'utf8',timeout:30000});assert.equal(p.status,status,p.stderr+'\n'+p.stdout);return p.stdout;};
const instructions=(file,method)=>run(semantic,[file,String(method),'--instructions']).trim().split('\n').map(JSON.parse).filter(x=>x.opcode!==undefined);
const compile='/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc';
function exported(file,out,flags) {
  run(structure,[file,out,'--workers','8','--value-source',...flags]);
  const records=JSON.parse(readFileSync(join(out,'manifest.json'))).records.filter(r=>r.source_status!==2);
  assert.equal(records.length,1);const r=records[0];assert.equal(r.source_status,0,JSON.stringify(r));
  const path=join(out,r.source);run(process.execPath,['--check',path]);
  return {path,source:readFileSync(path,'utf8'),meta:JSON.parse(readFileSync(join(out,r.metadata)))};
}
async function trace(path) {
  const mod=await import(pathToFileURL(path));const log=[];const a=mod.make(7,log);
  assert.equal(a.f.length,2);const first=a.f(1,2);assert.equal(first.get(),7);
  a.set(8);const second=a.f(1,2,undefined);assert.equal(second.get(),8);first.set(9);
  assert.equal(first.get(),9);assert.equal(second.get(),8);
  for(const value of [null,false,0])assert.equal(a.f(1,2,value).get(),value);
  const before=[];assert.throws(()=>mod.early(before,false),ReferenceError);assert.deepEqual(before,[]);
  assert.equal(mod.early(before,true)(),3);assert.deepEqual(before,['body']);
  return [log,before,first.get(),second.get()];
}
async function traceLocalInitializer(path) {
  const {make}=await import(pathToFileURL(path));
  assert.equal(make.length,1);
  const first=make(2), second=make(3,undefined);
  assert.deepEqual(first(4),[undefined,6,true]);
  assert.deepEqual(second(2),[undefined,5,true]);
  assert.deepEqual(first(5),[6,7,true]);
  for (const value of [false,null,0]) assert.deepEqual(make(1,value)(2),[undefined,3,value]);
}
async function traceHoistedInitializers(path) {
  const {create}=await import(pathToFileURL(path));
  const marker={};
  assert.equal(create.length,1);
  for (const args of [[],[undefined],[false],[null],[0],[marker],[true,undefined],[true,'value']]) {
    const [inspect,set]=create(12,...args)();
    assert.deepEqual(inspect(),[12,args[0]===undefined?false:args[0],args[1]===undefined?'fallback':args[1]]);
    set(marker);
    assert.equal(inspect()[1],marker);
    const [other]=create(15)();
    assert.notEqual(inspect,other);
    assert.deepEqual(other(),[15,false,'fallback']);
  }
}
async function checkClosureDefaults(file, capturesFormal) {
  const { make } = await import(pathToFileURL(file));
  assert.equal(make.length, capturesFormal ? 1 : 0);
  const updated = {};
  for (const args of [[], [undefined]]) {
    if (capturesFormal) {
      const first = {};
      const [read, setValue, setRead] = make(first, ...args);
      assert.equal(read(), first);
      setValue(updated);
      assert.equal(read(), updated);
      setRead(() => first);
      assert.equal(read(), first);
      assert.equal(make(updated)[0](), updated);
    } else {
      const [read, set] = make(...args);
      const [other] = make();
      assert.equal(read(), read);
      assert.equal(other(), other);
      assert.notEqual(read, other);
      set(updated);
      assert.equal(read(), updated);
      assert.equal(other(), other);
    }
  }
  if (capturesFormal) {
    const failure = new Error('provided callback');
    const [read, setValue] = make(updated, () => { throw failure; });
    setValue(null);
    assert.throws(read, caught => caught === failure);
  } else {
    for (const value of [false, null, 0, updated]) assert.equal(make(value)[0], value);
  }
}
async function checkOuterDefault(file) {
  const { bind } = await import(pathToFileURL(file));
  const value = {};
  const make = bind(value);
  assert.equal(make.length, 0);
  const [read, set] = make();
  assert.equal(read(), value);
  set(() => null);
  assert.equal(read(), null);
  assert.equal(make(undefined)[0](), value);
}
try {
  const fixture=dirname(originalAbc);const oracle=join(dir,'oracle.mjs');writeFileSync(oracle,readFileSync(join(fixture,'behavior.js')));
  const expected=await trace(oracle);
  for(const suffix of ['', '-O1']) for(const [mode,flags] of [['default',[]],['source',['--language-source']]]) {
    const label=mode+suffix;
    const abc=suffix ? join(fixture,'defaults-O1.abc') : originalAbc;
    const out=exported(abc,join(dir,label),flags);
    const f=out.meta.methods.find(m=>m.runtime_name==='f');assert.ok(f);
    const ins=instructions(abc,f.entity);
    assert.ok(ins.some(i=>i.opcode===0x3d&&i.operands[0].bits===0));
    assert.ok(ins.some(i=>i.opcode===0x3c&&i.operands[0].bits===1));
    assert.ok(ins.some(i=>i.opcode===0x09fe&&i.exception_edge.propagates_to_caller));
    const report=JSON.parse(run(semantic,[abc,String(f.entity),'--record-source',...flags]));
    assert.equal(report.source_complete,true);assert.equal(report.source,out.source);
    const mod=await import(pathToFileURL(out.path));const fn=mod.make(11);assert.equal(fn.length,2);
    assert.equal(fn(0,0)(),11);assert.equal(fn(0,0,undefined)(),11);assert.equal(fn(0,0,0)(),0);
    const behavior=exported(join(fixture,'behavior'+suffix+'.abc'),join(dir,label+'-behavior'),flags);
    assert.deepEqual(await trace(behavior.path),expected);
    const erasedGuard=behavior.source.replace(/(arg\d+) = (local\d+)/g,'$1 = undefined');
    assert.notEqual(erasedGuard,behavior.source);
    const erasedPath=join(dir,label+'-erased-guard.mjs');writeFileSync(erasedPath,erasedGuard);
    await assert.rejects(()=>trace(erasedPath));
    // Observable mutation oracles: early declaration destroys TDZ, and reading
    // the outer default unconditionally breaks the provided-argument path.
    const early=readFileSync(oracle,'utf8');
    for(const [name,text] of [['early',early.replace('let outer = 9;', '') .replace('export function early(log, provided) {','export function early(log, provided) { let outer = 9;')],
      ['provided',early.replace('let result = provided ?', 'outer; let result = provided ?')]]) {
      const file=join(dir,label+'-'+name+'.mjs');writeFileSync(file,text);await assert.rejects(()=>trace(file));
    }
    // Recompile actual engine output. Names/slots may differ; compare storage
    // roles and semantic commitments, never raw offsets or pool ordinals.
    const js=join(dir,label+'-roundtrip.js'),compiled=join(dir,label+'-roundtrip.abc');// Pinned es2abc predates string export names; only identifier-valued export
    // aliases are unquoted for this compiler boundary. Function text is exact.
    writeFileSync(js,out.source.replace(/ as "([A-Za-z_$][\w$]*)"/g,' as $1'));
    for (const level of [0, 1]) {
      run(compile,['--module','--merge-abc','--opt-level='+level,'--output='+compiled,js]);
      const roundDir=join(dir,label+'-roundtrip-'+level);run(structure,[compiled,roundDir]);
      const metadata=JSON.parse(readFileSync(join(roundDir,'manifest.json'))).records.map(r=>JSON.parse(readFileSync(join(roundDir,r.metadata))));
      const methods=metadata.find(r=>r.module!==null&&r.module!==undefined).methods;const parameter=methods.find(m=>m.abi?.parameter_slots===3);assert.ok(parameter);
      const ops=instructions(compiled,parameter.entity);
      assert.ok(ops.some(i=>i.opcode===0x3c&&i.operands[0].bits===1),'separate outer cell');
      assert.ok(ops.some(i=>i.opcode===0x3d&&i.operands[0].bits===0),'body cell initialization');
      assert.ok(ops.some(i=>i.opcode===0x09fe&&i.exception_edge.propagates_to_caller),'TDZ guard');
      const decision=ops.find(i=>i.opcode===0x4f),read=ops.find(i=>i.opcode===0x3c&&i.operands[0].bits===1);
      const guard=ops.find(i=>i.opcode===0x09fe),store=ops.find(i=>i.opcode===0x3d&&i.operands[0].bits===0);
      assert.ok(decision&&read&&guard&&store);
      const joinPc=decision.pc+decision.operands[0].bits;
      assert.ok(decision.pc<read.pc&&read.pc<guard.pc&&guard.pc<joinPc&&joinPc<=store.pc,'provided edge bypasses read/guard before body commit');
      const closures=methods.filter(m=>m.abi?.parameter_slots===0&&m.runtime_name!=='func_main_0');
      assert.ok(closures.some(m=>instructions(compiled,m.entity).some(i=>i.opcode===0x3c&&i.operands[0].bits===0&&i.operands[1].bits===store.operands[1].bits)),'closure targets body cell');
      const creations=methods.flatMap(m=>instructions(compiled,m.entity)).filter(i=>i.opcode===0x33&&i.operands.some(o=>o.method_entity===parameter.entity));
      assert.equal(creations.length,1);assert.equal(creations[0].operands.at(-1).bits,2,'recompiled native length');
    }
  }
  const localSource=`export function make(increment, byDefault = true) {
    var current;
    return value => {
      let previous = current;
      current = value + increment;
      return [previous, current, byDefault];
    };
  }`;
  const localInput=join(dir,'local-initializer.js');
  const localOracle=join(dir,'local-initializer.mjs');
  writeFileSync(localInput,localSource);
  writeFileSync(localOracle,localSource);
  await traceLocalInitializer(localOracle);
  for (const optimization of [0,1,2]) {
    const compiled=join(dir,`local-initializer-o${optimization}.abc`);
    run(compile,['--module','--merge-abc','--target-api-version=18',`--opt-level=${optimization}`,'--output='+compiled,localInput]);
    const output=exported(compiled,join(dir,`local-initializer-o${optimization}`),[]);
    await traceLocalInitializer(output.path);
  }
  const hoistedSource=`export function create(first, active = false, label = "fallback") {
    function inspect() { return [first, active, label]; }
    function set(value) { active = value; }
    return () => [inspect, set];
  }`;
  const hoistedInput=join(dir,'hoisted.mjs');
  writeFileSync(hoistedInput,hoistedSource);
  await traceHoistedInitializers(hoistedInput);
  for (const optimization of [0,1,2]) {
    const compiled=join(dir,`hoisted-o${optimization}.abc`);
    run(compile,['--module','--merge-abc','--extension=js','--target-api-version=18',
      `--opt-level=${optimization}`,'--output='+compiled,hoistedInput]);
    const output=exported(compiled,join(dir,`hoisted-o${optimization}`),[]);
    await traceHoistedInitializers(output.path);
  }
  // The frontend lowers truth conversion to a decision and a value merge.
  // The closure must see the initialized formal and retain later mutations.
  let foldedCases = 0;
  for (const [name, fallback, expected, hoisted] of [
    ['plain-true', '!0', true, false],
    ['hoisted-true', '!0', true, true],
    ['hoisted-false', '!1', false, true],
    ['selected-value', '(!0 ? 37 : 2)', 37, true],
  ]) {
    const source = `export function create(first, active = ${fallback}) {
      ${hoisted ? 'function inspect() { return [first, active]; } function set(v) { active = v; }' : ''}
      return ${hoisted ? '() => [inspect, set]' : '() => [first, active]'};
    }`;
    const input = join(dir, name + '.js');
    writeFileSync(input, source);
    for (const optimization of [0, 1, 2]) {
      const output = join(dir, `${name}-o${optimization}`);
      const compiled = output + '.abc';
      run(compile, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${optimization}`, '--output=' + compiled, input]);
      const result = exported(compiled, output, []);
      const { create } = await import(pathToFileURL(result.path));
      assert.equal(create.length, 1);
      const marker = {};
      for (const args of [[], [undefined], [null], [false], [0], [marker]]) {
        const instance = create('owner', ...args);
        const value = args[0] === undefined ? expected : args[0];
        if (hoisted) {
          const [inspect, update] = instance();
          assert.deepEqual(inspect(), ['owner', value]);
          update(marker);
          assert.deepEqual(inspect(), ['owner', marker]);
          assert.deepEqual(create('other')()[0](), ['other', expected]);
        } else {
          assert.deepEqual(instance(), ['owner', value]);
        }
        ++foldedCases;
      }
    }
  }
  for (const [name, source, check] of [
    ['closure-self', `export function make(read = () => read) {
      return [read, next => { read = next; }];
    }`, file => checkClosureDefaults(file, false)],
    ['closure-formal', `export function make(value, read = () => value) {
      return [() => read(), next => { value = next; }, next => { read = next; }];
    }`, file => checkClosureDefaults(file, true)],
    ['closure-outer', `export function bind(value) {
      return function make(read = () => value) {
        return [() => read(), next => { read = next; }];
      };
    }`, checkOuterDefault],
  ]) {
    const input = join(dir, name + '.mjs');
    writeFileSync(input, source);
    await check(input);
    for (const optimization of [0, 1, 2]) {
      const output = join(dir, `${name}-o${optimization}`);
      const compiled = output + '.abc';
      run(compile, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${optimization}`, '--output=' + compiled, input]);
      const result = exported(compiled, output, []);
      await check(result.path);
    }
  }

  const sparseSignatureTrace = async path => {
    const {make} = await import(pathToFileURL(path));
    assert.equal(make.length, 1);
    const result = [];
    for (const args of [[], [undefined], [undefined, false], [() => 'provided', true],
      [() => 'provided', null, 'label'], [null, true]]) {
      const trace = [];
      try {
        const deferred = make(trace, ...args);
        const before = [...trace];
        result.push({before, result: deferred(), trace});
      } catch (error) {
        result.push({error: error.constructor.name, trace});
      }
    }
    return result;
  };
  for (const [name, tail, body] of [
    ['required-after-default', 'enabled',
      'const state = enabled ? 1 : 0; return () => [tag, callback(), enabled, state];'],
    ['required-between-defaults', "enabled, label = 'tail'",
      'const state = enabled ? 1 : 0; return () => [tag, callback(), enabled, label, state];'],
    ['required-undefined-value', 'enabled',
      'const missing = enabled === undefined; return () => [tag, callback(), enabled, missing];'],
    ['required-undefined-branch', 'enabled',
      "if (enabled === undefined) tag.push('missing'); return () => [tag, callback(), enabled];"],
    ['required-overwritten-before-read', 'enabled',
      'enabled = false; return () => [tag, callback(), enabled];'],
  ]) {
    const text = `export function make(tag, callback = () => 'fallback', ${tail}) { ${body} }`;
    const input = join(dir, name + '.mjs');
    writeFileSync(input, text);
    const expected = await sparseSignatureTrace(input);
    for (const optimization of [0, 1, 2]) {
      const out = join(dir, `${name}-o${optimization}`);
      const compiled = out + '.abc';
      run(compile, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${optimization}`, '--output=' + compiled, input]);
      const recovered = exported(compiled, out, []);
      assert.deepEqual(await sparseSignatureTrace(recovered.path), expected, `${name}/O${optimization}`);
    }
  }

  console.log('cell_parameter_defaults_cli_test: both contracts, Node behavior, TDZ mutations, engine-output recompile/ABI/cell/guard round-trip');
  console.log(`${foldedCases} folded default behavior comparisons`);
} finally {rmSync(dir,{recursive:true,force:true});}
