// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, disassembler, replayProbe] = process.argv.slice(2);
const fixtures = {
  only: ['const [...rest] = values; return rest;', 0, []],
  one: ['const [first, ...rest] = values; return [first, rest];', 1, [0]],
  elision: ['const [first, , third, ...rest] = values; return [first, third, rest];', 3, [0, 2]],
  caught: ['try { const [first, ...rest] = values; return [first, rest]; } catch (error) { return error; }', 1, [0]],
  defaulted: ['const [first, second = void 0, third = void 0, ...rest] = values; return [first, second, third, rest];', 3, [0, 1, 2]],
  trailingDefault: ['const [first, second = 44, ...rest] = values; return [first, second, rest];', 2, [0, 1]],
  ignoredPrefix: ['const [,, last = 44, ...rest] = values; return [last, rest];', 3, [2]],
  replacement: ['const [first, second = 44, third, ...rest] = values; return [first, second, third, rest];', 3, [0, 1, 2]],
  caughtDefault: ['try { const [first, second = void 0, third = void 0, ...rest] = values; return [first, second, third, rest]; } catch (error) { return error; }', 3, [0, 1, 2]],
  fixedDefault: ['const [first, second = void 0, third] = values; return [first, second, third];', 3, [0, 1, 2]],
  discarded: ['const [...rest] = values; return input[0];', 0, []],
  discardedAfterHead: ['const [first, ...rest] = values; return [first, input[0], input[1]];', 1, [0]],
  retainedAfterHead: ['const [first, ...rest] = values; return [first, input[0], input[1], rest];', 1, [0]],
};
const captured = `
  const [first, ...rest] = {
    [Symbol.iterator]() { capture(() => first); return values[Symbol.iterator](); },
  };
  return [first, rest];
`;
const unsupported = {
  captured,
  effectful: 'const [first, second = capture(), third, ...rest] = values; return [first, second, third, rest];',
};

const failures = Object.fromEntries(['next', 'done', 'value', 'set', 'lookup', 'call'].map(
  site => [site, new Error(site)]
));

function expected(values, prefix, selected, replacement, fallbackIndex = 1) {
  const fixed = Object.create(null);
  const rest = [];
  let seen = 0;
  let index = 0;
  for (const value of values) {
    if (seen < prefix) fixed[seen++] = value;
    else rest[index++] = value;
  }
  if (replacement !== undefined && fixed[fallbackIndex] === undefined) fixed[fallbackIndex] = replacement;
  return prefix ? [...selected.map(k => fixed[k]), rest] : rest;
}

function observe(invoke, hasPrefix, {length, failure, index, close, access, undefinedAt, fixed, discarded}) {
  let trace = '';
  const values = {
    [Symbol.iterator]() {
      trace += 'iterator;';
      let cursor = 0;
      const iterator = {
        get next() {
          trace += 'get next;';
          return function() {
            assert.equal(this, iterator);
            const at = cursor++;
            trace += `next:${at};`;
            if (at === index && failure === 'next') throw failures.next;
            if (at === index && failure === 'primitive') return 8;
            return {
              get done() {
                trace += `done:${at};`;
                if (at === index && failure === 'done') throw failures.done;
                return at >= length ? 'exhausted' : 0;
              },
              get value() {
                trace += `value:${at};`;
                if (at === index && failure === 'value') throw failures.value;
                return at === undefinedAt ? undefined : 10 + at;
              },
            };
          };
        },
      };
      if (close !== 'absent') Object.defineProperty(iterator, 'return', {
        get() {
          trace += 'get return;';
          if (close === 'null') return null;
          if (close === 'noncallable') return true;
          if (close === 'lookup') throw failures.lookup;
          return function() {
            assert.equal(this, iterator);
            assert.equal(arguments.length, 0);
            trace += 'call return;';
            if (close === 'call') throw failures.call;
            return close === 'primitive' ? 8 : {};
          };
        },
      });
      return iterator;
    },
  };
  let result;
  let completion = 'return';
  if (access !== 'ordinary') Object.defineProperty(Array.prototype, '0', {
    configurable: true,
    get() { return 99; },
    set: access === 'readonly' ? undefined : function(value) {
      trace += `set:${value};`;
      if (access === 'throw') throw failures.set;
    },
  });
  const input = {
    get 0() { trace += 'input:0;'; return 40; },
    get 1() { trace += 'input:1;'; return 41; },
  };
  try {
    result = invoke(values, undefined, input);
  } catch (error) {
    completion = 'throw';
    result = error;
  } finally {
    if (access !== 'ordinary') delete Array.prototype[0];
  }
  if (result instanceof Error) {
    const error = Object.keys(failures).find(key => result === failures[key]);
    return {trace, completion, error: error ?? result.name};
  }
  if (fixed || discarded) return {trace, completion, values: result};
  const rest = hasPrefix ? result.at(-1) : result;
  const slots = Array.from({length: rest.length}, (_, k) =>
    Object.hasOwn(rest, k) ? rest[k] : 'missing');
  return {trace, completion, slots, prefix: hasPrefix ? result.slice(0, -1) : null};
}

function checkProtectedRest(probe, input, hasPrefix, catches) {
  const [source, projected] = execFileSync(probe, ['--protected-rest', input, ...(hasPrefix ? ['--prefix'] : [])], {encoding: 'utf8'}).split('\0');
  const native = Function(`"use strict"; return (${projected});`)();
  const iteratorKey = Symbol.iterator;
  const call = Reflect.apply;
  const acquire = value => {
    const method = value[iteratorKey];
    return typeof method === 'function' ? call(method, value, []) : method;
  };
  const checkObject = value => {
    if (value === null || (typeof value !== 'object' && typeof value !== 'function')) throw new TypeError();
  };
  const recovered = Function('fixtureAcquire', 'fixtureCheck', 'fixtureCall',
    `"use strict"; return (${source});`)(acquire, checkObject, call);
  const collect = values => {
    const iterator = values[Symbol.iterator]();
    const next = iterator.next;
    const read = () => {
      const result = call(next, iterator, []);
      checkObject(result);
      return result;
    };
    const rest = [];
    let head;
    if (hasPrefix) {
      const first = read();
      if (first.done) return [undefined, rest];
      head = first.value;
    }
    for (let index = 0; ; ++index) {
      const step = read();
      if (step.done) return hasPrefix ? [head, rest] : rest;
      rest[index] = step.value;
    }
  };
  const expected = catches ? values => {
    try { return collect(values); } catch (error) { return error; }
  } : collect;
  let comparisons = 0;
  for (const length of [0, 1, 3])
    for (const failure of [undefined, 'next', 'primitive', 'done', 'value'])
      for (const index of [0, 1, 2])
        for (const close of ['absent', 'lookup', 'normal'])
          for (const access of ['ordinary', 'ignore', 'readonly', 'throw']) {
            const options = {length, failure, index, close, access};
            assert.deepEqual(observe(recovered, hasPrefix, options), observe(expected, hasPrefix, options),
              `protected rest: ${JSON.stringify(options)}`);
            ++comparisons;
          }
  const writeFailure = observe(recovered, hasPrefix, {length: 3, close: 'normal', access: 'throw'});
  assert.equal(writeFailure.completion, catches ? 'return' : 'throw');
  assert.equal(writeFailure.error, 'set');
  assert.ok(writeFailure.trace.includes(`set:${hasPrefix ? 11 : 10};`));
  assert.doesNotMatch(writeFailure.trace, /get return;/);
  // Ordinary writes agree. A failed Set exposes the extra IteratorClose
  // disclosed by the native projection, absent with the host bindings.
  for (const length of [0, 1, 3]) {
    const options = {length, close: 'normal', access: 'ordinary'};
    assert.deepEqual(observe(native, hasPrefix, options), observe(expected, hasPrefix, options));
  }
  const approximateFailure = observe(native, hasPrefix, {length: 3, close: 'normal', access: 'throw'});
  assert.equal(approximateFailure.error, 'set');
  assert.match(approximateFailure.trace, /get return;call return;/);
  return comparisons;
}

function recordAt(out) {
  const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
  const [record] = manifest.records.filter(row => row.source_status !== 2);
  return record;
}

function assertProtocolRefusal(record, label, reason, capturedTarget = false) {
  assert.equal(record.source_status, 3, label);
  // This captured binding can reach the printer on optimized inputs. It
  // must still refuse publication rather than initialize the cell early.
  if (capturedTarget && record.source_failure_domain === 'record_program') {
    assert.deepEqual(record.source_causes.at(-1),
      {domain: 'abcd::source::TreePrintError', value: 0}, label);
    return;
  }
  assert.ok(record.source_failure, `${label}: ${JSON.stringify(record)}`);
  assert.deepEqual(record.source_failure.causes.at(-1),
    {domain: 'abcd::source::CloseEntryError', value: reason}, label);
}

function checkWrongIndex(out) {
  const assembly = `${out}.pa`;
  execFileSync(disassembler, ['--verbose', `${out}.abc`, assembly]);
  const text = readFileSync(assembly, 'utf8');
  const original = readFileSync(`${out}.abc`);
  for (const [value, replacement] of [[0, 1], [1, 2]]) {
    const definitions = [...text.matchAll(new RegExp(`^\\s+ldai 0x${value}\\s+# offset: 0x([\\da-f]+)`, 'gm'))];
    assert.equal(definitions.length, 1);
    const bytes = Buffer.from(original);
    const immediate = parseInt(definitions[0][1], 16) + 1;
    assert.equal(bytes.readInt32LE(immediate), value);
    bytes.writeInt32LE(replacement, immediate);
    const checksumOffset = 8;
    const versionOffset = 12;
    const adlerModulus = 65521;
    let low = 1;
    let high = 0;
    for (const byte of bytes.subarray(versionOffset)) {
      low = (low + byte) % adlerModulus;
      high = (high + low) % adlerModulus;
    }
    bytes.writeUInt32LE(high * 65536 + low, checksumOffset);
    const mutated = `${out}-index-${value}`;
    writeFileSync(`${mutated}.abc`, bytes);
    execFileSync(engine, [`${mutated}.abc`, mutated, '--debug-artifacts', '--workers', '8']);
    assertProtocolRefusal(recordAt(mutated), mutated, 1);
  }
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-array-rest-'));
let comparisons = 0;
try {
  for (const [name, body] of [...Object.entries(fixtures).map(([name, fixture]) => [name, fixture[0]]),
    ...Object.entries(unsupported)]) {
    const input = join(scratch, `${name}.js`);
    const readsInput = name === 'discarded' || name === 'discardedAfterHead' || name === 'retainedAfterHead';
    writeFileSync(input, `export function run(values, capture${readsInput ? ', input' : ''}) { ${body} }\n`);
    for (const api of [12, 18, 24]) for (const opt of [0, 1, 2]) {
      const label = `${name}-api${api}-O${opt}`;
      const out = join(scratch, label);
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
      const record = recordAt(out);
      if (Object.hasOwn(unsupported, name)) {
        assertProtocolRefusal(record, label, 2, name === 'captured');
        continue;
      }
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure ?? record.print_failure)}`);
      if (name === 'only' && api === 18 && opt === 2) checkWrongIndex(out);
      if ((name === 'only' || name === 'one' || name === 'caught') && api === 24 && opt === 2 && replayProbe)
        comparisons += checkProtectedRest(replayProbe, `${out}.abc`, !!fixtures[name][1], name === 'caught');
      const recovered = await import(pathToFileURL(join(out, record.source)).href);
      const [, prefix, selected] = fixtures[name];
      if (name === 'fixedDefault') {
        const baseline = values => {
          const [first, second = void 0, third] = values;
          return [first, second, third];
        };
        for (const length of [0, 1, 2, 3, 6]) for (const undefinedAt of [undefined, 1]) {
          const options = {length, close: 'normal', access: 'ordinary', undefinedAt, fixed: true};
          assert.deepEqual(observe(recovered.run, true, options), observe(baseline, true, options), label);
          ++comparisons;
        }
        continue;
      }
      const discarded = name === 'discarded' || name === 'discardedAfterHead';
      const baseline = (values, _, input) => {
        if (name === 'discarded') {
          expected(values, prefix, selected);
          return input[0];
        }
        if (readsInput) {
          const [first, rest] = expected(values, prefix, selected);
          return discarded ? [first, input[0], input[1]] : [first, input[0], input[1], rest];
        }
        if (name === 'ignoredPrefix' || name === 'trailingDefault') return expected(values, prefix, selected, 44, prefix - 1);
        if (name !== 'caught' && name !== 'caughtDefault') return expected(values, prefix, selected, name === 'replacement' ? 44 : undefined);
        try { return expected(values, prefix, selected); } catch (error) { return error; }
      };
      for (const length of [0, 1, 3, 6])
        for (const failure of [undefined, 'next', 'primitive', 'done', 'value'])
          for (const index of [0, prefix, prefix + 1])
            for (const close of ['absent', 'null', 'noncallable', 'lookup', 'call', 'primitive', 'normal'])
              for (const access of ['ordinary', 'ignore', 'readonly', 'throw'])
                for (const undefinedAt of name === 'ignoredPrefix' || name === 'trailingDefault' ? [undefined, prefix - 1] : name === 'defaulted' || name === 'caughtDefault' || name === 'replacement' ? [undefined, 1] : [undefined]) {
                  const options = {length, failure, index, close, access, undefinedAt, discarded};
                  assert.deepEqual(observe(recovered.run, !!prefix, options), observe(baseline, !!prefix, options),
                    `${label}: ${JSON.stringify(options)}`);
                  ++comparisons;
                }
    }
  }
  const native = values => { const [...rest] = values; return rest; };
  const ordinaryWrites = values => expected(values, 0, []);
  const witness = {length: 2, index: 0, close: 'normal', access: 'throw'};
  assert.notDeepEqual(observe(native, false, witness), observe(ordinaryWrites, false, witness));
  console.log(`${comparisons} array rest behavior comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
