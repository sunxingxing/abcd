// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, output] = process.argv.slice(2);
const root = mkdtempSync(join(output, 'class-capture-iteration-'));
const captures = 'class Reader { read() { return n; } }';
const hold = 'const hold = () => n;';
const instance = 'const reader = new Reader();';
const variants = {
  capture: [captures, instance, 'observe(item, n, reader.read());'],
  retained: [captures, instance, 'observe(item, n, () => reader.read());'],
  inside: [hold, '', `${captures} observe(item, n, new Reader().read(), hold());`],
  unrelated: [`class Reader { read() { return 1; } } ${hold}`, instance,
    'observe(item, n, reader.read(), hold());'],
  closure: [hold, '', 'observe(item, n, hold());'],
};

function observe(run, op, values, mode, failure) {
  const trace = [], retained = [], fault = Symbol('fault');
  const body = Symbol('body');
  const show = value => value === fault ? 'iterator-fault' : value === body ? 'body-fault' : value;
  const input = op === 'in' ? Object.fromEntries(values.map(value => [value, value])) : {
    [Symbol.iterator]() {
      trace.push('acquire');
      let index = 0;
      const iterator = {
        get next() {
          trace.push('read-next');
          return function () {
            assert.equal(this, iterator);
            trace.push('next');
            if (failure === 'next' && index === 1) throw fault;
            return index < values.length ? {value: values[index++], done: false} : {done: true};
          };
        },
        get return() {
          trace.push('read-return');
          if (failure === 'return-get') throw fault;
          return function () {
            assert.equal(this, iterator);
            trace.push('return');
            if (failure === 'return-call') throw fault;
            return {};
          };
        },
      };
      return iterator;
    },
  };
  const callback = (...args) => {
    if (args.length === 1) { trace.push(['catch', show(args[0])]); return; }
    trace.push(args.map(value => typeof value === 'function' ? 'capture' : value));
    for (const value of args) if (typeof value === 'function') retained.push(value);
    if (failure === 'body') throw body;
  };
  const result = run(input, callback, mode);
  return [trace, result, retained.map(read => read())];
}

try {
  let modules = 0, cases = 0;
  for (const [name, [declaration, setup, body]] of Object.entries(variants)) {
    for (const op of ['of', 'in']) {
      const original = `export function run(input, observe, mode) {
        let n; ${declaration} n = 1; ${setup}
        try {
          for (const item ${op} input) {
            ${body} n = n + 1;
            if (mode === 'break') break;
            if (mode === 'return') return n;
          }
        } catch (error) { observe(error); }
        return n;
      }`;
      const expected = (await import(`data:text/javascript,${encodeURIComponent(original)}`)).run;
      for (const level of [0, 1, 2]) {
        const base = join(root, `${name}-${op}-O${level}`);
        const source = `${base}.mjs`, abc = `${base}.abc`;
        writeFileSync(source, original);
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          `--opt-level=${level}`, `--output=${abc}`, source]);
        execFileSync(engine, [abc, base, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(base, 'manifest.json')));
        const record = records.find(row => row.source_status !== 2);
        assert.equal(record.source_complete, true, `${name}/${op}/O${level} ${JSON.stringify(record.source_failure)}`);
        const actual = (await import(pathToFileURL(join(base, record.source)))).run;
        ++modules;
        for (const values of [[], [1], [1, 2, 3]]) for (const mode of ['normal', 'break', 'return']) {
          const failures = op === 'of' ? ['none', 'next', 'return-get', 'return-call', 'body'] : ['none', 'body'];
          for (const fault of failures) {
            assert.deepEqual(observe(actual, op, values, mode, fault), observe(expected, op, values, mode, fault),
              `${name}/${op}/O${level}/${values}/${mode}/${fault}`);
            ++cases;
          }
        }
      }
    }
  }
  console.log(JSON.stringify({modules, cases}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
