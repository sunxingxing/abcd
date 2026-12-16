// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, fixture] = process.argv.slice(2);
for (const line of readFileSync(join(fixture, 'SHA256SUMS'), 'utf8').trim().split('\n')) {
  const [expected, file] = line.split(/\s+/);
  assert.equal(createHash('sha256').update(readFileSync(join(fixture, file))).digest('hex'), expected, file);
}
const original = readFileSync(join(fixture, 'accessor_arguments.js')).toString('base64');
const oracle = await import(`data:text/javascript;base64,${original}`);

async function observe(fn, mode, replace) {
  const trace = [];
  const thrown = new RangeError('probe');
  const step = name => {
    trace.push(name);
    if (name === mode) throw thrown;
  };
  const target = {};
  const input = {valueOf() {
    step('argument');
    if (replace) Object.defineProperty(target, 'run', {value() { step('replacement'); }});
    return 7;
  }};
  Object.defineProperty(target, 'run', {configurable: true, get() {
    step('lookup');
    if (mode === 'noncallable') return 42;
    return function(first, options) {
      step('call');
      const descriptor = Object.getOwnPropertyDescriptor(options, 'value');
      trace.push({receiver: this === target, first: first === input, keys: Object.keys(options),
        plain: Object.getPrototypeOf(options) === Object.prototype,
        getter: typeof descriptor.get, setter: typeof descriptor.set,
        enumerable: descriptor.enumerable, configurable: descriptor.configurable,
        type: options.type, array: options.args?.[0] === input});
      return options.value;
    };
  }});
  const getter = argument => {
    step('getter');
    return argument === input;
  };
  try {
    return {value: await fn(target, input, getter), trace};
  } catch (error) {
    return {thrown: error === thrown, error: error.constructor.name, trace};
  }
}

const temporary = mkdtempSync(join(tmpdir(), 'abcd-accessor-arguments-'));
try {
  for (const opt of [0, 1, 2]) {
    const output = join(temporary, `o${opt}`);
    execFileSync(engine, [join(fixture, `accessor-arguments-o${opt}.abc`), output,
      '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(item => item.planned_source?.endsWith('/accessor_arguments.mjs'));
    assert.ok(record?.source_complete && record.source, JSON.stringify(record?.source_failure));
    const actual = await import(pathToFileURL(join(output, record.source)).href);
    for (const name of ['invoke', 'returnCall']) {
      for (const mode of ['ok', 'lookup', 'argument', 'call', 'getter', 'noncallable']) {
        for (const replace of [false, true]) {
          assert.deepEqual(await observe(actual[name], mode, replace), await observe(oracle[name], mode, replace),
            `O${opt} ${name} ${mode} replace=${replace}`);
        }
      }
    }
  }
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
