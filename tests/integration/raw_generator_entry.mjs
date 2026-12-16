// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, semantic, fixtures] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-raw-generator-entry-'));
const variants = [
  {name: 'buffer-O0', method: 0x1d0, entry: 0x350},
  {name: 'parameter-O2', method: 0x1db, entry: 0x37e},
  {name: 'exception-O0', method: 0x1d7, entry: 0x361},
  {name: 'frame-O0', method: 0x1d7, entry: 0x374},
  {name: 'home-O0', method: 0x211, entry: 0x40a},
];

function checksum(input) {
  let a = 1, b = 0;
  for (const value of input.subarray(12)) {
    a = (a + value) % 65521;
    b = (b + a) % 65521;
  }
  input.writeUInt32LE(b * 65536 + a, 8);
}

function exportRecord(input, label, entity) {
  const output = join(directory, label);
  execFileSync(structure, [input, output, '--debug-artifacts'], {encoding: 'utf8'});
  const rows = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
  const matched = rows.filter(row => entity === undefined ? row.source_status !== 2 : row.entity === entity);
  assert.equal(matched.length, 1);
  return {row: matched[0], output};
}

function generatorTrace(Queue, method, actions, length, failure) {
  const events = [], values = [];
  const thrown = {};
  let position = 0;
  const input = {
    get ready() {
      events.push('read ready');
      return function () {
        assert.equal(this, input);
        events.push('call ready');
        if (failure === 'ready' && position === 1) throw thrown;
        return position < length;
      };
    },
    take() {
      assert.equal(this, input);
      events.push('call take');
      if (failure === 'take' && position === 1) throw thrown;
      return ++position;
    },
  };
  const iterator = new Queue()[method](input);
  assert.deepEqual(events, []);
  for (const [action, value] of actions) {
    try { values.push(iterator[action](value)); }
    catch (error) { values.push({threw: error === thrown ? 'callback' : error}); }
  }
  return {events, values};
}

try {
  const original = join(fixtures, 'buffer-O0.abc');
  const complete = exportRecord(original, 'complete');
  assert.equal(complete.row.source_status, 0);
  const text = readFileSync(join(complete.output, complete.row.source), 'utf8');
  const {Sample} = await import(`data:text/javascript,${encodeURIComponent(text)}`);
  assert.deepEqual([...new Sample().iterate()], [3]);
  const moduleText = [];
  for (const level of [0, 1, 2]) {
    const label = `queue-O${level}`;
    const {row, output} = exportRecord(join(fixtures, `${label}.abc`), label);
    assert.equal(row.source_status, 0, JSON.stringify(row));
    moduleText.push(readFileSync(join(output, row.source), 'utf8'));
  }
  assert.equal(moduleText[0], moduleText[1]);
  const recovered = await import(`data:text/javascript,${encodeURIComponent(moduleText[1])}`);
  const reference = await import(`data:text/javascript,${encodeURIComponent(readFileSync(join(fixtures, 'queue.js'), 'utf8'))}`);
  for (const method of ['drain', 'iterate'])
    for (const length of [0, 1, 4])
      for (const failure of [undefined, 'ready', 'take'])
        for (const request of ['next', 'return', 'throw']) {
          const actions = [['next', 'ignored'], [request, 'injected'], ...Array.from({length: 4}, () => ['next', 'resume'])];
          assert.deepEqual(generatorTrace(recovered.Queue, method, actions, length, failure),
            generatorTrace(reference.Queue, method, actions, length, failure));
        }
  for (const {name, method, entry} of variants) {
    const bytes = readFileSync(join(fixtures, `${name}.abc`));
    // Keep the class member, function length and instructions byte-identical.
    // In the method flags ULEB, replace GENERATOR_FUNCTION with NONE.
    assert.deepEqual([...bytes.subarray(method + 8, method + 10)], [0x88, 0x06]);
    bytes[method + 9] = 0;
    checksum(bytes);
    const input = join(directory, `${name}.abc`);
    writeFileSync(input, bytes);
    const {row, output} = exportRecord(input, name);
    const sourceFile = row.source ?? row.incomplete_source;
    const partial = name === 'home-O0';
    assert.equal(row.source_status, partial ? 4 : 0, JSON.stringify(row));
    const source = readFileSync(join(output, sourceFile), 'utf8');
    const cli = JSON.parse(execFileSync(semantic, [input, String(method), '--record-source'], {encoding: 'utf8'}));
    assert.equal(cli.source, source);
    assert.deepEqual(cli.source_omitted_members, row.source_omitted_members);
    const {Sample} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    assert.equal(new Sample().another(4), 5);
    if (partial) {
      assert.equal(row.source_complete, false);
      const [gap] = row.source_omitted_members;
      assert.equal(row.source_omitted_members.length, 1);
      assert.equal(gap.method, method);
      assert.ok(gap.pc > 6);
      assert.deepEqual(gap.causes, [{domain: 'abcd::analysis::SemanticError', value: 8}]);
      assert.match(source, /INCOMPLETE class: unrecovered members/);
      assert.match(source, /UNRECOVERED class member [^\n]*"iterate"/);
      assert.ok(source.includes(`unnormalized generator entry at PC ${gap.pc}`));
      assert.doesNotMatch(source, /\biterate\s*\(/);
    } else {
      assert.equal(row.source_complete, true);
      assert.equal(row.source_omitted_members, undefined);
      const method = Sample.prototype.iterate;
      assert.equal(Object.getPrototypeOf(method), Function.prototype);
      assert.equal(Object.hasOwn(method, 'prototype'), false);
      assert.equal(method.name, 'iterate');
      assert.equal(method.length, name === 'frame-O0' ? 1 : 0);
      assert.throws(() => Reflect.construct(method, []), TypeError);
      if (name === 'parameter-O2') {
        const events = [], thrown = {};
        const receiver = {get fallback() { events.push('fallback'); return 8; }};
        const input = {get read() { events.push('read'); }};
        const iteration = Reflect.apply(method, receiver, [input]);
        assert.deepEqual(events, ['read', 'fallback']);
        assert.deepEqual(iteration.next(), {value: 8, done: false});
        assert.deepEqual(events, ['read', 'fallback']);
        const defaulted = Reflect.apply(method, receiver, []);
        assert.deepEqual(events, ['read', 'fallback', 'fallback']);
        assert.deepEqual(defaulted.next(), {value: 8, done: false});
        assert.throws(() => Reflect.apply(method, receiver, [{get read() { throw thrown; }}]), value => value === thrown);
        assert.throws(() => Reflect.apply(method, receiver, [null]), TypeError);
      }
      const token = {};
      const expected = {fallback: 3, read(...args) { assert.equal(this, expected); return name === 'frame-O0' ? args : 3; }};
      // Creating the private generator must not look up a mutable call helper.
      const call = Function.prototype.call;
      let iteration;
      try {
        Function.prototype.call = () => { throw Error('unexpected Function.prototype.call'); };
        iteration = Reflect.apply(method, expected, [token]);
      } finally { Function.prototype.call = call; }
      const prototype = Object.getPrototypeOf((function* () {}).prototype);
      assert.equal(Object.getPrototypeOf(iteration), prototype);
      assert.equal(iteration[Symbol.iterator](), iteration);
      if (name === 'frame-O0') {
        const global = {};
        globalThis.$generator0_receiver = global;
        try { assert.deepEqual(iteration.next(), {value: [global, token], done: true}); }
        finally { delete globalThis.$generator0_receiver; }
      } else assert.deepEqual(iteration.next(), {value: 3, done: false});
      const value = {};
      assert.deepEqual(iteration.return(value), {value, done: true});
      if (name === 'exception-O0') {
        const thrown = {};
        let calls = 0;
        const detached = Reflect.apply(method, {read() { ++calls; throw thrown; }}, []);
        assert.equal(calls, 0);
        assert.deepEqual(detached.next(), {value: thrown, done: false});
        assert.equal(calls, 1);
      }
    }

    // A malformed register is a different input failure, even at the same PC.
    assert.equal(bytes[entry], 0xb1);
    bytes[entry + 1] = 0xff;
    checksum(bytes);
    const broken = join(directory, `${name}-broken.abc`);
    writeFileSync(broken, bytes);
    const refused = exportRecord(broken, `${name}-broken`, row.entity).row;
    assert.equal(refused.source_status, 3);
    assert.equal(refused.source_omitted_members, undefined);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
