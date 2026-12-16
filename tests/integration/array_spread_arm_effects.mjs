// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [decompiler, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'abcd-array-spread-arm-effects-'));
const cases = {
  discardedGetter: 'return [...(ports.first() || ports.second() ? (ports.observe, items) : ports.make())];',
  discardedCall: 'return [ports.head, ...(ports.first() && ports.second() ? (ports.touch(), items) : ports.make())];',
  returnedChoice: 'return [...(ports.first() ? (ports.deep.observe, ports.own) : ports.make())];',
  indexedElement: 'return [ports.first() || ports.second() ? (ports.observe, items) : ports.make(), ports.tail];',
};

function observe(run, first, second, fault) {
  const events = [];
  const sentinel = {};
  const event = (label) => {
    events.push(label);
    if (fault === label) throw sentinel;
  };
  function iterable(label) {
    return {
      // Keep the value comparable when used as an indexed element.
      label,
      [Symbol.iterator]() {
        event(label + ' iterator');
        let index = 0;
        return {
          next() {
            event(label + ' next');
            return index++ ? {done: true} : {get value() { event(label + ' value'); return label; }};
          },
        };
      },
    };
  }
  const items = fault === 'non-iterable' ? null : iterable('selected');
  let fallback;
  const nested = {get observe() { event('nested getter'); }};
  const ports = {
    first() { assert.equal(this, ports); event('first'); return first; },
    second() { assert.equal(this, ports); event('second'); return second; },
    touch() { assert.equal(this, ports); event('discarded call'); return 9; },
    make() { assert.equal(this, ports); event('fallback'); return fallback = iterable('other'); },
    get observe() { event('discarded getter'); return 99; },
    get deep() { event('deep'); return nested; },
    get own() { event('own'); return items; },
    get head() { event('head'); return 1; },
    get tail() { event('tail'); return 2; },
  };
  const result = run(ports, items);
  if (result === sentinel) return {events, caught: true};
  if (result instanceof TypeError) return {events, caught: result.name};
  if (!Array.isArray(result)) throw result;
  return {events, result: result.map(value => {
    if (items && value === items) return 'original selected iterable';
    if (fallback && value === fallback) return 'original fallback iterable';
    return value;
  })};
}

function observeSpread(run, initial, fault) {
  const trace = [];
  const marker = {};
  function event(key) {
    trace.push(key);
    if (key === fault) throw marker;
  }
  const saved = {get value() { event('saved'); return 7; }};
  let current = initial ? {get item() { event('item'); return saved; }} : null;
  const input = {get box() { event('box'); return current; }};
  const items = {
    *[Symbol.iterator]() {
      event('spread');
      current = {item: {value: 42}};
      yield 1;
    },
  };
  try {
    return [trace, run(input, items)];
  } catch (error) {
    assert.equal(error, marker);
    return [trace, 'thrown'];
  }
}

async function checkSpreadOrder() {
  for (const [name, body] of [
    ['early', 'const x = input.box?.item; return [...items, x?.value];'],
    ['choice', 'const x = input.box?.item; return [...items, x ? x.value : 0];'],
    ['late', 'return [...items, input.box?.item?.value];'],
  ]) {
    const source = join(root, name + '.js');
    const text = `export function run(input, items) { ${body} }`;
    writeFileSync(source, text);
    const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
    for (const opt of [0, 1, 2]) {
      const output = source + '-O' + opt;
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + opt, '--output=' + abc, source]);
      execFileSync(decompiler, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row.source_complete, output + JSON.stringify(row.source_failure));
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const initial of [true, false]) for (const fault of [null, 'box', 'item', 'spread', 'saved']) {
        assert.deepEqual(observeSpread(recovered, initial, fault), observeSpread(run, initial, fault), output);
      }
    }
  }
}

try {
  await checkSpreadOrder();
  for (const [name, body] of Object.entries(cases)) {
    const source = join(root, name + '.js');
    writeFileSync(source, `export function run(ports, items) {
      try { ${body} } catch (error) { return error; }
    }`);
    const original = (await import('data:text/javascript,' + encodeURIComponent(readFileSync(source, 'utf8')))).run;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(decompiler, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(record => record.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const first of [false, true]) for (const second of [false, true]) {
        for (const fault of [null, 'head', 'first', 'second', 'discarded getter', 'discarded call', 'deep',
          'nested getter', 'own', 'fallback', 'selected iterator', 'selected next', 'selected value',
          'other iterator', 'other next', 'other value', 'tail', 'non-iterable']) {
          assert.deepEqual(observe(recovered, first, second, fault), observe(original, first, second, fault),
            `${label}: ${first} / ${second} / ${fault}`);
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
