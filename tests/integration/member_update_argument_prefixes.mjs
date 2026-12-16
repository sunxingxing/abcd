// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [decompiler, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'abcd-member-update-prefixes-'));
const fixtures = {
  named: 'return owner.send(first.value++, "tag");',
  computed: 'return owner.send(first[choose()]++, "tag");',
  multiple: 'return owner.send(first.value++, second.value++, "tag");',
  prefix: 'return owner.send(++first.value, "tag");',
  selected: 'return owner.send(first.value++, flag ? tail(1) : tail(2));',
  shortCircuit: 'return owner.send(++first.value, flag && tail(3));',
  negated: 'return owner.send(first.value++, !flag);',
  selectedBefore: 'return owner.send(flag ? tail(1) : tail(2), first.value++);',
  savedBefore: 'const old = first.value++; return owner.send(old, flag ? tail(1) : tail(2));',
};
const unprotected = {
  scaled: 'return owner.scale * owner.send(owner.input, first.value++);',
  shifted: 'return owner.scale + owner.send(owner.input, first.value--);',
  stored: 'const saved = first.value++; return owner.scale * owner.send(owner.input, saved);',
  inlinePostfix: 'return owner.send(first.value++, "tag");',
  nestedPostfix: 'if (flag) return owner.channel.send(first.value++, "tag"); return tail(0);',
  computedCallee: 'return owner[choose("send")](first.value++, "tag");',
  selectedReceiver: 'return (flag ? owner.channel : owner).send(first.value++, "tag");',
  standalonePostfix: 'const old = first.value++; return owner.channel.send(old, "tag");',
};

function observe(run, value, fault, flag) {
  const log = [];
  const marker = {};
  const event = (name, ...args) => {
    log.push([name, ...args]);
    if (name === fault) throw marker;
  };
  const callee = label => function (...args) {
    event(label, this === owner ? 'owner' : this === channel ? 'channel' : 'unexpected receiver', args);
    return args[0] === marker ? args[1] : args;
  };
  const channel = {get send() { event('get callee', 'channel'); return callee('original call'); }};
  const owner = {
    get scale() { event('scale'); return 3; },
    get input() { event('input'); return marker; },
    get send() {
      event('get callee', 'owner');
      return callee('original call');
    },
    get channel() { event('get channel'); return channel; },
  };
  const counter = label => ({
    get value() {
      event('get ' + label);
      return {[Symbol.toPrimitive](hint) {
        event('convert ' + label, hint);
        return value;
      }};
    },
    set value(next) {
      event('set ' + label, next);
      Object.defineProperty(owner, 'send', {value: callee('replacement call'), configurable: true});
      Object.defineProperty(channel, 'send', {value: callee('replacement call'), configurable: true});
    },
  });
  const choose = (key = 'value') => { event('key'); return key; };
  const report = error => { event('catch', error === marker, error === marker ? null : error.name); };
  const tail = value => { event('tail', value); return value; };
  try {
    const result = run(owner, counter('first'), counter('second'), choose, report, flag, tail);
    return {result, log};
  } catch (error) {
    assert.ok(error === marker || error instanceof TypeError);
    return {threw: error === marker ? 'marker' : error.name, log};
  }
}

try {
  for (const [name, body] of Object.entries({...fixtures, ...unprotected})) {
    const checkedBody = Object.hasOwn(unprotected, name) ? body :
      `try { ${body} } catch (error) { return report(error); }`;
    const code = `export function run(owner, first, second, choose, report, flag, tail) {
      ${checkedBody}
    }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(root, name + '.js');
    writeFileSync(input, code);
    for (const level of [0, 1, 2]) {
      const output = join(root, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(record => record.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await import(pathToFileURL(join(output, record.source)));
      for (const flag of [false, true, 0, null, '', {}]) {
        for (const value of [-0, NaN, '4', 3n, Symbol('invalid')]) {
          for (const fault of ['none', 'scale', 'input', 'get channel', 'get callee', 'key', 'get first', 'convert first', 'set first',
            'get second', 'convert second', 'set second', 'tail', 'original call', 'replacement call']) {
            assert.deepEqual(observe(recovered.run, value, fault, flag), observe(original.run, value, fault, flag),
              `${name}/O${level}/${String(value)}/${fault}/${String(flag)}`);
          }
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
