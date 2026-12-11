// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const variants = {
  named: 'return await target.emit((input.list ?? []).map(item => transform(item)));',
  computed: 'return await target.emit((input.list ?? input.fallback)[input.key](item => transform(item)));',
  observed: `
    const selected = input.list ?? input.fallback;
    transform(selected);
    return await target.emit(selected.map(item => transform(item)));`,
};

async function observe(run, variant, list, fault) {
  const events = [];
  const sentinel = {};
  const note = event => {
    events.push(event);
    if (fault === event) throw sentinel;
  };
  const makeList = name => {
    const receiver = {
      get map() {
        note(name + ' getter');
        return function (callback) {
          assert.equal(this, receiver);
          note(name + ' call');
          return [callback(name)];
        };
      },
    };
    return receiver;
  };
  const selected = makeList('list');
  const fallback = makeList('fallback');
  const target = {
    get emit() {
      note('outer getter');
      if (fault === 'noncallable') return 0;
      return function (result) {
        assert.equal(this, target);
        note('outer call');
        return {
          then(resolve, reject) {
            events.push('resume');
            if (fault === 'reject') reject(sentinel);
            else resolve(result);
          },
        };
      };
    },
  };
  const input = {
    get list() {
      note('list read');
      // The original outer Reference must survive evaluation of its arguments.
      if (variant !== 'observed')
        Object.defineProperty(target, 'emit', {value: () => assert.fail('re-read outer callee')});
      return list === 'value' ? selected : list === 'null' ? null : undefined;
    },
    get fallback() { note('fallback read'); return fallback; },
    get key() {
      note('key read');
      return { [Symbol.toPrimitive]() { note('key conversion'); return 'map'; } };
    },
  };
  const result = await run(target, input, value => {
    note(typeof value === 'string' ? 'callback' : 'observe selection');
    return value;
  });
  if (Array.isArray(result)) return {events, result};
  assert.ok(result === sentinel || result instanceof TypeError);
  return {events, error: result === sentinel ? 'sentinel' : 'TypeError'};
}

const root = mkdtempSync(join(tmpdir(), 'abcd-selected-receiver-'));
let comparisons = 0;
try {
  for (const [variant, body] of Object.entries(variants)) {
    const original = join(root, variant + '.mjs');
    writeFileSync(original, `export async function run(target, input, transform) {
      try { ${body} } catch (error) { return error; }
    }`);
    const expected = (await import(pathToFileURL(original))).run;
    for (const target of ['12', '18']) for (const level of ['0', '2']) {
      const binary = join(root, `${variant}-${target}-${level}.abc`);
      const output = binary + '-source';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=' + target,
        ...(target === '12' ? ['--target-api-sub-version=beta3'] : []),
        '--opt-level=' + level, '--output=' + binary, original]);
      execFileSync(engine, [binary, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_status, 0, `${variant}/${target}/O${level} ${JSON.stringify(record.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const list of ['value', 'null', 'undefined']) {
        for (const fault of [undefined, 'outer getter', 'list read', 'fallback read',
          'key read', 'key conversion', 'list getter', 'list call', 'fallback getter', 'fallback call',
          'observe selection', 'callback', 'outer call', 'reject', 'noncallable']) {
          assert.deepEqual(await observe(actual, variant, list, fault),
            await observe(expected, variant, list, fault), `${variant}/${target}/O${level}/${list}/${fault}`);
          comparisons++;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(`${comparisons} selected receiver behavior comparisons`);
