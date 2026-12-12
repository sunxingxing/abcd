// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [decompiler, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'abcd-combined-literal-staging-'));
const array = 'const first = [(shared = ports.first()), ports.b()];';
const nested = 'const first = {a:{value:(shared = ports.first())}, b:ports.b()};';
const call = 'const second = {x:(ports.note(), ports.x()), y:ports.y()};';
const getter = 'const second = {value:{x:(ports.observe, ports.x()), y:ports.y()}};';
const cases = {
  forward: array + call,
  reversed: call + array,
  nested: nested + getter,
  observationOnly: array + 'const second = {x:ports.x(), y:ports.y()};',
  effectOnly: 'const first = {a:ports.first(), b:ports.b()};' + call,
};

function observe(run, fault, value) {
  const events = [];
  const sentinel = {};
  const event = (name, result) => {
    events.push(name);
    if (fault === name) throw sentinel;
    return result;
  };
  const method = (name, result) => function () {
    assert.equal(this, ports);
    return event(name, result);
  };
  const ports = {
    first: method('first', value),
    b: method('b', 2),
    note: method('note', undefined),
    x: method('x', 3),
    y: method('y', 4),
    get observe() { return event('observe', value); },
    report(error) {
      assert.equal(this, ports);
      events.push('catch');
      return error;
    },
  };
  try {
    const result = run(ports);
    if (result === sentinel) return {events, caught: true};
    assert.ok(Array.isArray(result));
    const [first, second, shared] = result;
    const saved = Array.isArray(first) ? first[0] : first.a?.value ?? first.a;
    return {events, shared: shared === value, saved: saved === value,
      first: Object.getOwnPropertyDescriptors(first), second: Object.getOwnPropertyDescriptors(second)};
  } catch (error) {
    if (error === sentinel) return {events, thrown: true};
    throw error;
  }
}

try {
  for (const [name, body] of Object.entries(cases)) {
    for (const handled of [false, true]) {
      const statements = `let shared; ${body} return [first, second, shared];`;
      const code = `export function run(ports) {
        ${handled ? `try { ${statements} } catch (error) { return ports.report(error); }` : statements}
      }`;
      const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
      const source = join(root, `${name}-${handled}.js`);
      writeFileSync(source, code);
      for (const api of [18, 24]) for (const level of [0, 2]) {
        const label = `${name}-${handled}-${api}-O${level}`;
        const output = join(root, label);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, source]);
        execFileSync(decompiler, [abc, output, '--debug-artifacts', '--workers', '8']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = records.find(record => record.source_status !== 2);
        assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
        const recovered = (await import(pathToFileURL(join(output, record.source)))).run;
        const value = Object.freeze({});
        for (const fault of [null, 'first', 'b', 'note', 'observe', 'x', 'y']) {
          assert.deepEqual(observe(recovered, fault, value), observe(original, fault, value), `${label}/${fault}`);
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
