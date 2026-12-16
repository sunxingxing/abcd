// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, disassembler, paired] = process.argv.slice(2);
const scratch = mkdtempSync(join(tmpdir(), 'abcd-carried-arkts-'));
const nativeError = ReferenceError;
const hole = Symbol('hole');

function expected(items, renderer, observe) {
  // This SDK's bytecode carries the previous result into the next lexical
  // environment. An actual undefined is a value and must survive that copy.
  let pending = hole;
  for (const item of items) {
    let result = pending;
    const tag = observe('tag', item);
    renderer.setOnFinish(() => {
      if (result === hole) throw new nativeError("'result'");
      return observe('finish', item, result, tag);
    });
    result = renderer.load(item);
    observe('iteration', item, result);
    pending = result;
  }
}

function trace(collect, reenter, count, rejected, name) {
  const events = [], callbacks = [];
  const marker = Symbol('original error');
  const observe = (...args) => { events.push(args); return args[1]; };
  const invoke = (when, callback) => {
    try { callback(); }
    catch (error) { events.push([when, error instanceof nativeError, error.message.includes(`'${name}'`)]); }
  };
  const renderer = {
    setOnFinish(callback) {
      callbacks.push(callback);
      if (reenter) invoke('reenter', callback);
    },
    load(item) {
      events.push(['load', item]);
      if (item === rejected) throw marker;
      return item % 2 ? item : undefined;
    },
  };
  try { collect(Array.from({length: count}, (_, i) => i), renderer, observe); }
  catch (error) { events.push(['collect threw', error === marker]); }
  for (const callback of callbacks) invoke('delayed', callback);
  return events;
}

function compile(input, abc, level, api = 18) {
  execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', `--target-api-version=${api}`,
    `--opt-level=${level}`, `--output=${abc}`, input]);
}

function branchTrace(collect, pattern, fault) {
  const events = [], callbacks = [];
  const original = new Error('callback failure');
  let current;
  function step(name) {
    events.push([name, current]);
    if (fault === name && current === 1) throw original;
  }
  const renderer = {
    skip(item) { current = item; step('skip'); return (pattern & (1 << item)) !== 0; },
    load(item) { step('load'); return item % 2 ? undefined : item + 10; },
    keep(read) { step('keep'); callbacks.push(read); read(); },
  };
  const observe = (...args) => events.push(['observe', args]);
  try { collect([0, 1, 2, 3], renderer, observe); }
  catch (error) { assert.equal(error, original); events.push(['throw']); }
  for (const read of callbacks.reverse()) read();
  return events;
}

async function checkConditionalSnapshot() {
  // One arm reaches the replacement without writing the second slot. The
  // other arm captures its value, which may be undefined, in that generation.
  const source = `export function collect(items, renderer, observe) {
    for (let i = 0; i < items.length; ++i) {
      const item = items[i];
      if (renderer.skip(item)) renderer.keep(() => observe(items[i]));
      else {
        let value = renderer.load(item);
        renderer.keep(() => observe(value, i));
      }
    }
  }`;
  const {collect: original} = await import('data:text/javascript,' + encodeURIComponent(source));
  const input = join(scratch, 'conditional-snapshot.ts');
  writeFileSync(input, source);
  let comparisons = 0;
  for (const api of [12, 18]) for (const level of [0, 1, 2]) {
    const output = join(scratch, `conditional-snapshot-${api}-O${level}`);
    const abc = `${output}.abc`;
    compile(input, abc, level, api);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
    const {collect} = await import(pathToFileURL(join(output, record.source)));
    for (const pattern of [0, 1, 5, 10, 15]) for (const fault of [null, 'skip', 'load', 'keep']) {
      assert.deepEqual(branchTrace(collect, pattern, fault), branchTrace(original, pattern, fault));
      ++comparisons;
    }
  }
  return comparisons;
}

try {
  const snapshots = await checkConditionalSnapshot();
  writeFileSync(join(scratch, 'dependency.mjs'), 'export const token = 21;');
  let cases = 0;
  for (const name of ['result', 'tdzRead', '$tdzRead']) {
    const stem = name === 'result' ? 'ordinary' : `collision-${name}`;
    const input = join(scratch, `${stem}.ts`);
    writeFileSync(input, "import lazy { token } from './dependency.mjs';\n" +
      'export function checkImport() { return token; }\n' +
      readFileSync(paired, 'utf8').replace(/\bresult\b/g, name));
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `${stem}-O${level}`);
      const abc = output + '.abc';
      compile(input, abc, level);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_language, 'arkts');
      const emitted = join(output, record.source);
      const text = readFileSync(emitted, 'utf8');
      assert.match(text, /import lazy \{/);
      const rebuilt = output + '-rebuilt.abc';
      compile(emitted, rebuilt, level);
      const assembly = output + '.pa';
      execFileSync(disassembler, [rebuilt, assembly]);
      assert.ok(readFileSync(assembly, 'utf8').includes(`throw.undefinedifholewithname "${name}"`));
      // Node uses an eager import substitute. Actual lazy loading is checked
      // through recompilation of the unchanged ETS and the module record.
      const adapted = output + '.mjs';
      writeFileSync(adapted, text.replace('import lazy ', 'import '));
      const {collect, checkImport} = await import(pathToFileURL(adapted));
      assert.equal(checkImport(), 21);
      globalThis.ReferenceError = () => assert.fail('Global constructor lookup');
      for (const reenter of [false, true]) for (const count of [0, 1, 2, 4]) {
        for (const rejected of [-1, 0, 1, 3]) {
          const expectedTrace = trace(expected, reenter, count, rejected, 'result');
          assert.deepEqual(trace(collect, reenter, count, rejected, name), expectedTrace,
            `${stem} O${level} reenter=${reenter} count=${count} rejected=${rejected}`);
          cases++;
        }
      }
      globalThis.ReferenceError = nativeError;
    }
  }
  console.log(`${cases} ArkTS carried binding comparisons, ${snapshots} conditional snapshot comparisons`);
} finally {
  globalThis.ReferenceError = nativeError;
  rmSync(scratch, {recursive: true, force: true});
}
