// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixture] = process.argv.slice(2);
const temp = mkdtempSync(join(tmpdir(), 'abcd-generator-delegate-catch-'));
try {
  const load = code => import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));
  const original = await load(readFileSync(join(fixture, 'delegate.js')));
  const recover = (path, label) => {
    const out = join(temp, label);
    const exported = spawnSync(structure, [path, out, '--workers', '8', '--debug-artifacts'],
      {encoding: 'utf8', timeout: 10_000});
    assert.equal(exported.status, 0, exported.stderr);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const source = records.filter(record => record.source_status !== 2);
    assert.equal(source.length, 1);
    return {out, record: source[0]};
  };
  const drive = (module, mode, plan) => {
    const trace = [];
    const error = new Error(mode);
    const yielded = {done: false, get value() { assert.fail('read value of an unfinished delegate result'); }};
    const done = value => ({done: true, get value() { trace.push(['value', value]); return value; }});
    const absent = mode === 'absent-null' ? null : undefined;
    const custom = mode !== 'absent' && mode !== 'absent-null';
    const missingThrow = !custom || mode.startsWith('close-');
    let calls = 0;
    const iterator = {
      [Symbol.iterator]() { assert.equal(this, iterator); trace.push(['iterator']); return iterator; },
      get next() {
        trace.push(['lookup', 'next']);
        return function (value) {
          assert.equal(this, iterator);
          trace.push(['next', value]);
          if (mode === 'next-error') throw error;
          return ++calls === 1 ? yielded : done('normal completion');
        };
      },
      get throw() {
        trace.push(['lookup', 'throw']);
        if (missingThrow) return absent;
        return function (value) {
          assert.equal(this, iterator);
          trace.push(['throw', value]);
          if (mode === 'throw-error') throw error;
          return done('throw completion');
        };
      },
      get return() {
        trace.push(['lookup', 'return']);
        if (!custom) return absent;
        if (mode === 'close-getter-error') throw error;
        return function (...args) {
          assert.equal(this, iterator);
          trace.push(['return', ...args]);
          if (mode === 'close-error') throw error;
          if (mode === 'close-nonobject') return 1;
          return mode === 'more' ? yielded : done('return completion');
        };
      },
    };
    const hooks = {report(caught) {
      assert.equal(this, hooks);
      trace.push(['catch', caught === error ? 'original error' : caught.constructor.name]);
    }};
    const generator = module.delegate(iterator, hooks);
    const results = plan.map(([method, value]) => {
      try {
        const result = generator[method](value);
        return result === yielded ? 'original result object' : [result.done, result.value];
      } catch (thrown) {
        return {thrown: thrown === error ? 'original error' :
            thrown instanceof Error ? thrown.constructor.name : thrown};
      }
    });
    return {trace, results};
  };
  const plans = [
    [['next'], ['next', 6]],
    [['next'], ['return', 7], ['next', 8]],
    [['next'], ['throw', 9], ['next', 10]],
    [['return', 11], ['next']],
  ];
  for (const opt of [0, 1, 2]) {
    const {out, record} = recover(join(fixture, `delegate-o${opt}.abc`), `export-o${opt}`);
    assert.equal(record.source_status, 0, JSON.stringify(record));
    const text = readFileSync(join(out, record.source), 'utf8');
    assert.match(text, /yield\*/);
    assert.match(text, /\bcatch\b/);
    const recovered = await load(text);
    for (const mode of ['normal', 'more', 'absent', 'absent-null', 'next-error', 'throw-error',
      'close-error', 'close-getter-error', 'close-nonobject'])
      for (const plan of plans)
        assert.deepEqual(drive(recovered, mode, plan), drive(original, mode, plan), `O${opt}: ${mode}`);
  }
  // Mutate a single decoded operation in the copy of the O2 fixture, then
  // repair its ABC checksum. A malformed container must not pass this test.
  const o2 = readFileSync(join(fixture, 'delegate-o2.abc'));
  const mutations = [
    {name: 'receiver', sequence: [46, 21, 6, 9], operand: 2, replacement: 9, check: 13},
    {name: 'mode', sequence: [98, 2, 0, 0, 0, 97, 5], operand: 1, replacement: 1, check: 13},
    {name: 'catch-input', sequence: [69, 2, 19, 96, 7, 46, 21, 6, 9], operand: 2, replacement: 18, check: 8},
  ];
  for (const {name, sequence, operand, replacement, check} of mutations) {
    const image = Buffer.from(o2);
    const pattern = Buffer.from(sequence);
    const at = image.indexOf(pattern);
    assert.ok(at >= 0, name);
    assert.equal(image.indexOf(pattern, at + 1), -1, name);
    image[at + operand] = replacement;
    let a = 1, b = 0;
    const checksumStart = 12, checksumOffset = 8;
    for (const byte of image.subarray(checksumStart)) {
      a = (a + byte) % 65521;
      b = (b + a) % 65521;
    }
    image.writeUInt32LE(((b << 16) | a) >>> 0, checksumOffset);
    const path = join(temp, `${name}.abc`);
    writeFileSync(path, image);
    const {record} = recover(path, name);
    assert.equal(record.source_status, 3, JSON.stringify(record));
    assert.equal(record.source_failure.reason, 'tree_stage');
    assert.ok(record.source_failure.causes.some(cause =>
      cause.domain === 'abcd::source::GeneratorCompletionCheck' && cause.value === check),
    JSON.stringify(record));
  }
} finally {
  rmSync(temp, {recursive: true, force: true});
}
