// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'argument-snapshot-prefix-'));
const object = 'new (class extends getBase() { label() { return 1; } })(descriptor())';
const variants = [
  ['first', `return target.emit(${object});`],
  ['later', `return target.emit(earlier(), ${object});`],
  ['computed', `return target[key()](${object}, later());`],
  ['protected', `try { return target.emit(${object}); } catch (error) { return error; }`],
  ['protected-later', `try { return target.emit(earlier(), ${object}); } catch (error) { return error; }`],
  ['observed-before-later', 'let Box; return target.emit((Box = class extends getBase() { label() { return 1; } }, Box), new Box(descriptor()));', false],
  ['separate', 'const Box = class extends getBase() { label() { return 1; } }; return target.emit(new Box(descriptor()));'],
];
const load = async source =>
  (await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`)).run;

function observe(run, fault, family, noncallable) {
  const events = [];
  const marker = new Error('probe');
  const event = (name, result) => {
    events.push(name);
    if (fault === name) throw marker;
    return result;
  };
  function Base(value) { this.value = event('base construct', value); }
  const proxy = new Proxy(Base, {
    get(base, key, receiver) {
      if (key === 'prototype') return event('base prototype', base.prototype);
      return Reflect.get(base, key, receiver);
    },
    construct(base, args, newTarget) {
      event('construct proxy');
      return Reflect.construct(base, args, newTarget);
    },
  });
  const target = {get emit() {
    event('read member');
    // A later re-read must see a different value. Both the early Reference
    // and its original receiver have to survive all argument reentrancy.
    Object.defineProperty(this, 'emit', {value() { throw new Error('repeated read'); }, configurable: true});
    return noncallable ? 17 : function (...values) {
      assert.equal(this, target);
      return event('call member', values.map(value => typeof value === 'object' ?
        [value.value, value.label(), value.constructor.name, value instanceof Base] :
        typeof value === 'function' ? [value.name, value === values.at(-1).constructor] : value));
    };
  }};
  const getBase = () => event('get base', family === 'invalid' ? {} : proxy);
  const descriptor = () => event('descriptor', 'descriptor');
  const outcome = value => value === marker ? 'marker' : value instanceof Error ? value.name : value;
  try {
    return {events, result: outcome(run(target, getBase, descriptor, () => event('key', 'emit'),
      () => event('earlier', 9), () => event('later', 10)))};
  } catch (error) {
    return {events, thrown: outcome(error)};
  }
}

try {
  for (const [name, body, complete = true] of variants) {
    const source = `export function run(target, getBase, descriptor, key, earlier, later) { ${body} }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(directory, `${label}.abc`);
      const out = join(directory, label);
      execFileSync(compiler, ['--merge-abc', '--module', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records
        .find(row => row.source_status !== 2);
      if (!complete) {
        // The later constructor also reads the first argument's value. Its
        // prefix cannot become the assignment that supplies the earlier read.
        assert.equal(record.source_status, 3, label);
        assert.equal(record.source_failure?.call_reference?.kind, 1, label);
        continue;
      }
      assert.equal(record.source_status, 0, `${label} ${JSON.stringify(record.source_failure)}`);
      const text = readFileSync(join(out, record.source), 'utf8');
      assert.doesNotMatch(text, /arkCallReceiver/, label);
      const recovered = await load(text);
      for (const family of ['valid', 'invalid']) {
        for (const noncallable of [false, true]) {
          for (const fault of [null, 'read member', 'get base', 'base prototype', 'descriptor',
            'construct proxy', 'base construct', 'call member', 'key', 'earlier', 'later']) {
            assert.deepEqual(observe(recovered, fault, family, noncallable),
              observe(original, fault, family, noncallable), `${label} ${fault} ${family} ${noncallable}`);
          }
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
