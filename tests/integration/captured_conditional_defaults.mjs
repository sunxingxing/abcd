// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'captured-conditional-defaults-'));
const variants = [
  ['method', 'return class Example { run(value = source.current?.item) { return () => value; } };'],
  ['static', 'return class Example { static run(value = source.current?.item) { return () => value; } };'],
  ['constructor', 'return class Example { constructor(value = source.current?.item) { this.read = () => value; } };'],
  ['function', 'return function run(value = source.current?.item) { return () => value; };'],
  ['arrow', 'return (value = source.current?.item) => () => value;'],
  ['call', 'return class Example { run(value = source.current?.item?.()) { return () => value; } };'],
  ['selection', 'return class Example { run(value = source.flag ? source.left() : source.right()) { return () => value; } };'],
  ['self', `class Example { static self = Example;
      run(value = source.current?.item) { return () => [value, Example === Example.self]; }
    } return Example;`],
  ['ordinary', 'return class Example { run(value) { if (value === undefined) value = source.current?.item; return () => value; } };'],
];
const load = async js => (await import(`data:text/javascript,${encodeURIComponent(js)}`)).bind;

function trace(bind, form, mode, args) {
  const events = [];
  const failure = {};
  const item = {
    get item() {
      events.push('item');
      if (mode === 'item-error') throw failure;
      if (mode === 'empty') return undefined;
      if (form !== 'call') return 'property';
      return function () {
        events.push(['receiver', this === item]);
        if (mode === 'call-error') throw failure;
        return 'invoked';
      };
    },
  };
  const source = {
    get current() {
      events.push('current');
      if (mode === 'source-error') throw failure;
      return mode === 'null' ? null : item;
    },
    get flag() { events.push('flag'); return mode === 'null'; },
    left() { events.push(['left', this === source]); return 1; },
    right() { events.push(['right', this === source]); if (mode === 'call-error') throw failure; return 2; },
  };
  const owner = bind(source);
  const receiver = form === 'function' || form === 'arrow' || form === 'constructor' || form === 'static'
    ? owner : new owner();
  const method = form === 'function' || form === 'arrow' || form === 'constructor' ? owner : receiver.run;
  const length = method.length;
  try {
    const result = form === 'constructor' ? new owner(...args).read : method.apply(receiver, args);
    events.push('invocation complete');
    return [length, events, result()];
  } catch (error) {
    assert.equal(error, failure);
    return [length, events, 'original exception'];
  }
}

let comparisons = 0;
try {
  for (const [form, body] of variants) {
    const js = `export function bind(source) { ${body} }`;
    const original = await load(js);
    const input = join(directory, `${form}.js`);
    writeFileSync(input, js);
    for (const level of [0, 1, 2]) {
      const name = `${form}-O${level}`;
      const abc = join(directory, `${name}.abc`);
      const out = join(directory, name);
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--record-name=${name}`, '--output', abc, input]);
      execFileSync(engine, ['d', abc, '-o', out, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const entry = manifest.records.find(record => record.source_status !== 2);
      assert.equal(entry.source_complete, true, JSON.stringify(entry.source_failure));
      const restored = await load(readFileSync(join(out, entry.source), 'utf8'));
      for (const mode of ['value', 'null', 'empty', 'source-error', 'item-error', 'call-error'])
        for (const args of [[], [undefined], [null], [false], [0], [{provided: true}]]) {
          const expected = trace(original, form, mode, args);
          assert.equal(expected[0], form === 'ordinary' ? 1 : 0);
          assert.deepEqual(trace(restored, form, mode, args), expected, `${name}, ${mode}`);
          comparisons++;
        }
    }
  }
  console.log(`Captured conditional defaults: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
