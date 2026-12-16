// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const sources = {
  indexed: '{ 1: box?.a ?? read(1), 16: box?.b ?? read(16), 17: box?.c ?? read(17) }',
  mixed: '{ 17: box?.a ?? read(17), middle: read(2), 1: box?.c ?? read(1) }',
  duplicate: '{ 17: box?.a ?? read(17), 1: box?.b ?? read(1), 17: box?.c ?? read(73) }',
  flat: '{ 1: box.a, 16: box.b, 17: read(17) }',
  named: '{ first: box?.a ?? read(1), second: box?.b ?? read(16), third: box?.c ?? read(17) }',
};
const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;

function observe(run, mode, failure) {
  const events = [];
  const thrown = {};
  const effect = (site, value) => {
    events.push(site);
    if (site === failure) throw thrown;
    return value;
  };
  const box = mode === 'absent' ? null : {
    get a() { return effect('get a', mode === 'fallback' ? null : 0); },
    get b() { return effect('get b', mode === 'retained' ? 3 : undefined); },
    get c() { return effect('get c', mode === 'retained' ? 4 : null); },
  };
  let inheritedWrites = 0;
  const inheritedKey = '17';
  const descriptor = Object.getOwnPropertyDescriptor(Object.prototype, inheritedKey);
  Object.defineProperty(Object.prototype, inheritedKey, {
    configurable: true, set() { ++inheritedWrites; },
  });
  try {
    const result = run(box, index => effect(`read ${index}`, index * 2));
    return {
      events, inheritedWrites,
      properties: Reflect.ownKeys(result).map(key => [key, Object.getOwnPropertyDescriptor(result, key)]),
    };
  } catch (error) {
    return {events, inheritedWrites, error: error === thrown ? 'input error' : error.name};
  } finally {
    if (descriptor) Object.defineProperty(Object.prototype, inheritedKey, descriptor);
    else delete Object.prototype[inheritedKey];
  }
}

function exportFixture(abc, output) {
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  return records.find(record => record.source_status !== 2);
}

function changeIndexedDefinition(abc, destination) {
  const bytes = readFileSync(abc);
  // Pinned callruntime.definefieldbyindex: prefix, opcode, cache byte,
  // u32 index, base register. Change the only write to key 16.
  const callRuntime = 0xfb, defineFieldByIndex = 0x02, indexOffset = 3, instructionBytes = 8;
  const originalKey = 16, absentKey = 73;
  const matches = [];
  for (let at = 0; at + instructionBytes <= bytes.length; ++at) {
    if (bytes[at] === callRuntime && bytes[at + 1] === defineFieldByIndex &&
        bytes.readUInt32LE(at + indexOffset) === originalKey) matches.push(at);
  }
  assert.equal(matches.length, 1);
  bytes.writeUInt32LE(absentKey, matches[0] + indexOffset);
  const checksumOffset = 8, checksumStart = 12, modulus = 65521;
  let low = 1, high = 0;
  for (const byte of bytes.subarray(checksumStart)) {
    low = (low + byte) % modulus;
    high = (high + low) % modulus;
  }
  bytes.writeUInt32LE(high * 65536 + low, checksumOffset);
  writeFileSync(destination, bytes);
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-staged-indexed-object-'));
let comparisons = 0;
try {
  for (const [name, object] of Object.entries(sources)) {
    const text = `export function run(box, read) { return ${object}; }`;
    const original = await load(text);
    const input = join(directory, name + '.js');
    writeFileSync(input, text);
    for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      const record = exportFixture(abc, output);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const bytes = readFileSync(join(output, record.source));
      const recovered = await load(bytes.toString());
      if (name === 'indexed') {
        const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
        for (const key of [1, 16, 17]) {
          assert.ok(positions.some(({begin, end}) =>
            bytes.subarray(begin[0], end[0]).toString().includes(`["${key}"] = `)), `position for ${key}`);
        }
        const unsafe = output + '-absent-slot';
        changeIndexedDefinition(abc, unsafe + '.abc');
        const rejected = exportFixture(unsafe + '.abc', unsafe);
        assert.equal(rejected?.source_status, 3, JSON.stringify(rejected));
        const causes = rejected.source_causes ?? rejected.source_failure?.causes;
        assert.ok(causes?.some(cause => cause.domain === 'abcd::source::ExpressionError' &&
          cause.value === 2), JSON.stringify(rejected));
      }
      for (const mode of ['absent', 'fallback', 'retained']) {
        for (const failure of [undefined, 'get a', 'get b', 'get c', 'read 1', 'read 16', 'read 17', 'read 73']) {
          const actual = observe(recovered, mode, failure);
          assert.deepEqual(actual, observe(original, mode, failure), `${name}/O${level} ${mode} ${failure}`);
          assert.equal(actual.inheritedWrites, 0);
          ++comparisons;
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
console.log(`${comparisons} staged indexed object behavior comparisons`);
