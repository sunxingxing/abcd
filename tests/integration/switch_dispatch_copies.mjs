// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const cases = {
  grouped: `
    let flag = !input.start();
    switch (mode) {
      case 'skip': log('skip'); break;
      case 'update': flag = !input.read();
      case 'a':
      case 'b':
      case 'c': log(flag); break;
      case 'later': log('later'); break;
    }`,
  twoValues: `
    let flag = !input.start(), note = input.label;
    switch (mode) {
      case 'skip': log('skip'); break;
      case 'update': flag = !input.read();
      case 'a': note = input.other;
      case 'b':
      case 'c': log(flag, note); break;
      case 'later': log('later'); break;
    }`,
  computedKeys: `
    let flag = !input.start();
    switch (mode) {
      case input.skip: log('skip'); break;
      case input.update: flag = !input.read();
      case input.a:
      case input.b:
      case input.c: log(flag); break;
      case input.later: log('later'); break;
    }`,
  noFallthrough: `
    let flag = !input.start();
    switch (mode) {
      case 'skip': log('skip'); break;
      case 'update': flag = !input.read(); log(flag); break;
      case 'a':
      case 'b':
      case 'c': log(flag); break;
      case 'later': log('later'); break;
    }`,
};

function observe(run, mode, sameKey, flag, fail) {
  const trace = [];
  const failure = new Error('observable failure');
  const tick = (step, value) => {
    trace.push(step);
    if (step === fail) throw failure;
    return value;
  };
  const input = {
    start() { assert.equal(this, input); return tick('start', flag); },
    read() { assert.equal(this, input); return tick('read', !flag); },
    get label() { return tick('label', 'original'); },
    get other() { return tick('other', 'updated'); },
    get skip() { return tick('key skip', 'skip'); },
    get update() { return tick('key update', 'update'); },
    get a() { return tick('key a', sameKey ? 'update' : objectKey); },
    get b() { return tick('key b', 'b'); },
    get c() { return tick('key c', 'c'); },
    get later() { return tick('key later', 'later'); },
  };
  try {
    run(mode, input, (...values) => {
      tick('log');
      trace.push(values);
    });
    return {trace, threw: false};
  } catch (error) {
    assert.equal(error, failure);
    return {trace, threw: true};
  }
}

const objectKey = {
  [Symbol.toPrimitive]() { assert.fail('strict equality must not coerce a key'); },
};
const scratch = mkdtempSync(join(tmpdir(), 'abcd-switch-dispatch-copies-'));
try {
  let scenarios = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function run(mode, input, log) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const destination = join(scratch, name + '-O' + level);
      const abc = destination + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=14',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, destination, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const path = join(destination, record.source);
      const recovered = readFileSync(path, 'utf8');
      if (name === 'noFallthrough') {
        assert.doesNotMatch(recovered, /switch\s*\(true\)/);
      } else {
        assert.match(recovered, /switch\s*\(true\)/);
        assert.doesNotMatch(recovered, /\? true : false:/);
      }
      const actual = await import(pathToFileURL(path));
      for (const mode of ['skip', 'update', 'a', 'b', 'c', 'later', 'miss', objectKey, NaN])
        for (const sameKey of [false, true]) for (const flag of [false, true])
          for (const fail of ['', 'start', 'read', 'label', 'other', 'log',
            'key skip', 'key update', 'key a', 'key b', 'key c', 'key later']) {
            assert.deepEqual(observe(actual.run, mode, sameKey, flag, fail),
              observe(original.run, mode, sameKey, flag, fail), `${name}/O${level} ${fail}`);
            ++scenarios;
          }
    }
  }
  console.log(`${scenarios} switch dispatch differential scenarios`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
