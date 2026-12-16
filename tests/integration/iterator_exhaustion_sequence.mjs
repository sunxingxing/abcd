// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const following = 'while (i < host.size) host.middle(i++); for (const y of second) host.finish(y);';
const variants = {
  earlyReturn: `for (const x of first) { if (host.stop(x)) return; host.visit(x); } ${following}`,
  returnValue: `for (const x of first) { if (host.stop(x)) return host.mark(x); host.visit(x); } ${following}`,
  protectedReturn: `for (const x of first) {
    if (host.stop(x)) { try { host.mark(x); } catch (error) { throw error; } return; }
    host.visit(x);
  } ${following}`,
  trulyNested: `for (const x of first) {
    if (host.stop(x)) return;
    for (const y of second) host.finish(x + y);
  }`,
  innerExhaustionReturn: `for (const x of first) {
    if (host.stop(x)) continue;
    for (const y of second) host.finish(x + y);
    return host.mark(x);
  }`,
  innerExhaustionProtectedReturn: `for (const x of first) {
    if (host.stop(x)) continue;
    try {
      for (const y of second) host.finish(x + y);
      return host.mark(x);
    } catch (error) { throw error; }
  }`,
};

function observe(run, length, size, stopAt, failing, innerLength) {
  const events = [];
  const sentinel = {};
  const log = (name, value) => {
    events.push(value === undefined ? name : `${name} ${value}`);
    if (name === failing) throw sentinel;
  };
  const iterable = (name, count) => ({
    [Symbol.iterator]() {
      log(`${name}:iterator`);
      let i = 0;
      return {
        next() {
          log(`${name}:next`, i);
          return i < count ? {done: false, value: i++} : {done: true};
        },
        return() { log(`${name}:return`); return {done: true}; },
      };
    },
  });
  const host = {
    get size() { log('size'); return size; },
    stop(value) { assert.equal(this, host); log('stop', value); return value === stopAt; },
    mark(value) { assert.equal(this, host); log('mark', value); return value + 10; },
    visit(value) { assert.equal(this, host); log('visit', value); },
    middle(value) { assert.equal(this, host); log('middle', value); },
    finish(value) { assert.equal(this, host); log('finish', value); },
  };
  try {
    return {events, result: run(iterable('first', length), iterable('second', innerLength), host)};
  } catch (error) {
    assert.equal(error, sentinel);
    return {events, thrown: true};
  }
}

const root = mkdtempSync(join(tmpdir(), 'abcd-iterator-exhaustion-sequence-'));
let cases = 0;
try {
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function run(first, second, host) { let i = 0; ${body} }`;
    const original = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of [13, 18, 24]) for (const level of [0, 1, 2]) {
      const out = join(root, `${name}-${api}-${level}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, `${name}/${api}/O${level}: ${JSON.stringify(record.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).run;
      for (const length of [0, 1, 3]) for (const size of [0, 2]) for (const stopAt of [-1, 0, 2]) {
        for (const failing of [undefined, 'first:iterator', 'first:next', 'first:return', 'stop', 'visit', 'mark',
          'size', 'middle', 'second:iterator', 'second:next', 'second:return', 'finish']) {
          for (const innerLength of name.startsWith('innerExhaustion') ? [0, 2] : [2]) {
            assert.deepEqual(observe(actual, length, size, stopAt, failing, innerLength),
              observe(original, length, size, stopAt, failing, innerLength),
              `${name}/${api}/O${level} length=${length} inner=${innerLength} size=${size} stopAt=${stopAt} failing=${failing}`);
            cases++;
          }
        }
      }
    }
  }
  console.log(`${cases} comparisons cover sequential exhaustion, native close and true nesting`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
