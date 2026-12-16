// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const scratch = mkdtempSync(join(process.cwd(), 'abcd-short-circuit-stores-'));
const source = `
export function optional(target, state, source) {
  target?.accept((state.saved = source.read()) || source.alternate());
}
export function required(target, state, source) {
  target.accept((state.saved = source.read()) || source.alternate());
}
export function truthy(target, state, source) {
  target?.accept((state.saved = source.read()) && source.alternate());
}
export function nullish(target, state, source) {
  target.accept((state.saved = source.read()) ?? source.alternate());
}
export function computed(target, state, source) {
  target[source.member()]((state.saved = source.read()) || source.alternate());
}
export function multiple(target, state, source) {
  target.accept((state.saved = source.read()) || source.alternate(),
    (state.second = source.next()) || source.after());
}`;
const marker = {};
function observe(run, value, failure, targetKind) {
  const events = [];
  let target;
  const step = (...event) => {
    events.push(event);
    if (failure === event[0]) throw marker;
  };
  const original = function(...args) { step('call', this === target, ...args); };
  const replacement = () => { step('replacement'); };
  if (targetKind === 'absent') target = null;
  else target = {get accept() { step('getter'); return targetKind === 'noncallable' ? 1 : original; }};
  const state = {
    set saved(current) {
      step('setter', current);
      Object.defineProperty(target, 'accept', {value: replacement, configurable: true});
    },
    set second(current) { step('second setter', current); },
  };
  const source = {
    member() { step('member key'); return 'accept'; },
    read() { step('read'); return value; },
    alternate() { step('alternate'); return 'other'; },
    next() { step('next'); return value; },
    after() { step('after'); return 'after'; },
  };
  try {
    run(target, state, source);
    return {events};
  } catch (cause) {
    return {events, cause: cause === marker ? 'marker' : cause.name};
  }
}

const getterSource = `
export function later(sink, obj) {
  return sink.accept(0, (obj.flag, obj.flag ? obj.left : obj.right));
}
export function first(sink, obj) {
  return sink.accept((obj.flag, obj.flag ? obj.left : obj.right), 0);
}
export function nested(sink, obj) {
  return sink.accept(0, (obj.before, obj.flag, obj.flag ?
    obj.extra ? obj.items.length : (obj.info?.body || '').length : obj.right));
}
export function multipleGetters(sink, obj) {
  return sink.accept((obj.flag, obj.flag ? obj.left : obj.right),
    (obj.flag, obj.flag ? obj.left : obj.right));
}
export function beforeLookup(sink, obj) {
  obj.flag;
  return sink.accept(0, obj.flag ? obj.left : obj.right);
}
`;
function getterTrace(run, second, extra, fail, callable) {
  const events = [];
  const effect = (label, value) => {
    events.push(label);
    if (fail === label) throw marker;
    return value;
  };
  let flags = 0;
  const sink = {
    get accept() {
      const fn = function (...args) {
        assert.equal(this, sink);
        return effect('call', args);
      };
      return effect('lookup', callable ? fn : 0);
    },
  };
  const obj = {
    get before() { return effect('before'); },
    get flag() {
      if (++flags === 2) {
        Object.defineProperty(sink, 'accept', {
          value() { return effect('replacement'); },
          configurable: true,
        });
      }
      // The first result is discarded; the second chooses the branch.
      return effect('flag ' + flags, flags % 2 === 0 ? second : !second);
    },
    get left() { return effect('left', 31); },
    get right() { return effect('right', 47); },
    get extra() { return effect('extra', extra); },
    get items() { return effect('items', ['a', 'b']); },
    get info() { return effect('info', {get body() { return effect('body', 'text'); }}); },
  };
  try { return {result: run(sink, obj), events}; }
  catch (error) {
    if (error !== marker && !(error instanceof TypeError)) throw error;
    return {failure: error === marker ? 'marker' : 'TypeError', events};
  }
}

async function checkDiscardedGetterArguments() {
  const input = join(scratch, 'getters.js');
  writeFileSync(input, getterSource);
  const expected = await import('data:text/javascript,' + encodeURIComponent(getterSource));
  let count = 0;
  for (const level of [0, 1, 2]) {
    const out = join(scratch, `getters-O${level}`);
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${out}.abc`, input]);
    execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
    const rows = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records;
    const record = rows.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
    const actual = await import(pathToFileURL(join(out, record.source)).href);
    for (const name of Object.keys(expected)) {
      const before = getterTrace(expected[name], true, false, 'flag 1', true);
      assert.deepEqual(before, {failure: 'marker', events: name === 'beforeLookup' ? ['flag 1'] :
        name === 'nested' ? ['lookup', 'before', 'flag 1'] : ['lookup', 'flag 1']});
      for (const test of [false, true]) for (const extra of [false, true])
        for (const callable of [false, true]) {
          const original = getterTrace(expected[name], test, extra, undefined, callable);
          assert.equal(original.events.includes('replacement'), false);
          if (callable) assert.equal(original.events.at(-1), 'call');
          for (const fail of [undefined, ...new Set(original.events)]) {
            assert.deepEqual(getterTrace(actual[name], test, extra, fail, callable),
              getterTrace(expected[name], test, extra, fail, callable),
              `O${level}/${name}/${test}/${extra}/${fail}/${callable}`);
            ++count;
          }
        }
    }
  }
  console.log(`${count} discarded getter behavior comparisons`);
}

try {
  const input = join(scratch, 'stores.js');
  writeFileSync(input, source);
  const expected = await import('data:text/javascript,' + encodeURIComponent(source));
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const out = join(scratch, `O${level}`);
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${out}.abc`, input]);
    execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
    const rows = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records;
    const record = rows.find(row => row.source_status !== 2);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(out, record.source)).href);
    for (const name of Object.keys(expected))
      for (const value of [undefined, null, false, -0, 1, ''])
        for (const failure of [undefined, 'member key', 'getter', 'read', 'setter', 'alternate', 'call', 'next', 'second setter', 'after'])
          for (const target of ['member', 'noncallable', 'absent']) {
            const args = [value, failure, target];
            assert.deepEqual(observe(actual[name], ...args), observe(expected[name], ...args),
              `O${level}/${name}/${String(value)}/${failure}/${target}`);
            ++comparisons;
          }
  }
  console.log(`${comparisons} short-circuit argument store behavior comparisons`);
  await checkDiscardedGetterArguments();
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
