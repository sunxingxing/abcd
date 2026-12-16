// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(tmpdir(), 'abcd-lexical-this-'));
const fixtures = {
  direct: 'super(item => item?.parent?.id === this.id);',
  local: 'const check = item => item?.parent?.id === this.id; super(check);',
  nested: 'super(() => item => item?.parent?.id === this.id);',
  caught: 'super(item => { try { return item?.parent?.id === this.id; } catch (error) { return error; } });',
  awaited: 'super(async item => { await item?.parent; return item?.parent?.id === this.id; });',
};
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));

async function observe(module, name, mode, fail) {
  const trace = [];
  const token = new RangeError('getter');
  const aborted = new TypeError('base');
  const event = (label, value) => {
    trace.push(label);
    if (fail === label) throw token;
    return value;
  };
  const item = fail === 'missing' ? null : {
    get parent() { return event('parent', { get id() { return event('id', 5); } }); },
  };
  let saved, first, second;
  const result = value => value === token ? 'getter failure' : value === aborted ? 'base failure' :
    value instanceof ReferenceError ? 'reference failure' : value;
  const invoke = callback => name === 'nested' ? callback()(item) : callback(item);
  class Base {
    constructor(callback) {
      trace.push('base enters');
      saved = callback;
      if (mode === 'eager') first = invoke(callback);
      if (mode === 'swallow') {
        try { first = invoke(callback); } catch (error) { first = result(error); }
      }
      if (mode === 'abort') throw aborted;
      trace.push('base exits');
      if (mode === 'swallow') return {id: 8};
    }
  }
  let construction;
  try { construction = new (module.extend(Base))(5).id; }
  catch (error) { construction = result(error); }
  try { first = result(await first); } catch (error) { first = result(error); }
  try { second = result(await invoke(saved)); } catch (error) { second = result(error); }
  return {trace, construction, first, second};
}

function observeMemberArguments({extend}, mode, fault) {
  const trace = [];
  const marker = {};
  const aborted = {};
  const event = (name, value) => {
    trace.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const result = value => value === marker ? 'injected' : value === aborted ? 'aborted' :
    value instanceof ReferenceError ? 'uninitialized receiver' : value;
  const attempt = invoke => {
    try { return result(invoke()); } catch (error) { return result(error); }
  };
  let first, saved, received, active;
  const hooks = {
    get send() { return event('lookup', active); },
    get key() { return event('key', 'item'); },
    get first() { return event('first', 7); },
    failure(error) { event('caught'); return result(error); },
  };
  const item = {
    get tag() { return event('tag', 8); },
    get other() { return event('other', 9); },
    get read() {
      return event('read', function () {
        assert.equal(this, item);
        return event('inner', 4);
      });
    },
  };
  const reset = () => {
    active = function (...args) {
      assert.equal(this, hooks);
      return event('call', args);
    };
  };
  class Base {
    constructor(callback) {
      Object.defineProperty(this, 'item', {
        get() {
          active = () => assert.fail('callee read again after an argument');
          return event('item', received);
        },
        set(value) { received = value; },
      });
      saved = callback;
      if (mode !== 'after') first = attempt(saved);
      if (mode === 'abort') throw aborted;
    }
  }
  reset();
  const Derived = extend(Base, hooks, value => { assert.equal(value, item); return event('use', 2); });
  const construction = attempt(() => { new Derived(item); return 'constructed'; });
  reset();
  const second = attempt(saved);
  return {trace, first, construction, second};
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function extend(Base) { return class Derived extends Base { constructor(id) {
      ${body} this.id = id;
    } }; }`;
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    const baseline = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(work, `${name}-${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      assert.match(recovered, /\bthis;/);
      const candidate = await load(recovered);
      if (name === 'direct') {
        // Losing a potentially throwing receiver read changes the eager
        // callback's error, even though every delayed callback still works.
        const missingCheck = await load(recovered.replace(/\bthis;/, ''));
        assert.notDeepEqual(await observe(missingCheck, name, 'eager', ''),
          await observe(baseline, name, 'eager', ''));
      }
      for (const mode of ['eager', 'defer', 'swallow', 'abort']) {
        for (const fail of ['', 'parent', 'id', 'missing']) {
          assert.deepEqual(await observe(candidate, name, mode, fail),
            await observe(baseline, name, mode, fail), `${name}/O${opt}, ${mode}, ${fail}`);
          ++comparisons;
        }
      }
    }
  }
  const memberArguments = [
    ['field', 'this.item.tag, 23'],
    ['later', 'hooks.first, this.item.tag'],
    ['computed', 'this[hooks.key].tag, 23'],
    ['nested', 'this.item.read(), 23'],
    ['repeated', 'this.item.tag, this.item.other'],
    ['compound', 'this.item.tag + use(this.item), 23'],
  ];
  let memberChecks = 0;
  for (const [name, args] of memberArguments) for (const protectedCall of [false, true])
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `member-${name}-${protectedCall}-${api}-O${opt}`;
      const call = `return hooks.send(${args});`;
      const body = protectedCall ? `try { ${call} } catch (error) { return hooks.failure(error); }` : call;
      const source = `export function extend(Base, hooks, use) {
        return class Derived extends Base {
          constructor(item) { super(() => { ${body} }); this.item = item; }
        };
      }`;
      const input = join(work, `${label}.js`);
      const abc = join(work, `${label}.abc`);
      const output = join(work, label);
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const expected = await load(source), actual = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const mode of ['before', 'after', 'abort']) for (const fault of [undefined,
        'lookup', 'first', 'key', 'item', 'tag', 'other', 'read', 'inner', 'use', 'call', 'caught']) {
        assert.deepEqual(observeMemberArguments(actual, mode, fault), observeMemberArguments(expected, mode, fault),
          `${label}/${mode}/${fault}`);
        ++memberChecks;
      }
    }
  comparisons += memberChecks;
  console.log(`${memberChecks} lexical receiver argument comparisons`);
  console.log(`lexical receiver: ${comparisons} differential executions`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
