// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {extname, join} from 'node:path';

const [engine, compiler, disassembler, oracle, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'abcd-generator-destination-'));
const wrapper = `class Sample {
  *iterate({read = this.fallback} = {}) { yield read; }
}
`;
const namedTdz = `function check(use) {
  try { return waiting; let waiting; } catch (error) { return use(error); }
}
`;
const delegated = 'async function* delegate(items) { yield* items; }\n';
const direct = 'async function* direct(items) { for await (const item of items) yield item; }\n';
const noYield = 'async function* direct(items) { for await (const item of items) items.visit(item); }\n';
const afterLoop = 'async function* direct(items) { for await (const item of items) items.visit(item); yield 3; }\n';
const explicitReturn = 'async function* direct(items) { return items.visit(3); }\n';
const cases = [
  {name: 'ordinary', source: wrapper, exports: 'Sample', ark: false},
  {name: 'withoutSuspension', source: namedTdz + noYield, exports: 'check, direct', ark: false},
  {name: 'afterLoop', source: namedTdz + afterLoop, exports: 'check, direct', ark: false},
  {name: 'explicitReturn', source: namedTdz + explicitReturn, exports: 'check, direct', ark: true},
  {name: 'delegation', source: namedTdz + delegated, exports: 'check, delegate', ark: true},
  {name: 'iteration', source: namedTdz + direct, exports: 'check, direct', ark: true, levels: [1, 2]},
  {name: 'mixed', source: wrapper + namedTdz + delegated, exports: 'Sample, check, delegate', ark: true},
  {name: 'composed', source: wrapper + namedTdz + delegated + direct,
    exports: 'Sample, check, delegate, direct', ark: true, levels: [1, 2]},
];

const driver = `
async function observe() {
  const trace = [];
  const failure = {};
  for (const entry of globalThis.abcdOracleConstructor()) {
    if (entry.name === 'Sample') {
      const method = entry.prototype.iterate;
      const prototype = Object.getPrototypeOf((function* () {}).prototype);
      const effects = [];
      const receiver = { get fallback() { effects.push('fallback'); return 8; } };
      const argument = { get read() { effects.push('getter'); } };
      const iterator = Reflect.apply(method, receiver, [argument]);
      const eager = effects.slice();
      const first = iterator.next();
      if (first.value !== 8 || first.done) throw Error('invalid first yield');
      let exactError = false;
      try { Reflect.apply(method, receiver, [{ get read() { throw failure; } }]); }
      catch (error) { exactError = error === failure; }
      const stopped = Reflect.apply(method, receiver, []);
      trace.push(['method', eager, effects, method.length, exactError,
        Object.getPrototypeOf(method) === Function.prototype, !Object.hasOwn(method, 'prototype'),
        Object.getPrototypeOf(iterator) === prototype, iterator[Symbol.iterator]() === iterator,
        first, iterator.return('completion'), stopped.return('unstarted')]);
    } else if (entry.name === 'check') {
      const NativeError = ReferenceError;
      globalThis.ReferenceError = () => { throw failure; };
      try { trace.push(entry(error => ['tdz', error instanceof NativeError, error.message])); }
      finally { globalThis.ReferenceError = NativeError; }
    } else {
      for (const request of ['next', 'return', 'rejectedReturn', 'throw', 'earlyReturn'])
        for (const hasReturn of [false, true]) {
          const effects = [];
          let position = 0;
          const items = {
            [Symbol.asyncIterator]() { effects.push('iterator'); return this; },
            next(value) { effects.push(['next', value]); return Promise.resolve({done: ++position > 2, value: position}); },
            throw(reason) { effects.push(['throw', reason === failure]); return Promise.resolve({done: true, value: 3}); },
            visit(value) { effects.push(['visit', value]); },
          };
          if (hasReturn) items.return = value => {
            effects.push(['return', value]);
            return Promise.resolve({done: true, value});
          };
          const iterator = entry(items);
          const call = async (kind, value) => {
            try { return await iterator[kind](value); }
            catch (error) { return error === failure ? 'exact rejection' : error.name; }
          };
          const result = [];
          if (request !== 'earlyReturn') result.push(await call('next'));
          const rejected = {then(_resolve, reject) { effects.push('reject payload'); reject(failure); }};
          const operation = request === 'next' || request === 'throw' ? request : 'return';
          result.push(await call(operation, request === 'rejectedReturn' ? rejected : request === 'throw' ? failure : 9));
          result.push(await call('next', 7));
          trace.push([entry.name, request, hasReturn, effects, result]);
        }
    }
  }
  globalThis.abcdOracleTrace = JSON.stringify(trace);
}
observe();
`;

function compile(source, output, extension, level, extra = []) {
  execFileSync(compiler, [`--extension=${extension}`, '--target-api-version=24',
    `--opt-level=${level}`, `--output=${output}`, ...extra, source]);
}

function makeOrdinary(abc, asm) {
  execFileSync(disassembler, ['--verbose', abc, asm]);
  const method = readFileSync(asm, 'utf8').match(/^\.function .*#iterate\(.*# offset: 0x([0-9a-f]+)/mi);
  assert.ok(method, 'method metadata location');
  const offset = Number.parseInt(method[1], 16);
  const bytes = readFileSync(abc);
  // Preserve the bytecode and method length, changing only the ULEB function kind.
  assert.deepEqual([...bytes.subarray(offset + 8, offset + 10)], [0x88, 0x06]);
  bytes[offset + 9] = 0;
  let low = 1, high = 0;
  for (const byte of bytes.subarray(12)) {
    low = (low + byte) % 65521;
    high = (high + low) % 65521;
  }
  bytes.writeUInt32LE(high * 65536 + low, 8);
  writeFileSync(abc, bytes);
}

try {
  const script = join(root, 'observe.js'), observation = join(root, 'observe.abc');
  writeFileSync(script, driver);
  compile(script, observation, 'js', 2);
  function trace(abc, record) {
    const prefix = 'ABCD-ARK-TRACE ';
    const lines = execFileSync(oracle, [observation, abc, record, 'inspect'], {encoding: 'utf8'})
      .split('\n').filter(line => line.startsWith(prefix));
    assert.equal(lines.length, 1);
    return JSON.parse(lines[0].slice(prefix.length));
  }
  let comparisons = 0;
  for (const {name, source, exports, ark, levels = [0, 1, 2]} of cases) for (const level of levels) {
    const base = join(root, `${name}-O${level}`), input = base + '.js', abc = base + '.abc';
    writeFileSync(input, source + `export function inspect() { return [${exports}]; }\n`);
    compile(input, abc, 'js', level, ['--module', '--merge-abc', '--record-name=original']);
    if (exports.includes('Sample')) makeOrdinary(abc, base + '.asm');
    execFileSync(engine, ['d', abc, '-o', base, '--workers', '8', '--debug-artifacts']);
    const row = JSON.parse(readFileSync(join(base, 'manifest.json'), 'utf8')).records.find(entry => entry.source_status !== 2);
    assert.equal(row?.source_complete, true, `${name}-O${level} ${JSON.stringify(row?.source_failure)}`);
    assert.equal(extname(row.source), ark ? '.ets' : '.mjs', `${name}-O${level}`);
    if (!ark) continue;
    const generated = base + '-roundtrip.abc';
    compile(join(base, row.source), generated, 'ts', level, ['--module', '--merge-abc', '--record-name=recovered']);
    const expected = trace(abc, 'original');
    assert.ok(expected.some(row => row[0] === 'tdz' && row[1] && /\bwaiting\b/.test(row[2])),
      `${name}-O${level} ${JSON.stringify(expected[0])}`);
    if (exports.includes('Sample')) {
      const method = expected.find(row => row[0] === 'method');
      assert.deepEqual(method?.slice(1, 9), [['getter', 'fallback'], ['getter', 'fallback', 'fallback'], 0,
        true, true, true, true, true]);
    }
    assert.deepEqual(trace(generated, 'recovered'), expected, `${name}-O${level}`);
    comparisons += expected.length;
  }
  console.log(`${comparisons} Ark generator and named TDZ comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
